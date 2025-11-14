#pragma once
#include <Header.h>
#include "Constants.h"
#include "IWriteAheadLog.h"
#include "WriteAheadLogIO.h"
#include "config/ConfigManager.h"
#include "fs/FileManager.h"
#include <shared_mutex>

// SegmentedWriteAheadLog implements a single logical WAL stream split into
// multiple on-disk segments with optimized performance and durability.
class SegmentedWriteAheadLog final : public IWriteAheadLog
{
public:
    explicit SegmentedWriteAheadLog(const std::string &baseDir) : baseDir_(baseDir)
    {
        segmentSizeBytes_ = getConfig<std::uint64_t>(ConfigNames::WAL_SEGMENT_SIZE_BYTES, WAL_SEGMENT_SIZE_BYTES);
        maxSegments_ = getConfig<std::uint64_t>(ConfigNames::WAL_MAX_SEGMENTS_PER_SHARD, WAL_MAX_SEGMENTS_PER_SHARD);

        // Validate configuration
        if (segmentSizeBytes_ < 1024 || segmentSizeBytes_ > 10ULL * 1024 * 1024 * 1024)
        {
            throw std::invalid_argument("WAL segment size must be between 1KB and 10GB");
        }
        if (maxSegments_ == 0 || maxSegments_ > 10000)
        {
            throw std::invalid_argument("WAL max segments must be between 1 and 10000");
        }

        std::filesystem::create_directories(baseDir_);

        rollToLastSegmentOrCreate();
        recoverFromDisk();
    }

    ~SegmentedWriteAheadLog() override
    {
        try
        {
            std::unique_lock lk(rw_);
            if (walIO_)
            {
                walIO_->flush();
            }
        }
        catch (...)
        {
            // Suppress exceptions in destructor
        }
    }

    [[nodiscard]] LSN appendPut(const Key &key, const Value &val) override
    {
        std::unique_lock lk(rw_);

        const LSN lsn = nextLSN_.fetch_add(1, std::memory_order_relaxed);
        appendEntryInternal(WALEntry{lsn, WALOpType::PUT, key, val});

        return lsn;
    }

    [[nodiscard]] LSN appendDel(const Key &key) override
    {
        std::unique_lock lk(rw_);

        const LSN lsn = nextLSN_.fetch_add(1, std::memory_order_relaxed);
        appendEntryInternal(WALEntry{lsn, WALOpType::DEL, key, std::nullopt});

        return lsn;
    }

    void appendEntry(const WALEntry &entry) override
    {
        std::unique_lock lk(rw_);
        appendEntryInternal(entry);
    }

    void appendBatch(const std::vector<WALEntry> &entries) override
    {
        if (entries.empty()) return;

        std::unique_lock lk(rw_);

        // Pre-allocate space
        const size_t oldSize = entries_.size();
        entries_.reserve(oldSize + entries.size());

        for (const auto &entry: entries)
        {
            if (!walIO_) rollToLastSegmentOrCreate();

            entries_.push_back(entry);
            walIO_->append(entry);

            // Update committed LSN
            if (const LSN current = committedLSN_.load(std::memory_order_relaxed); entry.lsn > current)
            {
                committedLSN_.store(entry.lsn, std::memory_order_release);
            }
        }

        // Roll segment if needed after batch
        if (shouldRollSegment())
        {
            rollSegment();
        }
    }

    [[nodiscard]] LSN getCurrentLSN() const noexcept override
    {
        return committedLSN_.load(std::memory_order_acquire);
    }

    void undo(const LSN undoUptoLSN) override
    {
        std::unique_lock lk(rw_);

        // Remove entries with LSN > undoUptoLSN
        const auto originalSize = entries_.size();
        std::erase_if(entries_, [undoUptoLSN](const WALEntry &e) {
            return e.lsn > undoUptoLSN;
        });

        if (entries_.size() < originalSize)
        {
            rewriteTailSegment();

            // Update LSN counters
            committedLSN_.store(undoUptoLSN, std::memory_order_release);
            nextLSN_.store(undoUptoLSN + 1, std::memory_order_release);
        }
    }

    void notifyFlush(const LSN lsn) override
    {
        std::unique_lock lk(rw_);

        const auto current = lastFlushedLSN_.load(std::memory_order_relaxed);
        lastFlushedLSN_.store(std::max(current, lsn), std::memory_order_relaxed);

        const size_t originalSize = entries_.size();
        std::erase_if(entries_, [lsn](const WALEntry &e) {
            return e.lsn <= lsn;
        });

        // Only cleanup if we freed significant space
        if (originalSize - entries_.size() > 1000)
        {
            cleanupOldSegments();
        }
    }

    void sync() override
    {
        std::shared_lock lk(rw_);
        if (walIO_)
        {
            walIO_->flush();
        }
    }

