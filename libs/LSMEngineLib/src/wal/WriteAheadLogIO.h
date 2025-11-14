#pragma once
#include <Header.h>
#include <zstd.h>
#include "IWriteAheadLog.h"
#include "config/ConfigManager.h"
#include "fs/FileManager.h"
#include "fs/FileSystemSerializer.h"

class IWriteAheadLogIO
{
public:
    virtual ~IWriteAheadLogIO() = default;

    virtual void append(const WALEntry &entry) = 0;

    virtual void flush() = 0;

    virtual void load(LSN &lastFlushedLSN, std::vector<WALEntry> &out) = 0;

    virtual void rewrite(LSN lastFlushedLSN, const std::vector<WALEntry> &entries) = 0;
};

class WriteAheadLogIO final : public IWriteAheadLogIO
{
public:
    explicit WriteAheadLogIO(storage::FileManager &fm) : fm_(fm)
                                                         , walFilePath_(fm_.path())
                                                         , writer_(fm_, FILE_BUFFER_SIZE)
    {
        if (!fm_.isOpen()) throw std::runtime_error("WriteAheadLogIO requires open FileManager");

        async_ = getConfig<bool>(ConfigNames::FEATURE_ENABLE_WAL_ASYNC, WAL_ASYNC_FLUSH);
        useCompression_ = getConfig<bool>(ConfigNames::WAL_COMPRESSION_ENABLED, WAL_SEGMENT_COMPRESSION);
        fileBufferSize_ = getConfig<size_t>(ConfigNames::WAL_FILE_BUFFER_SIZE_BYTES, FILE_BUFFER_SIZE);
        batchSize_ = getConfig<size_t>(ConfigNames::WAL_BATCH_SIZE, WAL_BATCH_SIZE);
        flushIntervalMs_ = getConfig<size_t>(ConfigNames::WAL_FLUSH_INTERVAL_MS, WAL_ASYNC_FLUSH_INTERVAL_IN_MS);

        fm_.adviseSequential();

        // Set up a compression dictionary
        const auto dictStr = getConfig<std::string>(ConfigNames::WAL_COMPRESSION_DICT, WAL_ZSTD_DICTIONARY);
        if (useCompression_ && !dictStr.empty())
        {
            dictBuffer_.assign(dictStr.begin(), dictStr.end());
            dictContext_ = ZSTD_createCDict(dictBuffer_.data(), dictBuffer_.size(), WAL_SEGMENT_COMPRESSION_LEVEL);
            if (!dictContext_) throw std::runtime_error("Failed to create Zstd dictionary context");
        }

        // Pre-create reusable ZSTD compression context
        if (useCompression_)
        {
            cctx_ = ZSTD_createCCtx();
            if (!cctx_) throw std::runtime_error("Failed to create ZSTD compression context");

            if (dictContext_)
            {
                ZSTD_CCtx_reset(cctx_, ZSTD_reset_session_only);
                ZSTD_CCtx_refCDict(cctx_, dictContext_);
            }
        }

        if (async_)
        {
            stopWorker_.store(false, std::memory_order_relaxed);
            worker_ = std::thread([this] { asyncWorker(); });
        }
    }

    ~WriteAheadLogIO() override
    {
        if (async_)
        {
            {
                std::lock_guard lk(queueMtx_);
                stopWorker_.store(true, std::memory_order_release);
            }
            cv_.notify_one();
            if (worker_.joinable()) worker_.join();
        }

        if (fm_.isOpen())
        {
            writer_.flush();
            writer_.close();
        }

        if (cctx_) ZSTD_freeCCtx(cctx_);
        if (dictContext_) ZSTD_freeCDict(dictContext_);
    }

    void append(const WALEntry &entry) override
    {
        if (async_)
        {
            std::lock_guard lk(queueMtx_);
            entryQueue_.push(entry);
            cv_.notify_one();
        }
        else
        {
            syncBuffer_.push_back(entry);
            if (syncBuffer_.size() >= batchSize_)
            {
                flushSyncBuffer();
            }
        }
    }

    void flush() override
    {
        if (async_)
        {
            std::unique_lock lk(queueMtx_);
            cv_.wait(lk, [this] { return entryQueue_.empty() && !workerWriting_; });
            cv_.notify_all();
        }
        else
        {
            flushSyncBuffer();
            if (fm_.isOpen())
            {
                writer_.flush();
            }
        }
    }

