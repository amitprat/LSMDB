#pragma once
#include <Header.h>
#include "Constants.h"
#include "MemTable.h"
#include "config/ConfigManager.h"
#include "logger/BufferedAsyncLogger.h"
#include "sstable/SSTableAccessMgr.h"
#include "tools/Metrics.h"
#include "wal/ShardedWriteAheadLog.h"
#include "wal/WriteAheadLog.h"

class ILSMEngine
{
public:
    virtual ~ILSMEngine() = default;

    virtual void put(const Key &key, const Value &val) = 0;

    virtual void del(const Key &key) = 0;

    virtual ValueType get(const Key &key) = 0;

    virtual MemTableMap rangeScan(const Key &start, const Key &end) = 0;

    virtual MemTableMap scan() = 0;

    virtual bool flush() = 0;

    virtual bool compact() = 0;
};

class LSMEngine final : public ILSMEngine
{
public:
    explicit LSMEngine(const std::string &dataDir, const DatabaseConfiguration &databaseConfig) : dataDir_(dataDir)
    {
        LOG(LogLevel::Info, "Initializing LSM Engine, dataDir:{}", dataDir);

        std::filesystem::create_directories(dataDir);

        memTableSizeLimit_ = getConfig<std::size_t>(ConfigNames::MEMTABLE_SIZE_LIMIT, databaseConfig.memTableSizeLimit);
        memTable_ = std::make_unique<MemTable>(memTableSizeLimit_);

        const bool enableSharding = getConfig<bool>(ConfigNames::FEATURE_ENABLE_WAL_SHARDING, WAL_ENABLE_SHARDING);
        const auto shardCount = getConfig<std::uint64_t>(ConfigNames::WAL_SHARD_COUNT, WAL_SHARD_COUNT);

        LOG(LogLevel::Info, "enableSharding: {}, shardCount: {}", enableSharding, shardCount);
        if (enableSharding && shardCount > 1)
        {
            writeAheadLog_ = std::make_unique<ShardedWriteAheadLog>(dataDir, shardCount);
        }
        else
        {
            writeAheadLog_ = std::make_unique<WriteAheadLog>(dataDir);
        }

        ssTableAccessMgr_ = std::make_unique<SSTableAccessMgr>(dataDir, databaseConfig);

        recover();
        startBackgroundThreads();
    }