    void replay(ReplayFn fn) const override
    {
        std::shared_lock lk(rw_);

        for (const auto files = getSortedSegmentFiles(); const auto &f: files)
        {
            try
            {
                storage::FileManager fm(f);
                fm.openForRead();

                WriteAheadLogIO io(fm);
                std::vector<WALEntry> entries;
                LSN ignored = 0;
                io.load(ignored, entries);

                for (const auto &[lsn, op, key, value]: entries)
                {
                    ValueType valueType{
                        .value = value.value_or(std::string{}),
                        .tombstone = !value.has_value(),
                        .seqNum = lsn
                    };
                    fn(op, key, valueType);
                }
            }
            catch (const std::exception &e)
            {
                std::cerr << "[WAL] Error replaying segment " << f << ": " << e.what() << "\n";
                // Continue with the next segment
            }
        }
    }

    // Helper for ShardedWriteAheadLog: raw load entries from all segments
    void rawLoad(LSN &lastFlushed, std::vector<WALEntry> &out) const
    {
        std::shared_lock lk(rw_);

        lastFlushed = lastFlushedLSN_.load(std::memory_order_acquire);
        for (const auto files = getSortedSegmentFiles(); const auto &f: files)
        {
            try
            {
                storage::FileManager fm(f);
                fm.openForRead();

                WriteAheadLogIO io(fm);
                LSN segLastFlushed = 0;
                io.load(segLastFlushed, out);
            }
            catch (const std::exception &e)
            {
                std::cerr << "[WAL] Error loading segment " << f << ": " << e.what() << "\n";
            }
        }
    }

private:
    void appendEntryInternal(const WALEntry &entry)
    {
        if (!walIO_) rollToLastSegmentOrCreate();

        entries_.push_back(entry);
        walIO_->append(entry);

        // Update committed LSN
        if (const LSN current = committedLSN_.load(std::memory_order_relaxed); entry.lsn > current)
        {
            committedLSN_.store(entry.lsn, std::memory_order_release);
        }

        if (shouldRollSegment())
        {
            rollSegment();
        }
    }

    void rollToLastSegmentOrCreate()
    {
        if (const auto files = getSortedSegmentFiles(); !files.empty())
        {
            currentSegmentPath_ = files.back();
            currentSegmentId_ = parseSegmentId(currentSegmentPath_);
        }
        else
        {
            currentSegmentId_ = 0;
            currentSegmentPath_ = segmentFileName(currentSegmentId_);
        }

        fm_ = std::make_unique<storage::FileManager>(currentSegmentPath_);
        fm_->openForReadWrite(true, true);
        walIO_ = std::make_unique<WriteAheadLogIO>(*fm_);
    }

    void recoverFromDisk()
    {
        LSN maxSeen = 0;
        LSN maxFlushed = 0;

        const auto files = getSortedSegmentFiles();

        // Pre-allocate based on file count estimate
        entries_.reserve(files.size() * 100);
        for (const auto &f: files)
        {
            try
            {
                storage::FileManager fm(f);
                fm.openForRead();

                WriteAheadLogIO io(fm);
                LSN segLastFlushed = 0;
                std::vector<WALEntry> tmp;
                io.load(segLastFlushed, tmp);

                maxFlushed = std::max(maxFlushed, segLastFlushed);

                for (auto &e: tmp)
                {
                    if (e.lsn > maxSeen) maxSeen = e.lsn;
                    entries_.push_back(std::move(e));
                }
            }
            catch (const std::exception &e)
            {
                std::cerr << "[WAL] Error recovering segment " << f << ": " << e.what() << "\n";
            }
        }

        lastFlushedLSN_.store(maxFlushed, std::memory_order_release);
        committedLSN_.store(maxSeen, std::memory_order_release);
        nextLSN_.store(maxSeen + 1, std::memory_order_release);
    }

    [[nodiscard]] bool shouldRollSegment() const noexcept
    {
        if (!fm_) return false;

        try
        {
            const auto sz = fm_->size();
            return sz >= static_cast<std::int64_t>(segmentSizeBytes_);
        }
        catch (...)
        {
            return false;
        }
    }

    void rollSegment()
    {
        try
        {
            if (walIO_)
            {
                walIO_->flush();
            }

            walIO_.reset();
            fm_.reset();

            ++currentSegmentId_;
            currentSegmentPath_ = segmentFileName(currentSegmentId_);

            fm_ = std::make_unique<storage::FileManager>(currentSegmentPath_);
            fm_->openForReadWrite(true, true);
            walIO_ = std::make_unique<WriteAheadLogIO>(*fm_);

            // Cleanup in the background to avoid blocking
            cleanupOldSegments();
        }
        catch (const std::exception &e)
        {
            std::cerr << "[WAL] Error rolling segment: " << e.what() << "\n";
            throw;
        }
    }

