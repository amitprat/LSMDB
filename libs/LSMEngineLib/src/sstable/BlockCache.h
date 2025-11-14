#pragma once
#include <Header.h>
#include "config/ConfigManager.h"

// Thread-safe LRU cache for block content with proper memory management.
// Keys are strings (e.g. "file:offset:size"), values are shared_ptr<V>.
// Supports both count-based and memory-based capacity limits.
template<typename V> class BlockCache
{
public:
    explicit BlockCache()
    {
        capacityBytes_ = getConfig<uint64_t>(ConfigNames::BLOCK_CACHE_CAPACITY_BYTES, BLOCK_CACHE_CAPACITY);
        maxEntries_ = getConfig<uint64_t>("blockCacheMaxEntries", 10000); // Fallback count limit

        // Pre-allocate a hash map to reduce rehashing
        blockMap_.reserve(std::min(maxEntries_, static_cast<size_t>(1024)));

        currentBytes_.store(0, std::memory_order_relaxed);

        LSM_COUNTER_ADD_N(MetricId::BlockCacheCapacityBytes, MetricsComponentId::BlockCache, static_cast<int64_t>(capacityBytes_));

        LOG(LogLevel::Info, "BlockCache initialized: capacityBytes={}, maxEntries={}", capacityBytes_, maxEntries_);
    }

    ~BlockCache()
    {
        logStatistics();
    }

    // Lock-free check if the key exists (returns false negatives if being modified)
    [[nodiscard]] bool contains(const std::string &key) const
    {
        ReadLock readLock(mutex_);
        return blockMap_.contains(key);
    }

    // Returns nullptr if not found
    [[nodiscard]] std::shared_ptr<V> get(const std::string &key)
    {
        if (key.empty())
        {
            LOG(LogLevel::Warn, "BlockCache::get called with empty key");
            return nullptr;
        }

        // First try read-only lookup
        {
            ReadLock readLock(mutex_);
            auto it = blockMap_.find(key);
            if (it == blockMap_.end())
            {
                hits_.fetch_add(0, std::memory_order_relaxed); // Just for consistency
                misses_.fetch_add(1, std::memory_order_relaxed);
                LSM_COUNTER_ADD(MetricId::BlockCacheMiss, MetricsComponentId::BlockCache);
                return nullptr;
            }

            // Found - need to update LRU, so must upgrade to write lock
        }

        // Upgrade to write lock for LRU update
        WriteLock writeLock(mutex_);

        // Re-check after acquiring write lock (might have been evicted)
        auto it = blockMap_.find(key);
        if (it == blockMap_.end())
        {
            misses_.fetch_add(1, std::memory_order_relaxed);
            LSM_COUNTER_ADD(MetricId::BlockCacheMiss, MetricsComponentId::BlockCache);
            return nullptr;
        }

        hits_.fetch_add(1, std::memory_order_relaxed);
        LSM_COUNTER_ADD(MetricId::BlockCacheHit, MetricsComponentId::BlockCache);

        // Move to the front of LRU (most recently used)
        lruList_.splice(lruList_.begin(), lruList_, it->second.lruIterator);
        ++it->second.accessCount;

        return it->second.value;
    }

    void put(const std::string &key, const std::shared_ptr<V> &value)
    {
        if (key.empty())
        {
            LOG(LogLevel::Warn, "BlockCache::put called with empty key");
            return;
        }

        if (!value)
        {
            LOG(LogLevel::Warn, "BlockCache::put called with null value for key={}", key);
            return;
        }

        WriteLock writeLock(mutex_);

        // Estimate memory size of this entry
        size_t entrySize = estimateEntrySize(key, value);

        // If already exists, update and move to the front
        auto it = blockMap_.find(key);
        if (it != blockMap_.end())
        {
            // Update memory accounting
            size_t oldSize = it->second.estimatedSize;
            currentBytes_.fetch_add(static_cast<int64_t>(entrySize) - static_cast<int64_t>(oldSize),
                                    std::memory_order_relaxed);

            it->second.value = value;
            it->second.estimatedSize = entrySize;
            ++it->second.accessCount;

            // Move to the front
            lruList_.splice(lruList_.begin(), lruList_, it->second.lruIterator);

            LSM_COUNTER_ADD(MetricId::BlockCacheUpdate, MetricsComponentId::BlockCache);
            return;
        }

        // New entry - check if we need to evict
        while (shouldEvict(entrySize))
        {
            if (!evictOne())
            {
                LOG(LogLevel::Warn, "Cache full but cannot evict - skipping insert for key={}", key);
                return;
            }
        }

        // Insert a new entry
        lruList_.push_front(key);
        auto lruIt = lruList_.begin();

        Entry entry
        {
            .value = value,
            .lruIterator = lruIt,
            .estimatedSize = entrySize,
            .accessCount = 1
        };

        blockMap_.emplace(key, std::move(entry));
        currentBytes_.fetch_add(entrySize, std::memory_order_relaxed);
        inserts_.fetch_add(1, std::memory_order_relaxed);

        LSM_COUNTER_ADD(MetricId::BlockCacheInsert, MetricsComponentId::BlockCache);
        LSM_COUNTER_ADD_N(MetricId::BlockCacheCurrentBytes, MetricsComponentId::BlockCache,
                          currentBytes_.load(std::memory_order_relaxed));
    }

    // Batch insert (more efficient than multiple puts)
    void putBatch(const std::vector<std::pair<std::string, std::shared_ptr<V>>> &entries)
    {
        if (entries.empty()) return;

        WriteLock writeLock(mutex_);

        for (const auto &[key, value]: entries)
        {
            if (key.empty() || !value) continue;

            size_t entrySize = estimateEntrySize(key, value);

            // Check if exists
            auto it = blockMap_.find(key);
            if (it != blockMap_.end())
            {
                size_t oldSize = it->second.estimatedSize;
                currentBytes_.fetch_add(static_cast<int64_t>(entrySize) - static_cast<int64_t>(oldSize),
                                        std::memory_order_relaxed);
                it->second.value = value;
                it->second.estimatedSize = entrySize;
                lruList_.splice(lruList_.begin(), lruList_, it->second.lruIterator);
                continue;
            }

            // Evict if needed
            while (shouldEvict(entrySize))
            {
                if (!evictOne()) break;
            }

            // Insert
            lruList_.push_front(key);
            Entry entry
            {
                .value = value,
                .lruIterator = lruList_.begin(),
                .estimatedSize = entrySize,
                .accessCount = 1
            };
            blockMap_.emplace(key, std::move(entry));
            currentBytes_.fetch_add(entrySize, std::memory_order_relaxed);
            inserts_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void erase(const std::string &key)
    {
        if (key.empty()) return;

        WriteLock writeLock(mutex_);

        auto it = blockMap_.find(key);
        if (it != blockMap_.end())
        {
            currentBytes_.fetch_sub(it->second.estimatedSize, std::memory_order_relaxed);
            lruList_.erase(it->second.lruIterator);
            blockMap_.erase(it);

            LSM_COUNTER_ADD(MetricId::BlockCacheErase, MetricsComponentId::BlockCache);
        }
    }

    // Batch erase (more efficient than multiple erasing)
    void eraseBatch(const std::vector<std::string> &keys)
    {
        if (keys.empty()) return;

        WriteLock writeLock(mutex_);

        for (const auto &key: keys)
        {
            if (key.empty()) continue;

            auto it = blockMap_.find(key);
            if (it != blockMap_.end())
            {
                currentBytes_.fetch_sub(it->second.estimatedSize, std::memory_order_relaxed);
                lruList_.erase(it->second.lruIterator);
                blockMap_.erase(it);
            }
        }
    }

    void clear()
    {
        WriteLock writeLock(mutex_);

        blockMap_.clear();
        lruList_.clear();
        currentBytes_.store(0, std::memory_order_relaxed);

        LOG(LogLevel::Info, "BlockCache cleared");
    }

    [[nodiscard]]
    size_t size() const
    {
        ReadLock readLock(mutex_);
        return blockMap_.size();
    }

    [[nodiscard]]
    size_t capacity() const
    {
        return maxEntries_;
    }

    [[nodiscard]]
    size_t capacityBytes() const
    {
        return capacityBytes_;
    }

    [[nodiscard]]
    size_t currentBytes() const
    {
        return currentBytes_.load(std::memory_order_relaxed);
    }

    [[nodiscard]]
    double hitRate() const
    {
        uint64_t h = hits_.load(std::memory_order_relaxed);
        uint64_t m = misses_.load(std::memory_order_relaxed);
        uint64_t total = h + m;

        if (total == 0) return 0.0;
        return static_cast<double>(h) / static_cast<double>(total);
    }

    void logStatistics() const
    {
        uint64_t h = hits_.load(std::memory_order_relaxed);
        uint64_t m = misses_.load(std::memory_order_relaxed);
        uint64_t ins = inserts_.load(std::memory_order_relaxed);
        uint64_t ev = evictions_.load(std::memory_order_relaxed);
        size_t curr = currentBytes();
        double hr = hitRate();

        LOG(LogLevel::Info,
            "BlockCache Stats: size={}/{}, bytes={}/{} ({:.1f}%), "
            "hits={}, misses={}, hit_rate={:.2f}%, inserts={}, evictions={}",
            size(), maxEntries_, curr, capacityBytes_,
            (static_cast<double>(curr) / capacityBytes_) * 100.0,
            h, m, hr * 100.0, ins, ev);
    }

    // Prewarm cache with commonly accessed blocks
    void prewarm(const std::vector<std::pair<std::string, std::shared_ptr<V>>> &entries)
    {
        LOG(LogLevel::Info, "Prewarming cache with {} entries", entries.size());
        putBatch(entries);
    }

private:
    bool shouldEvict(size_t newEntrySize) const
    {
        // Evict if over memory capacity
        size_t currentMem = currentBytes_.load(std::memory_order_relaxed);
        if (currentMem + newEntrySize > capacityBytes_)
        {
            return true;
        }

        // Also evict if over the entry count limit
        if (blockMap_.size() >= maxEntries_)
        {
            return true;
        }

        return false;
    }

    bool evictOne()
    {
        if (lruList_.empty() || blockMap_.empty())
        {
            LOG(LogLevel::Error, "Cannot evict - cache is empty");
            return false;
        }

        // Evict least recently used (back of the list)
        const std::string &key = lruList_.back();
        auto it = blockMap_.find(key);

        if (it == blockMap_.end())
        {
            LOG(LogLevel::Error, "LRU inconsistency detected - key in list but not in map");
            lruList_.pop_back();
            return false;
        }

        size_t evictedSize = it->second.estimatedSize;
        currentBytes_.fetch_sub(evictedSize, std::memory_order_relaxed);

        blockMap_.erase(it);
        lruList_.pop_back();

        evictions_.fetch_add(1, std::memory_order_relaxed);
        LSM_COUNTER_ADD(MetricId::BlockCacheEvict, MetricsComponentId::BlockCache);

        return true;
    }

    static size_t estimateEntrySize(const std::string &key, const std::shared_ptr<V> &value)
    {
        // Estimate: key size + value overhead + entry overhead
        size_t size = key.size() + sizeof(Entry);

        // If V has a size() method, use it (for types like DataBlock with std::vector)
        if constexpr (requires { value->entries.size(); })
        {
            // Estimate based on number of entries (rough heuristic)
            size += value->entries.size() * 128; // Average entry size estimate
        }
        else
        {
            // Generic fallback - use sizeof
            size += sizeof(V);
        }

        return size;
    }

private:
    struct Entry
    {
        std::shared_ptr<V> value;
        std::list<std::string>::iterator lruIterator;
        size_t estimatedSize{};
        uint64_t accessCount{}; // For future adaptive eviction strategies
    };

    // Configuration
    size_t capacityBytes_;
    size_t maxEntries_;

    // Data structures
    mutable std::shared_mutex mutex_;
    std::list<std::string> lruList_;
    std::unordered_map<std::string, Entry> blockMap_;

    // Statistics (atomic for lock-free reads)
    std::atomic<size_t> currentBytes_;
    mutable std::atomic<uint64_t> hits_{0};
    mutable std::atomic<uint64_t> misses_{0};
    mutable std::atomic<uint64_t> inserts_{0};
    mutable std::atomic<uint64_t> evictions_{0};
};