    void load(LSN &lastFlushedLSN, std::vector<WALEntry> &out) override
    {
        const fsser::FileReader reader(fm_);
        const auto fileSize = fm_.size();
        char hdr[4];
        off_t offset = 0;

        try
        {
            reader.readAt(hdr, 4, offset);
        }
        catch (...) { return; }
        offset += 4;

        if (std::strncmp(hdr, MAGIC, 4) != 0)
        {
            std::cerr << "[WAL] Invalid magic header, ignoring file\n";
            return;
        }

        fsser::Serializer::readFixedFrom(reader, offset, lastFlushedLSN);
        offset += static_cast<off_t>(sizeof(LSN));

        while (true)
        {
            WALEntry e;
            if (!readEntry(reader, offset, fileSize, e)) break;
            out.push_back(std::move(e));
        }
    }

    void rewrite(const LSN lastFlushedLSN, const std::vector<WALEntry> &entries) override
    {
        if (async_)
        {
            std::unique_lock lk(queueMtx_);
            constexpr auto timeout = std::chrono::seconds(30);
            const bool success = cv_.wait_for(lk, timeout, [this] {
                return entryQueue_.empty() && !workerWriting_.load(std::memory_order_acquire);
            });

            if (!success)
            {
                throw std::runtime_error("WAL rewrite timeout: queue did not drain");
            }
        }

        const std::string tmpWalFile = walFilePath_ + ".rewrite_tmp";
        storage::FileManager tmpFm(tmpWalFile);
        tmpFm.openForWrite(true, true);
        tmpFm.adviseSequential();

        const size_t rewriteBufferSize = std::max<size_t>(fileBufferSize_, 256 * 1024);
        fsser::FileWriter tmpWriter(tmpFm, rewriteBufferSize);

        // Write header
        tmpWriter.appendRaw(MAGIC, 4);
        fsser::Serializer::writeFixedTo(tmpWriter, lastFlushedLSN);

        std::vector<char> compressBuffer;
        if (useCompression_)
        {
            compressBuffer.reserve(128 * 1024);
        }

        ZSTD_CCtx *rewriteCctx = nullptr;
        if (useCompression_)
        {
            rewriteCctx = ZSTD_createCCtx();
            if (dictContext_)
            {
                ZSTD_CCtx_refCDict(rewriteCctx, dictContext_);
            }
        }

        constexpr size_t batchFlushSize = 1000;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            writeEntryOptimized(tmpWriter, entries[i], compressBuffer, rewriteCctx);

            if ((i + 1) % batchFlushSize == 0)
            {
                tmpWriter.flush();
            }
        }

        if (rewriteCctx) ZSTD_freeCCtx(rewriteCctx);

        tmpWriter.flush();
        tmpFm.flush(storage::FlushMode::FULL_SYNC);
        tmpWriter.close();
        tmpFm.close();

        // File operations - no locks held
        writer_.close();
        fm_.close();

        std::filesystem::rename(tmpWalFile, walFilePath_);

        fm_.openForReadWrite(true, true);
        fm_.adviseSequential();

        writer_.~FileWriter();
        new(&writer_) fsser::FileWriter(fm_, fileBufferSize_);

        headerWritten_.store(true, std::memory_order_release);
    }