    ~LSMEngine() override
    {
        LOG(LogLevel::Info, "Destroying LSM Engine.");

        stopBackgroundThreads();

        // Final flush of remaining data
        try
        {
            if (memTable_ && !memTable_->isEmpty())
            {
                flushMemTableSync();
            }
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "Exception during final flush: {}", e.what());
        }
        catch (...)
        {
            LOG(LogLevel::Error, "Unknown exception during final flush");
        }
    }

    void put(const Key &key, const Value &value) override
    {
        LSM_COUNTER_ADD(MetricId::LsmWritePutCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmWritePutLatency, MetricsComponentId::LsmFrontDoor);

        // Add to the memtable with read lock (allows concurrent reads)
        {
            const auto lsn = appendToWAL(WALOpType::PUT, key, value);
            const auto valueType = ValueType{.value = value, .tombstone = false, .seqNum = lsn};

            ReadLock lock(rwMutex_);
            memTable_->put(key, valueType);
        }

        // Check if flush needed and trigger asynchronously
        if (memTable_->isFull())
        {
            triggerAsyncFlush();
        }
    }

    void del(const Key &key) override
    {
        LSM_COUNTER_ADD(MetricId::LsmWriteDelCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmWriteDelLatency, MetricsComponentId::LsmFrontDoor);

        // Add to the memtable with read lock (allows concurrent reads)
        {
            const auto lsn = appendToWAL(WALOpType::DEL, key, "");
            const auto val = ValueType{.tombstone = true, .seqNum = lsn};
            ReadLock lock(rwMutex_);
            memTable_->del(key, val);
        }

        if (memTable_->isFull())
        {
            triggerAsyncFlush();
        }
    }

    [[nodiscard]] ValueType get(const Key &key) override
    {
        LSM_COUNTER_ADD(MetricId::LsmReadGetCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmReadGetLatency, MetricsComponentId::LsmFrontDoor);

        // 1. Check the current memtable (with read lock for consistency)
        {
            ReadLock lock(rwMutex_);
            try
            {
                return memTable_->get(key);
            }
            catch (const KeyNotFound &)
            {
            }
        }

        // 2. Check immutable memtables (most recent first)
        {
            std::lock_guard<std::mutex> lock(immutableMutex_);
            for (const auto &immutTable: immutableMemTables_)
            {
                try
                {
                    return immutTable->get(key);
                }
                catch (const KeyNotFound &)
                {
                }
            }
        }

        // 3. Read from SSTables
        if (ssTableAccessMgr_)
        {
            auto val = ssTableAccessMgr_->get(key);
            if (val.tombstone)
            {
                throw KeyDeletedException(key);
            }
            return val;
        }

        throw KeyNotFound(key);
    }

    MemTableMap rangeScan(const Key &start, const Key &end) override
    {
        LSM_COUNTER_ADD(MetricId::LsmReadRangeCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmReadRangeLatency, MetricsComponentId::LsmFrontDoor);

        MemTableMap result;

        // 1. Current memtable
        {
            ReadLock lock(rwMutex_);
            for (const auto &[key, value]: memTable_->data())
            {
                if (key >= start && key <= end)
                {
                    result[key] = value;
                }
            }
        }

        // 2. Immutable memtables (newest first)
        {
            std::lock_guard<std::mutex> lock(immutableMutex_);
            for (const auto &immutTable: immutableMemTables_)
            {
                for (const auto &[key, value]: immutTable->data())
                {
                    if (key >= start && key <= end && !result.contains(key))
                    {
                        result[key] = value;
                    }
                }
            }
        }

        // 3. SSTables
        if (ssTableAccessMgr_)
        {
            const auto sstResult = ssTableAccessMgr_->rangeScan(start, end);
            for (const auto &[key, value]: sstResult)
            {
                if (!result.contains(key))
                {
                    result[key] = value;
                }
            }
        }

        // 4. Remove tombstones
        std::erase_if(result, [](const auto &kv) {
            return kv.second.tombstone;
        });

        return result;
    }

    MemTableMap scan() override
    {
        LSM_COUNTER_ADD(MetricId::LsmReadScanCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmReadScanLatency, MetricsComponentId::LsmFrontDoor);

        MemTableMap result;

        // 1. Current memtable
        {
            ReadLock lock(rwMutex_);
            result = memTable_->data();
        }

        // 2. Immutable memtables
        {
            std::lock_guard<std::mutex> lock(immutableMutex_);
            for (const auto &immutTable: immutableMemTables_)
            {
                for (const auto &[key, value]: immutTable->data())
                {
                    if (!result.contains(key))
                    {
                        result[key] = value;
                    }
                }
            }
        }

        // 3. SSTables
        if (ssTableAccessMgr_)
        {
            const auto sstResult = ssTableAccessMgr_->scan();
            for (const auto &[key, value]: sstResult)
            {
                if (!result.contains(key))
                {
                    result[key] = value;
                }
            }
        }

        // 4. Remove tombstones
        std::erase_if(result, [](const auto &kv) {
            return kv.second.tombstone;
        });

        return result;
    }

    bool flush() override
    {
        LOG(LogLevel::Info, "Flush LSM Engine Sync.");
        return flushMemTableSync();
    }

    bool compact() override
    {
        LOG(LogLevel::Info, "Performing LSM Compaction Sync.");

        LSM_COUNTER_ADD(MetricId::LsmCompactCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmCompactLatency, MetricsComponentId::LsmFrontDoor);

        if (!flushMemTableSync())
        {
            return false;
        }

        bool allSucceeded = true;
        for (size_t lvl = 0; lvl + 1 < ssTableAccessMgr_->getMaxLevels(); ++lvl)
        {
            if (ssTableAccessMgr_->compactLevel(lvl))
            {
                LOG(LogLevel::Info, "Compacted level {}", lvl);
            }
            else
            {
                LOG(LogLevel::Warn, "Compaction failed for level {}", lvl);
                allSucceeded = false;
            }
        }

        return allSucceeded;
    }

