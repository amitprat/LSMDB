#pragma once
#include <Header.h>
#include "HotKeyCache.h"
#include "SSTableManager.h"

class ISSTableAccessMgr
{
public:
    virtual ~ISSTableAccessMgr() = default;

    [[nodiscard]] virtual ValueType get(const std::string &key) const = 0;

    [[nodiscard]] virtual bool contains(const std::string &key) const = 0;

    [[nodiscard]] virtual MemTableMap rangeScan(const std::string &startKey, const std::string &endKey) const = 0;

    [[nodiscard]] virtual MemTableMap scan() const = 0;

    virtual void flushMemTableToSegment(const MemTableMap &memTable) = 0;

    [[nodiscard]] virtual uint32_t levels() const = 0;

    [[nodiscard]] virtual uint32_t getMaxLevels() const = 0;

    [[nodiscard]] virtual bool compactLevel(size_t level) = 0;

    virtual void compact() = 0;
};

class SSTableAccessMgr final : public ISSTableAccessMgr
{
public:
    explicit SSTableAccessMgr(const std::string &dataDir,
                              const DatabaseConfiguration &databaseConfig) : hotCacheMaxSize_(databaseConfig.hotCacheSize),
                                                                             hotCache_(databaseConfig.hotCacheSize),
                                                                             spSSTable_(std::make_unique<SSTableManager>(dataDir, databaseConfig)),
                                                                             cacheHits_(0),
                                                                             cacheMisses_(0),
                                                                             cacheInvalidations_(0)
    {
        LOG(LogLevel::Info, "SSTableAccessMgr initialized with hot cache size: {}", hotCacheMaxSize_);
    }

    [[nodiscard]] ValueType get(const std::string &key) const override
    {
        LOG(LogLevel::Debug, "SSTableAccessMgr::get key={}", key);
        LSM_COUNTER_ADD(MetricId::SSTableAccessMgrGetCount, MetricsComponentId::SSTable);
        LSM_SCOPED_TIMER(MetricId::SSTableAccessMgrGetLatency, MetricsComponentId::SSTable);

        // Try hot cache first (lock-free read if cache is thread-safe)
        try
        {
            if (auto cached = hotCache_.get(key))
            {
                cacheHits_.fetch_add(1, std::memory_order_relaxed);
                LSM_COUNTER_ADD(MetricId::SSTableAccessMgrHotCacheHitCount, MetricsComponentId::SSTableAccessMgr);
                LOG(LogLevel::Debug, "HotCache hit for key={}", key);
                return *cached;
            }
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Warn, "Cache lookup error for key={}: {}", key, e.what());
            // Continue to SSTable lookup
        }

        // Cache miss - query SSTable
        cacheMisses_.fetch_add(1, std::memory_order_relaxed);
        LSM_COUNTER_ADD(MetricId::SSTableAccessMgrHotCacheMissCount, MetricsComponentId::SSTableAccessMgr);