private:
    void asyncWorker()
    {
        using namespace std::chrono;
        auto lastFlush = steady_clock::now();

        std::vector<char> compressBuffer;
        if (useCompression_)
        {
            compressBuffer.reserve(128 * 1024);
        }

        ZSTD_CCtx *workerCctx = nullptr;
        if (useCompression_)
        {
            workerCctx = ZSTD_createCCtx();
            if (dictContext_)
            {
                ZSTD_CCtx_refCDict(workerCctx, dictContext_);
            }
        }

        std::vector<WALEntry> batch;
        batch.reserve(batchSize_);

        while (true)
        {
            batch.clear(); {
                bool shouldStop = false;
                std::unique_lock lk(queueMtx_);

                const auto waitTime = entryQueue_.empty()
                                          ? milliseconds(flushIntervalMs_)
                                          : milliseconds(1); // Very short wait when data available

                cv_.wait_for(lk, waitTime, [this] {
                    return !entryQueue_.empty() || stopWorker_.load(std::memory_order_relaxed);
                });

                shouldStop = stopWorker_.load(std::memory_order_relaxed);
                if (shouldStop && entryQueue_.empty()) break;

                // Dequeue batch quickly
                while (!entryQueue_.empty() && batch.size() < batchSize_)
                {
                    batch.push_back(std::move(entryQueue_.front()));
                    entryQueue_.pop();
                }

                // Set workerWriting_ BEFORE releasing lock
                if (!batch.empty())
                {
                    workerWriting_.store(true, std::memory_order_release);
                }
            }

            // Process batch outside lock
            if (!batch.empty())
            {
                ensureHeaderExists();

                for (const auto &entry: batch)
                {
                    writeEntryOptimized(writer_, entry, compressBuffer, workerCctx);
                } {
                    std::lock_guard lk(queueMtx_);
                    workerWriting_.store(false, std::memory_order_release);
                    cv_.notify_all(); // Wake up flush() waiters
                }
            }

            // Time-based flush
            if (const auto now = steady_clock::now(); now - lastFlush >= milliseconds(flushIntervalMs_))
            {
                if (fm_.isOpen())
                {
                    writer_.flush();
                }
                lastFlush = now;
            }
        }

        if (workerCctx) ZSTD_freeCCtx(workerCctx);

        // Final flush and notification
        if (fm_.isOpen())
        {
            writer_.flush();
            fm_.flush(storage::FlushMode::DATA_ONLY);
        } {
            std::lock_guard lk(queueMtx_);
            workerWriting_.store(false, std::memory_order_release);
            cv_.notify_all();
        }
    }

    void flushSyncBuffer()
    {
        if (syncBuffer_.empty()) return;

        ensureHeaderExists();

        std::vector<char> compressBuffer;
        if (useCompression_)
        {
            compressBuffer.reserve(64 * 1024);
        }

        for (const auto &entry: syncBuffer_)
        {
            writeEntryOptimized(writer_, entry, compressBuffer, cctx_);
        }

        writer_.flush();
        syncBuffer_.clear();
    }

    void writeEntryOptimized(fsser::FileWriter &writer, const WALEntry &entry,
                             std::vector<char> &compressBuffer, ZSTD_CCtx *cctx) const
    {
        fsser::Serializer::writeFixedTo(writer, entry.lsn);
        fsser::Serializer::putU8ToWriter(writer, static_cast<uint8_t>(entry.op));
        fsser::Serializer::putStringToWriter(writer, entry.key);

        if (entry.value.has_value())
        {
            const std::string &val = *entry.value;

            // Try compression if enabled and value is large enough
            if (useCompression_ && val.size() > 64)
            {
                const size_t maxSize = ZSTD_compressBound(val.size());
                if (compressBuffer.size() < maxSize)
                {
                    compressBuffer.resize(maxSize);
                }

                size_t cSize;
                if (cctx)
                {
                    ZSTD_CCtx_reset(cctx, ZSTD_reset_session_only);
                    if (dictContext_)
                    {
                        cSize = ZSTD_compress_usingCDict(cctx, compressBuffer.data(), compressBuffer.size(),
                                                         val.data(), val.size(), dictContext_);
                    }
                    else
                    {
                        cSize = ZSTD_compressCCtx(cctx, compressBuffer.data(), compressBuffer.size(),
                                                  val.data(), val.size(), WAL_SEGMENT_COMPRESSION_LEVEL);
                    }
                }
                else
                {
                    cSize = ZSTD_compress(compressBuffer.data(), compressBuffer.size(),
                                          val.data(), val.size(), WAL_SEGMENT_COMPRESSION_LEVEL);
                }

                if (!ZSTD_isError(cSize) && cSize < val.size())
                {
                    // Compression succeeded and is smaller - write compressed with flag
                    fsser::Serializer::putU8ToWriter(writer, 1); // has_value=true
                    fsser::Serializer::putU8ToWriter(writer, 1); // compressed=true
                    fsser::Serializer::putVarintToWriter(writer, cSize);
                    writer.appendRaw(compressBuffer.data(), cSize);
                    return;
                }
            }

            // No compression or compression failed/not beneficial - write uncompressed
            fsser::Serializer::putU8ToWriter(writer, 1); // has_value=true
            fsser::Serializer::putU8ToWriter(writer, 0); // compressed=false
            fsser::Serializer::putStringToWriter(writer, val);
        }
        else
        {
            // No value
            fsser::Serializer::putU8ToWriter(writer, 0); // has_value=false
        }
    }

    void ensureHeaderExists()
    {
        // Fast path without any locks
        if (headerWritten_.load(std::memory_order_acquire)) return;

        // Slow path with lock
        std::lock_guard lk(headerMtx_);
        if (headerWritten_.load(std::memory_order_relaxed)) return;

        if (const auto sz = fm_.size(); sz == 0)
        {
            writer_.appendRaw(MAGIC, 4);
            fsser::Serializer::writeFixedTo(writer_, static_cast<LSN>(0));
            writer_.flush();
            fm_.flush(storage::FlushMode::DATA_ONLY);
            headerWritten_.store(true, std::memory_order_release);
            return;
        }

        try
        {
            const fsser::FileReader reader(fm_);
            char hdr[4];
            reader.readAt(hdr, 4, 0);
            headerWritten_.store(
                std::strncmp(hdr, MAGIC, 4) == 0,
                std::memory_order_release
            );
        }
        catch (...)
        {
            headerWritten_.store(true, std::memory_order_release);
        }
    }

    bool readEntry(const fsser::FileReader &r, off_t &offset, const size_t fileSize, WALEntry &e) const
    {
        if (offset + sizeof(LSN) + 1 > static_cast<off_t>(fileSize)) return false;

        if (!fsser::Serializer::getFixedFromReader(r, offset, fileSize, e.lsn)) return false;

        uint8_t op;
        if (!fsser::Serializer::getU8FromReader(r, offset, fileSize, op)) return false;
        e.op = static_cast<::WALOpType>(op);

        if (!fsser::Serializer::getStringFromReader(r, offset, fileSize, e.key)) return false;

        // Read has_value flag
        uint8_t hasValue;
        if (!fsser::Serializer::getU8FromReader(r, offset, fileSize, hasValue)) return false;

        if (hasValue == 0)
        {
            // No value
            e.value = std::nullopt;
            return true;
        }

        // Read compressed flag
        uint8_t isCompressed;
        if (!fsser::Serializer::getU8FromReader(r, offset, fileSize, isCompressed)) return false;

        if (isCompressed == 0)
        {
            // Uncompressed value
            std::string val;
            if (!fsser::Serializer::getStringFromReader(r, offset, fileSize, val)) return false;
            e.value = std::move(val);
            return true;
        }

        // Compressed value - read size and decompress
        uint64_t compressedSize;
        if (!fsser::Serializer::getVarintFromReader(r, offset, fileSize, compressedSize)) return false;

        if (offset + static_cast<off_t>(compressedSize) > static_cast<off_t>(fileSize)) return false;

        // Read compressed data
        std::vector<char> compressedData(compressedSize);
        r.readAt(compressedData.data(), compressedSize, offset);
        offset += static_cast<off_t>(compressedSize);

        // Decompress
        const size_t bound = ZSTD_getFrameContentSize(compressedData.data(), compressedSize);

        if (bound == ZSTD_CONTENTSIZE_ERROR || bound == ZSTD_CONTENTSIZE_UNKNOWN)
        {
            std::cerr << "[WAL] Invalid compressed frame at offset " << offset << "\n";
            return false;
        }

        if (bound <= 8192)
        {
            // Use stack buffer for small values
            char stackBuf[8192];
            const size_t dSize = ZSTD_decompress(stackBuf, bound, compressedData.data(), compressedSize);
            if (ZSTD_isError(dSize))
            {
                std::cerr << "[WAL] Decompression error: " << ZSTD_getErrorName(dSize) << "\n";
                return false;
            }
            e.value = std::string(stackBuf, dSize);
        }
        else
        {
            // Use heap buffer for large values
            std::vector<char> heapBuf(bound);
            const size_t dSize = ZSTD_decompress(heapBuf.data(), heapBuf.size(), compressedData.data(), compressedSize);
            if (ZSTD_isError(dSize))
            {
                std::cerr << "[WAL] Decompression error: " << ZSTD_getErrorName(dSize) << "\n";
                return false;
            }
            e.value = std::string(heapBuf.data(), dSize);
        }

        return true;
    }

private:
    static constexpr auto MAGIC = "WALH";

    storage::FileManager &fm_;
    std::string walFilePath_;
    fsser::FileWriter writer_;

    bool async_ = false;
    bool useCompression_ = false;
    size_t fileBufferSize_;
    size_t batchSize_;
    size_t flushIntervalMs_;

    std::vector<char> dictBuffer_;
    ZSTD_CDict *dictContext_ = nullptr;
    ZSTD_CCtx *cctx_ = nullptr;

    // Async mode
    std::thread worker_;
    std::queue<WALEntry> entryQueue_;
    std::mutex queueMtx_;
    std::condition_variable cv_;
    std::atomic<bool> stopWorker_{false};
    std::atomic<bool> workerWriting_{false};

    // Sync mode batching
    std::vector<WALEntry> syncBuffer_;

    std::atomic<bool> headerWritten_{false};
    std::mutex headerMtx_;
};