private:
    bool flushMemTableSync()
    {
        LOG(LogLevel::Info, "Flushing MemTable synchronously.");

        LSM_COUNTER_ADD(MetricId::LsmFlushCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmFlushLatency, MetricsComponentId::LsmFrontDoor);

        std::unique_ptr<MemTable> toFlush;

        // Create an immutable snapshot
        {
            WriteLock lock(rwMutex_);
            if (!memTable_ || memTable_->isEmpty())
            {
                return false;
            }

            memTable_->markImmutable();
            toFlush = std::move(memTable_);
            memTable_ = std::make_unique<MemTable>(memTableSizeLimit_);
        }

        try
        {
            LSM_COUNTER_ADD_N(MetricId::LsmFlushBytes, MetricsComponentId::LsmFrontDoor,
                              toFlush->approxSizeBytes());

            ssTableAccessMgr_->flushMemTableToSegment(toFlush->data());

            const auto currentLSN = writeAheadLog_->getCurrentLSN();
            truncateWAL(currentLSN);

            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "flushMemTable failed: {}", e.what());
            return false;
        }
    }

    void triggerAsyncFlush()
    {
        std::unique_ptr<MemTable> toFlush;

        // Create an immutable snapshot and swap
        {
            WriteLock lock(rwMutex_);
            if (!memTable_ || memTable_->isEmpty() || !memTable_->isFull())
            {
                return;
            }

            memTable_->markImmutable();
            toFlush = std::move(memTable_);
            memTable_ = std::make_unique<MemTable>(memTableSizeLimit_);
        }

        // Add to the queue for background flushing
        {
            std::lock_guard<std::mutex> lock(immutableMutex_);
            immutableMemTables_.push_front(std::move(toFlush));
        }

        // Notify flush thread
        flushCv_.notify_one();
    }

    LSN appendToWAL(const WALOpType op, const Key &key, const Value &val) const
    {
        if (op == WALOpType::PUT)
        {
            return writeAheadLog_->appendPut(key, val);
        }
        else if (op == WALOpType::DEL)
        {
            return writeAheadLog_->appendDel(key);
        }
        return 0;
    }

    void truncateWAL(const LSN lastFlushedLSN) const
    {
        LOG(LogLevel::Info, "Truncate WAL up to {}", lastFlushedLSN);

        LSM_COUNTER_ADD(MetricId::LsmTruncateCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmTruncateLatency, MetricsComponentId::LsmFrontDoor);

        writeAheadLog_->notifyFlush(lastFlushedLSN);
    }

    void recover()
    {
        LOG(LogLevel::Info, "Performing LSM Engine Recovery.");

        LSM_COUNTER_ADD(MetricId::LsmRecoveryCount, MetricsComponentId::LsmFrontDoor);
        LSM_SCOPED_TIMER(MetricId::LsmRecoveryLatency, MetricsComponentId::LsmFrontDoor);

        uint64_t replayedRecords = 0;
        writeAheadLog_->replay([this, &replayedRecords](const WALOpType &op, const Key &key, const ValueType &value) {
            if (op == WALOpType::PUT)
            {
                memTable_->put(key, value);
            }
            else if (op == WALOpType::DEL)
            {
                memTable_->del(key, value);
            }
            replayedRecords++;

            if (memTable_->isFull())
            {
                flushMemTableSync();
            }
        });

        if (!memTable_->isEmpty())
        {
            flushMemTableSync();
        }

        LOG(LogLevel::Info, "Recovered {} records from WAL.", replayedRecords);
    }

    void startBackgroundThreads()
    {
        LOG(LogLevel::Info, "Starting LSM Engine Background Threads.");

        // Flush thread
        flushThread_ = std::thread([this]() {
            while (!stopThreads_.load(std::memory_order_acquire))
            {
                std::unique_ptr<MemTable> toFlush;

                // get memtable to flush
                {
                    std::unique_lock<std::mutex> lk(flushMutex_);
                    flushCv_.wait_for(lk, std::chrono::milliseconds(FLUSH_INTERVAL_IN_MS), [this]() {
                        std::lock_guard<std::mutex> lock(immutableMutex_);
                        return stopThreads_.load(std::memory_order_relaxed) || !immutableMemTables_.empty();
                    });

                    if (stopThreads_.load(std::memory_order_relaxed))
                    {
                        break;
                    }

                    // Get oldest immutable memtable
                    {
                        std::lock_guard<std::mutex> lock(immutableMutex_);
                        if (!immutableMemTables_.empty())
                        {
                            toFlush = std::move(immutableMemTables_.back());
                            immutableMemTables_.pop_back();
                        }
                    }
                }

                if (!toFlush || toFlush->data().empty())
                {
                    continue;
                }

                try
                {
                    LSM_COUNTER_ADD(MetricId::LsmFlushCount, MetricsComponentId::LsmFrontDoor);
                    LSM_SCOPED_TIMER(MetricId::LsmFlushLatency, MetricsComponentId::LsmFrontDoor);
                    LSM_COUNTER_ADD_N(MetricId::LsmFlushBytes, MetricsComponentId::LsmFrontDoor, toFlush->approxSizeBytes());

                    ssTableAccessMgr_->flushMemTableToSegment(toFlush->data());
                    toFlush.reset();

                    const auto currentLSN = writeAheadLog_->getCurrentLSN();
                    truncateWAL(currentLSN);

                    LOG(LogLevel::Info, "Flushed MemTable up to LSN {}", currentLSN);
                }
                catch (const std::exception &e)
                {
                    LOG(LogLevel::Error, "Flush error: {}", e.what());
                }
            }
        });

        // Compaction thread
        compactionThread_ = std::thread([this]() {
            while (!stopThreads_.load(std::memory_order_acquire))
            {
                {
                    std::unique_lock<std::mutex> lk(compactionMutex_);
                    compactionCv_.wait_for(lk, std::chrono::seconds(COMPACTION_INTERVAL_IN_SEC), [this]() {
                        return stopThreads_.load(std::memory_order_relaxed);
                    });
                }

                if (stopThreads_.load(std::memory_order_relaxed))
                {
                    break;
                }

                try
                {
                    LSM_COUNTER_ADD(MetricId::LsmCompactCount, MetricsComponentId::LsmFrontDoor);
                    LSM_SCOPED_TIMER(MetricId::LsmCompactLatency, MetricsComponentId::LsmFrontDoor);

                    for (size_t lvl = 0; lvl + 1 < ssTableAccessMgr_->getMaxLevels(); ++lvl)
                    {
                        if (stopThreads_.load(std::memory_order_relaxed))
                        {
                            break;
                        }

                        if (ssTableAccessMgr_->compactLevel(lvl))
                        {
                            LOG(LogLevel::Info, "Compaction completed for level {}", lvl);
                        }
                        else
                        {
                            LOG(LogLevel::Warn, "Compaction failed for level {}", lvl);
                        }
                    }
                }
                catch (const std::exception &e)
                {
                    LOG(LogLevel::Error, "Compaction error: {}", e.what());
                }
                catch (...)
                {
                    LOG(LogLevel::Error, "Unknown compaction error");
                }
            }
        });
    }

    void stopBackgroundThreads()
    {
        LOG(LogLevel::Info, "Stopping background threads.");

        stopThreads_.store(true, std::memory_order_release);

        flushCv_.notify_all();
        compactionCv_.notify_all();

        if (flushThread_.joinable())
        {
            flushThread_.join();
        }
        if (compactionThread_.joinable())
        {
            compactionThread_.join();
        }

        LOG(LogLevel::Info, "Background threads stopped.");
    }

private:
    // Configuration
    std::string dataDir_;
    std::atomic<size_t> memTableSizeLimit_{};

    // Storage components
    std::unique_ptr<MemTable> memTable_;
    std::deque<std::unique_ptr<MemTable>> immutableMemTables_;
    std::unique_ptr<IWriteAheadLog> writeAheadLog_;
    std::unique_ptr<SSTableAccessMgr> ssTableAccessMgr_;

    // Synchronization
    mutable std::shared_mutex rwMutex_;
    mutable std::mutex immutableMutex_;

    // Thread management
    std::atomic<bool> stopThreads_{false};
    std::thread flushThread_;
    std::thread compactionThread_;

    // Flush coordination
    std::condition_variable flushCv_;
    std::mutex flushMutex_;

    // Compaction coordination
    std::condition_variable compactionCv_;
    std::mutex compactionMutex_;

    // Configuration constants
    static constexpr int FLUSH_INTERVAL_IN_MS = 100;
    static constexpr int COMPACTION_INTERVAL_IN_SEC = 10;

    using ReadLock = std::shared_lock<std::shared_mutex>;
    using WriteLock = std::unique_lock<std::shared_mutex>;
};
