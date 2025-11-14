#pragma once
#include "Types.h"
#include "tools/Metrics.h"

// A thread-safe, high-performance LRU cache used for hot key caching
// Example usage:
//    HotKeyCache<std::string, std::string> cache(1024);
//    cache.put("k1", "v1");
//    auto val = cache.get("k1");
template<typename Key, typename Value> class HotKeyCache
{
public:
    using ListType = std::list<std::pair<Key, Value>>;
    using MapType = std::unordered_map<Key, typename ListType::iterator>;

    explicit HotKeyCache(const size_t cap,
                         const bool threadSafe = true,
                         std::function<void(const Key &, const Value &)> onEvict = nullptr) : capacity(cap),
                                                                                              threadSafe(threadSafe),
                                                                                              onEvict(std::move(onEvict))
    {
        map.reserve(std::min<size_t>(1024, capacity * 2));
        LSM_COUNTER_ADD_N(MetricId::HotKeyCacheSizeBytes, MetricsComponentId::HotKeyCache, static_cast<int64_t>(map.size()));
    }

    // Disable copy (LRU cache should not be accidentally copied)
    HotKeyCache(const HotKeyCache &) = delete;

    HotKeyCache &operator=(const HotKeyCache &) = delete;

    // Enable move
    HotKeyCache(HotKeyCache &&) noexcept = default;

    HotKeyCache &operator=(HotKeyCache &&) noexcept = default;

    // Insert or update an entry
    void put(const Key &key, const Value &value)
    {
        std::unique_lock lock(mutex, std::defer_lock);
        if (threadSafe) lock.lock();

        auto it = map.find(key);
        if (it != map.end())
        {
            it->second->second = value; // update
            list.splice(list.begin(), list, it->second);
            return;
        }

        // Insert new
        list.emplace_front(key, value);
        map.emplace(key, list.begin());

        LSM_COUNTER_ADD(MetricId::HotKeyCacheInsert, MetricsComponentId::HotKeyCache);

        // Evict if needed
        if (list.size() > capacity)
        {
            auto itLast = std::prev(list.end());
            if (onEvict) onEvict(itLast->first, itLast->second);
            map.erase(itLast->first);
            list.pop_back();

            // counter
            LSM_COUNTER_ADD(MetricId::HotKeyCacheEvict, MetricsComponentId::HotKeyCache);
        }
    }

    // Get value if present, otherwise std::nullopt
    [[nodiscard]] std::optional<Value> get(const Key &key)
    {
        std::unique_lock lock(mutex, std::defer_lock);
        if (threadSafe) lock.lock();

        auto it = map.find(key);
        if (it == map.end())
        {
            // counter
            LSM_COUNTER_ADD(MetricId::HotKeyCacheMiss, MetricsComponentId::HotKeyCache);

            ++missCount;
            return std::nullopt;
        }

        // counter
        LSM_COUNTER_ADD(MetricId::HotKeyCacheHit, MetricsComponentId::HotKeyCache);

        // Move to front for LRU
        list.splice(list.begin(), list, it->second);
        ++hitCount;
        return it->second->second;
    }

    [[nodiscard]] bool contains(const Key &key) const
    {
        std::shared_lock lock(mutex, std::defer_lock);
        if (threadSafe) lock.lock();
        return map.contains(key);
    }

    void remove(const Key& key)
    {
        std::shared_lock lock(mutex, std::defer_lock);
        if (threadSafe) lock.lock();
        map.erase(key);
    }

    void clear()
    {
        std::unique_lock lock(mutex, std::defer_lock);
        if (threadSafe) lock.lock();
        list.clear();
        map.clear();
    }

    [[nodiscard]] size_t size() const
    {
        std::shared_lock lock(mutex, std::defer_lock);
        if (threadSafe) lock.lock();
        return map.size();
    }

    [[nodiscard]] size_t getCapacity() const noexcept { return capacity; }

    // Basic metrics
    [[nodiscard]] uint64_t hits() const noexcept { return hitCount.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t misses() const noexcept { return missCount.load(std::memory_order_relaxed); }

    [[nodiscard]] double hitRatio() const noexcept
    {
        const uint64_t total = hitCount.load(std::memory_order_relaxed) + missCount.load(std::memory_order_relaxed);
        return total == 0 ? 0.0 : static_cast<double>(hitCount.load(std::memory_order_relaxed)) / total;
    }

private:
    size_t capacity;
    bool threadSafe;
    ListType list;
    MapType map;
    std::function<void(const Key &, const Value &)> onEvict;

    // Optional concurrency
    mutable std::shared_mutex mutex;

    // Performance counters
    std::atomic<uint64_t> hitCount{0};
    std::atomic<uint64_t> missCount{0};
};
