#pragma once
#include <Header.h>
#include "IWriteAheadLog.h"
#include "SegmentedWriteAheadLog.h"
#include <future>

class ShardedWriteAheadLog final : public IWriteAheadLog
{
public:
    ShardedWriteAheadLog(std::string baseDir, const size_t shardCount) : shardCount_(shardCount),
                                                                         perShardNextLSN_(shardCount),
                                                                         baseDir_(std::move(baseDir))
    {
        if (shardCount_ == 0 || shardCount_ > 1024)
        {
            throw std::invalid_argument("ShardedWriteAheadLog: shardCount must be in range [1, 1024]");
        }

        const std::string walRoot = makePath(baseDir_, WAL_FOLDER);
        std::filesystem::create_directories(walRoot);

        // Pre-allocate shard vector for better cache locality
        shards_.reserve(shardCount_);

        // Parallel shard initialization for a faster startup
        std::vector<std::future<std::unique_ptr<SegmentedWriteAheadLog>>> futures;
        futures.reserve(shardCount_);

        for (size_t i = 0; i < shardCount_; ++i)
        {
            futures.push_back(std::async(std::launch::async, [this, i, &walRoot]() {
                const std::string shardDir = walRoot + "/shard_" + std::to_string(i);
                std::filesystem::create_directories(shardDir);
                return std::make_unique<SegmentedWriteAheadLog>(shardDir);
            }));
        }

        // Collect initialized shards
        for (auto &fut: futures)
        {
            shards_.push_back(fut.get());
        }

        // Find max LSN across all shards
        LSN maxLsn = 0;
        for (const auto &wal: shards_)
        {
            maxLsn = std::max(maxLsn, wal->getCurrentLSN());
        }

        nextLSN_.store(maxLsn + 1, std::memory_order_relaxed);
        lastFlushedLSN_.store(maxLsn, std::memory_order_relaxed);

        // Initialize a per-shard LSN cache for better contention
        for (size_t i = 0; i < shardCount_; ++i)
        {
            perShardNextLSN_[i].store(0, std::memory_order_relaxed);
        }
    }

    ~ShardedWriteAheadLog() override = default;

    [[nodiscard]] LSN appendPut(const Key &key, const Value &val) override
    {
        const size_t shardIdx = shardIndexForKey(key);
        const auto &shardWal = shards_[shardIdx];

        const LSN lsn = nextLSN_.fetch_add(1, std::memory_order_relaxed);
        shardWal->appendEntry(WALEntry{lsn, WALOpType::PUT, key, val});

        return lsn;
    }

    [[nodiscard]] LSN appendDel(const Key &key) override
    {
        const size_t shardIdx = shardIndexForKey(key);
        const auto &shardWal = shards_[shardIdx];

        const LSN lsn = nextLSN_.fetch_add(1, std::memory_order_relaxed);
        shardWal->appendEntry(WALEntry{lsn, WALOpType::DEL, key, std::nullopt});

        return lsn;
    }

    void appendEntry(const WALEntry &entry) override
    {
        const size_t shardIdx = shardIndexForKey(entry.key);
        shards_[shardIdx]->appendEntry(std::move(entry));
    }

    void appendBatch(const std::vector<WALEntry> &entries) override
    {
        if (entries.empty()) return;

        // Partition entries by shard for parallel appending
        std::vector<std::vector<WALEntry>> shardBatches(shardCount_);
        for (const auto &entry: entries)
        {
            const size_t shardIdx = shardIndexForKey(entry.key);
            shardBatches[shardIdx].push_back(entry);
        }

        // Parallel append to each shard
        std::vector<std::future<void>> futures;
        futures.reserve(shardCount_);
        for (size_t i = 0; i < shardCount_; ++i)
        {
            if (!shardBatches[i].empty())
            {
                futures.push_back(std::async(std::launch::async, [this, i, &shardBatches]() {
                    shards_[i]->appendBatch(shardBatches[i]);
                }));
            }
        }

        // Wait for all to complete
        for (auto &fut: futures)
        {
            fut.get();
        }
    }