        ValueType val;
        try
        {
            val = spSSTable_->get(key);
        }
        catch (const KeyNotFound &)
        {
            LOG(LogLevel::Debug, "Key not found in SSTable: {}", key);
            throw;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "SSTable get failed for key={}: {}", key, e.what());
            throw;
        }

        // Only cache non-tombstone values to avoid cache pollution
        if (!val.tombstone)
        {
            try
            {
                hotCache_.put(key, val);
                LOG(LogLevel::Debug, "Cached value for key={}", key);
            }
            catch (const std::exception &e)
            {
                LOG(LogLevel::Warn, "Failed to cache value for key={}: {}", key, e.what());
            }
        }

        return val;
    }

    [[nodiscard]] bool contains(const std::string &key) const override
    {
        // Check hot cache first
        try
        {
            if (hotCache_.contains(key))
            {
                const auto cached = hotCache_.get(key);
                if (cached && !cached->tombstone)
                {
                    return true;
                }
            }
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Warn, "Cache contains check error for key={}: {}", key, e.what());
        }

        // Fall back to SSTable
        try
        {
            return spSSTable_->contains(key);
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "SSTable contains failed for key={}: {}", key, e.what());
            return false;
        }
    }

    void flushMemTableToSegment(const MemTableMap &memTable) override
    {
        LOG(LogLevel::Info, "SSTableAccessMgr::flushMemTableToSegment entries={}", memTable.size());
        if (memTable.empty())
        {
            LOG(LogLevel::Warn, "flushMemTableToSegment called with empty MemTable");
            return;
        }

        try
        {
            // Flush to SSTable
            spSSTable_->addSortedRun(memTable);

            // CRITICAL: Invalidate cache entries that may be affected by this flush
            // New data may have newer sequence numbers that override cached values
            invalidateCacheForKeys(memTable);

            LOG(LogLevel::Info, "Successfully flushed {} entries to SSTable", memTable.size());
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "Failed to flush memtable: {}", e.what());
            throw;
        }
    }

    [[nodiscard]] MemTableMap rangeScan(const std::string &startKey, const std::string &endKey) const override
    {
        LOG(LogLevel::Debug, "SSTableAccessMgr::rangeScan start={} end={}", startKey, endKey);
        if (startKey > endKey)
        {
            LOG(LogLevel::Warn, "Invalid range scan: start={} > end={}", startKey, endKey);
            return {};
        }

        try
        {
            return spSSTable_->rangeScan(startKey, endKey);
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "Range scan failed [start={}, end={}]: {}", startKey, endKey, e.what());
            throw;
        }
    }

    [[nodiscard]] MemTableMap scan() const override
    {
        LOG(LogLevel::Info, "SSTableAccessMgr::scan (full scan)");
        try
        {
            return spSSTable_->scan();
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "Full scan failed: {}", e.what());
            throw;
        }
    }

    [[nodiscard]] uint32_t levels() const override
    {
        try
        {
            return static_cast<uint32_t>(spSSTable_->getLevels().size());
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "Failed to get levels: {}", e.what());
            return 0;
        }
    }

    [[nodiscard]] uint32_t getMaxLevels() const override
    {
        try
        {
            return spSSTable_->getMaxLevels();
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "Failed to get max levels: {}", e.what());
            return 0;
        }
    }

    bool compactLevel(const size_t level) override
    {
        LOG(LogLevel::Info, "SSTableAccessMgr::compactLevel level={}", level);
        return spSSTable_->compactLevel(level);
    }

    void compact() override
    {
        LOG(LogLevel::Info, "SSTableAccessMgr::compact");
        spSSTable_->compact();
    }

private: // Additional utility methods for diagnostics
    [[nodiscard]] size_t getCacheSize() const
    {
        try
        {
            return hotCache_.size();
        }
        catch (...)
        {
            return 0;
        }
    }

    [[nodiscard]] double getCacheHitRate() const
    {
        const uint64_t hits = cacheHits_.load(std::memory_order_relaxed);
        const uint64_t misses = cacheMisses_.load(std::memory_order_relaxed);
        const uint64_t total = hits + misses;

        if (total == 0) return 0.0;
        return static_cast<double>(hits) / static_cast<double>(total);
    }

    void logCacheStats() const
    {
        uint64_t hits = cacheHits_.load(std::memory_order_relaxed);
        uint64_t misses = cacheMisses_.load(std::memory_order_relaxed);
        uint64_t invalidations = cacheInvalidations_.load(std::memory_order_relaxed);
        double hitRate = getCacheHitRate();

        LOG(LogLevel::Info, "Cache Stats: size={}/{}, hits={}, misses={}, hit_rate={:.2f}%, invalidations={}",
            getCacheSize(), hotCacheMaxSize_, hits, misses, hitRate * 100.0, invalidations);
    }

private:
    void invalidateCacheForKeys(const MemTableMap &keys) const
    {
        try
        {
            size_t invalidated = 0;
            for (const auto &key: keys | views::keys)
            {
                if (hotCache_.contains(key))
                {
                    hotCache_.remove(key);
                    invalidated++;
                }
            }

            if (invalidated > 0)
            {
                LOG(LogLevel::Debug, "Invalidated {} cache entries after flush", invalidated);
                cacheInvalidations_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Warn, "Failed to invalidate specific cache entries: {}", e.what());
            // Fall back to full invalidation
            try
            {
                hotCache_.clear();
            }
            catch (...)
            {
                LOG(LogLevel::Error, "Failed to clear cache during fallback invalidation");
            }
        }
    }

private:
    // Configuration
    size_t hotCacheMaxSize_;

    // Core components
    mutable HotKeyCache<Key, ValueType> hotCache_;
    std::unique_ptr<SSTableManager> spSSTable_;

    // Statistics (atomic for lock-free updates)
    mutable std::atomic<uint64_t> cacheHits_;
    mutable std::atomic<uint64_t> cacheMisses_;
    mutable std::atomic<uint64_t> cacheInvalidations_;
};