    void rewriteTailSegment() const
    {
        if (!fm_ || !walIO_) return;

        try
        {
            const LSN flushed = lastFlushedLSN_.load(std::memory_order_acquire);
            walIO_->rewrite(flushed, entries_);
        }
        catch (const std::exception &e)
        {
            std::cerr << "[WAL] Error rewriting tail segment: " << e.what() << "\n";
            throw;
        }
    }

    void cleanupOldSegments() const
    {
        try
        {
            auto files = getSegmentFilesWithIds();
            if (files.size() <= maxSegments_) return;

            // Sort by segment ID
            ranges::sort(files, [](const auto &a, const auto &b) { return a.second < b.second; });
            const size_t toDelete = files.size() - static_cast<size_t>(maxSegments_);
            for (size_t i = 0; i < toDelete; ++i)
            {
                // Don't delete current segment
                if (files[i].second == currentSegmentId_)
                {
                    continue;
                }

                std::error_code ec;
                std::filesystem::remove(files[i].first, ec);

                if (ec)
                {
                    std::cerr << "[WAL] Failed to remove segment " << files[i].first
                            << ": " << ec.message() << "\n";
                }
            }
        }
        catch (const std::exception &e)
        {
            std::cerr << "[WAL] Error during segment cleanup: " << e.what() << "\n";
        }
    }

    [[nodiscard]] std::vector<std::string> getSortedSegmentFiles() const
    {
        std::vector<std::string> files;

        try
        {
            if (!std::filesystem::exists(baseDir_))
            {
                return files;
            }

            for (const auto &p: std::filesystem::directory_iterator(baseDir_))
            {
                if (!p.is_regular_file()) continue;
                if (p.path().extension() != ".wal") continue;
                files.push_back(p.path().string());
            }

            // Sort by segment ID
            ranges::sort(files, [](const auto &a, const auto &b) {
                return parseSegmentId(a) < parseSegmentId(b);
            });
        }
        catch (const std::exception &e)
        {
            std::cerr << "[WAL] Error listing segments: " << e.what() << "\n";
        }

        return files;
    }

    [[nodiscard]] std::vector<std::pair<std::string, std::uint64_t>> getSegmentFilesWithIds() const
    {
        std::vector<std::pair<std::string, std::uint64_t>> files;

        try
        {
            if (!std::filesystem::exists(baseDir_))
            {
                return files;
            }

            for (const auto &p: std::filesystem::directory_iterator(baseDir_))
            {
                if (!p.is_regular_file()) continue;
                if (p.path().extension() != ".wal") continue;

                const auto id = parseSegmentId(p.path().string());
                files.emplace_back(p.path().string(), id);
            }
        }
        catch (const std::exception &e)
        {
            std::cerr << "[WAL] Error listing segments: " << e.what() << "\n";
        }

        return files;
    }

    [[nodiscard]] size_t getWALSizeInternal() const noexcept
    {
        size_t total = 0;

        try
        {
            if (!std::filesystem::exists(baseDir_))
            {
                return 0;
            }

            for (const auto &p: std::filesystem::directory_iterator(baseDir_))
            {
                if (!p.is_regular_file()) continue;
                if (p.path().extension() != ".wal") continue;

                std::error_code ec;
                const auto sz = std::filesystem::file_size(p.path(), ec);
                if (!ec)
                {
                    total += sz;
                }
            }
        }
        catch (...)
        {
            // Suppress exceptions in const method
        }

        return total;
    }

    [[nodiscard]] std::string segmentFileName(std::uint64_t id) const
    {
        return baseDir_ + "/segment_" + std::to_string(id) + ".wal";
    }

    static std::uint64_t parseSegmentId(const std::string &path)
    {
        try
        {
            const auto fname = std::filesystem::path(path).filename().string();

            // Expected format: segment_<id>.wal
            const auto pos1 = fname.find('_');
            const auto pos2 = fname.rfind('.');

            if (pos1 == std::string::npos || pos2 == std::string::npos || pos2 <= pos1 + 1)
            {
                return 0;
            }

            const auto idStr = fname.substr(pos1 + 1, pos2 - (pos1 + 1));
            return std::stoull(idStr);
        }
        catch (...)
        {
            return 0;
        }
    }

private:
    std::string baseDir_;
    std::uint64_t segmentSizeBytes_;
    std::uint64_t maxSegments_;

    std::unique_ptr<storage::FileManager> fm_;
    std::unique_ptr<WriteAheadLogIO> walIO_;

    std::uint64_t currentSegmentId_ = 0;
    std::string currentSegmentPath_;

    mutable std::shared_mutex rw_;
    std::vector<WALEntry> entries_;

    // Cache-line aligned atomics to prevent false sharing
    alignas(64) std::atomic<LSN> nextLSN_{1};
    alignas(64) std::atomic<LSN> committedLSN_{0};
    alignas(64) std::atomic<LSN> lastFlushedLSN_{0};
};