    [[nodiscard]] LSN getCurrentLSN() const noexcept override
    {
        return nextLSN_.load(std::memory_order_acquire) - 1;
    }

    void undo(const LSN undoUptoLSN) override
    {
        // Parallel undo across shards
        std::vector<std::future<void>> futures;
        futures.reserve(shardCount_);
        for (auto &wal: shards_)
        {
            futures.push_back(std::async(std::launch::async, [&wal, undoUptoLSN]() {
                wal->undo(undoUptoLSN);
            }));
        }

        for (auto &fut: futures)
        {
            fut.get();
        }
        nextLSN_.store(undoUptoLSN + 1, std::memory_order_release);
    }

    void notifyFlush(const LSN lsn) override
    {
        nextLSN_.store(lsn, std::memory_order_release);

        // Parallel notify to shards
        std::vector<std::future<void>> futures;
        futures.reserve(shardCount_);
        for (auto &wal: shards_)
        {
            futures.push_back(std::async(std::launch::async, [&wal, lsn]() {
                wal->notifyFlush(lsn);
            }));
        }

        for (auto &fut: futures)
        {
            fut.get();
        }
    }

    void sync() override
    {
        std::vector<std::future<void>> futures;
        futures.reserve(shardCount_);
        for (auto &wal: shards_)
        {
            futures.push_back(std::async(std::launch::async, [&wal]() {
                wal->sync();
            }));
        }

        for (auto &fut: futures)
        {
            fut.get();
        }
    }

    void replay(ReplayFn fn) const override
    {
        std::vector<std::future<std::vector<WALEntry>>> futures;
        futures.reserve(shardCount_);
        for (const auto &wal: shards_)
        {
            futures.push_back(std::async(std::launch::async, [&wal]() {
                std::vector<WALEntry> entries;
                LSN ignored = 0;
                wal->rawLoad(ignored, entries);
                return entries;
            }));
        }

        // Collect all entries
        std::vector<WALEntry> allEntries;
        size_t totalEstimate = 0;

        for (auto &fut: futures)
        {
            auto entries = fut.get();
            totalEstimate += entries.size();
            allEntries.insert(allEntries.end(),
                              std::make_move_iterator(entries.begin()),
                              std::make_move_iterator(entries.end()));
        }

        // Sort by LSN for correct replay order
        ranges::sort(allEntries, [](const WALEntry &a, const WALEntry &b) {
            return a.lsn < b.lsn;
        });

        // Replay in order with zero-copy string_view
        for (const auto &[lsn, op, key, value]: allEntries)
        {
            ValueType valueType{
                .value = value.value_or(std::string{}),
                .tombstone = !value.has_value(),
                .seqNum = lsn
            };
            fn(op, key, valueType);
        }
    }

    // Additional sharding-specific methods
    [[nodiscard]] size_t getShardCount() const noexcept { return shardCount_; }

    [[nodiscard]] const SegmentedWriteAheadLog *getShard(const size_t idx) const
    {
        if (idx >= shardCount_) return nullptr;
        return shards_[idx].get();
    }

private:
    [[nodiscard]] size_t shardIndexForKey(const Key &key) const noexcept
    {
        // Use a better hash distribution
        const size_t hash = std::hash<Key>{}(key);

        // Fast modulo for power-of-2 shard counts
        if ((shardCount_ & (shardCount_ - 1)) == 0)
        {
            return hash & (shardCount_ - 1);
        }

        // Fallback to modulo for non-power-of-2
        return hash % shardCount_;
    }

private:
    size_t shardCount_;
    std::string baseDir_;
    std::vector<std::unique_ptr<SegmentedWriteAheadLog>> shards_;

    // Global LSN tracking
    alignas(64) std::atomic<LSN> nextLSN_{1};
    alignas(64) std::atomic<LSN> lastFlushedLSN_{0};

    // Per-shard LSN cache to reduce contention (cache-line aligned)
    std::vector<std::atomic<LSN>> perShardNextLSN_;
};
