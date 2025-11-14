#pragma once
#include <Header.h>
#include "Guid.h"

namespace lsm::metrics
{
    // Component identifiers for metrics attribution. These are lightweight and only
    // affect tagging in the log output; they are not part of the public DB API.
    enum class MetricsComponentId : uint8_t
    {
        Default = 0,
        // Bloom filters
        BloomGlobal = 1,
        BloomLevel = 2,
        BloomRun = 3,
        // Caches
        HotKeyCache = 10,
        BlockCache = 11,
        // Storage / IO
        FileManager = 20,
        FileSystemSerializer = 21,
        // WAL implementations
        WalCore = 30,
        WalSegmented = 31,
        WalSharded = 32,
        // Front-door LSM API (user-facing puts/gets)
        LsmFrontDoor = 40,

        SortedRun = 50,

        SSTableAccessMgr = 60,

        SSTable = 70,
    };

    // Kind of metric stored in an entry (for introspection/logging only for now).
    enum class MetricKind : uint8_t
    {
        Counter,
        Gauge,
        Timer
    };

    // Small tag structure used to avoid passing strings in hot paths.
    // For now, we keep it generic: db/table ids, level, shard, component.
    struct MetricTags
    {
        std::string uuid{};
        uint16_t dbId{0};
        uint16_t tableId{0};
        uint8_t level{255}; // 255 == "no level"
        uint8_t shard{255}; // 255 == "no shard"
        uint8_t component{static_cast<uint8_t>(MetricsComponentId::Default)}; // arbitrary component code if needed

        bool operator==(const MetricTags &o) const noexcept
        {
            return dbId == o.dbId && tableId == o.tableId && level == o.level && shard == o.shard && component == o.component;
        }
    };

    struct MetricTagsHash
    {
        std::size_t operator()(const MetricTags &t) const noexcept
        {
            // Pack into a 64-bit key for an inexpensive hash.
            uint64_t v = 0;
            v |= static_cast<uint64_t>(t.dbId);
            v |= static_cast<uint64_t>(t.tableId) << 16;
            v |= static_cast<uint64_t>(t.level) << 32;
            v |= static_cast<uint64_t>(t.shard) << 40;
            v |= static_cast<uint64_t>(t.component) << 48;
            return std::hash<uint64_t>{}(v);
        }
    };

    // Metric identifiers used across the engine. Expand as you wire more subsystems.
    enum class MetricId : uint16_t
    {
        // LSM read / write
        LsmReadGetCount = 1,
        LsmReadGetLatency = 2,
        LsmReadRangeCount = 3,
        LsmReadRangeLatency = 4,
        LsmReadScanCount = 5,
        LsmReadScanLatency = 6,
        LsmWritePutCount = 7,
        LsmWritePutLatency = 8,
        LsmWriteDelCount = 9,
        LsmWriteDelLatency = 10,
        LsmFlushCount = 11,
        LsmFlushLatency = 12,
        LsmFlushBytes = 13,
        LsmRecoveryCount = 14,
        LsmRecoveryLatency = 15,
        LsmTruncateCount = 16,
        LsmTruncateLatency = 17,
        LsmCompactCount = 18,
        LsmCompactLatency = 19,

        // Hot key / row cache
        HotKeyCacheHit = 20,
        HotKeyCacheMiss = 21,
        HotKeyCacheInsert = 22,
        HotKeyCacheEvict = 23,
        HotKeyCacheSizeBytes = 24,

        // Block cache
        BlockCacheHit = 40,
        BlockCacheMiss = 41,
        BlockCacheInsert = 42,
        BlockCacheEvict = 43,
        BlockCacheBytesFromCache = 44,
        BlockCacheBytesFromDisk = 45,
        BlockCacheSizeBytes = 46,
        BlockCacheCapacityBytes = 47,
        BlockCacheUpdate = 48,
        BlockCacheCurrentBytes = 49,
        BlockCacheErase = 50,

        // Bloom filter
        BloomProbeCount = 60,
        BloomProbePositive = 61,
        BloomProbeNegative = 62,
        BloomProbeRangeCount = 63,
        BloomInsertCount = 64,
        BloomFalsePositiveObserved = 65,
        BloomMemoryBytes = 66,
        BloomMergeCount = 67,

        // Compaction
        CompactionRunCount = 80,
        CompactionRunDuration = 81,
        CompactionBytesIn = 82,
        CompactionBytesOut = 83,

        // WAL
        WalAppendPutCount = 100,
        WalAppendDelCount = 101,
        WalAppendBytes = 102,
        WalAppendLatency = 103,
        WalFsyncDuration = 104,
        WalRecoveryCount = 105,
        WalRecoveryLatency = 106,
        WalTruncateCount = 107,
        WalTruncateLatency = 108,
        WalLoadCount = 109,
        WalLoadLatency = 110,
        WalFlushCount = 111,
        WalFlushLatency = 112,

        // Filesystem
        FsReadCount = 120,
        FsReadBytes = 121,
        FsWriteCount = 122,
        FsWriteBytes = 123,
        FsFlushCount = 124,
        FsFlushDuration = 125,
        FsErrorCount = 126,

        // Memtable
        MemTableFlushTriggerCount = 140,
        MemTableFlushDuration = 141,
        MemTableActiveApproxBytes = 142,
        MemTableImmutableApproxBytes = 143,

        // Sorted RUn
        SortedRunWriteCount = 160,
        SortedRunWriteLatency = 161,
        SortedRunLoadSegmentCount = 162,
        SortedRunLoadSegmentLatency = 163,
        SortedRunGetCount = 164,
        SortedRunGetLatency = 165,
        SortedRunRangeScanCount = 166,
        SortedRunRangeScanLatency = 167,
        SortedRunScanCount = 168,
        SortedRunScanLatency = 169,

        // SSTable Access Manager
        SSTableAccessMgrGetCount = 180,
        SSTableAccessMgrGetLatency = 181,
        SSTableAccessMgrHotCacheHitCount = 182,
        SSTableAccessMgrHotCacheMissCount = 183,

        // SSTable
        SSTableInitCount = 200,
        SSTableInitLatency = 201,
        SSTableAddSortedRunCount = 202,
        SSTableAddSortedRunLatency = 203,
        SSTableGetCount = 204,
        SSTableGetLatency = 205,
        SSTableRangeScanCount = 206,
        SSTableRangeScanLatency = 207,
        SSTableScanCount = 208,
        SSTableScanLatency = 209,
        SSTableCompactCount = 210,
        SSTableCompactLatency = 211,
    };

    // Simple lock-free counter/gauge/timer primitives.
    struct Counter
    {
        std::atomic<int64_t> value{0};

        void add(const int64_t v = 1) noexcept { value.fetch_add(v, std::memory_order_relaxed); }
        [[nodiscard]] int64_t load() const noexcept { return value.load(std::memory_order_relaxed); }
    };

    struct Gauge
    {
        std::atomic<int64_t> value{0};

        void set(const int64_t v) noexcept { value.fetch_add(v, std::memory_order_relaxed); }
        [[nodiscard]] int64_t load() const noexcept { return value.load(std::memory_order_relaxed); }
    };

    struct Timer
    {
        std::atomic<int64_t> count{0};
        std::atomic<int64_t> totalNs{0};

        void record(const int64_t ns) noexcept
        {
            count.fetch_add(1, std::memory_order_relaxed);
            totalNs.fetch_add(ns, std::memory_order_relaxed);
        }
    };

    class ScopedTimer
    {
    public:
        explicit ScopedTimer(Timer *timer) noexcept : timer_(timer)
        {
            if (timer_)
            {
                using namespace std::chrono;
                startNs_ = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
            }
        }

        ~ScopedTimer() noexcept
        {
            if (!timer_) return;
            using namespace std::chrono;
            const auto end = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
            timer_->record(end - startNs_);
        }

        ScopedTimer(const ScopedTimer &) = delete;

        ScopedTimer &operator=(const ScopedTimer &) = delete;

    private:
        Timer *timer_;
        int64_t startNs_{0};
    };

    struct MetricKey
    {
        MetricId id;
        MetricKind kind;
    };

    struct MetricEntry
    {
        MetricKey key{};
        MetricTags tags{};
        Counter counter{};
        Gauge gauge{};
        Timer timer{};
    };

    class MetricsRegistry
    {
    public:
        static MetricsRegistry &instance();

        // Fast-path accessors; may return nullptr if metrics are disabled.
        Counter *counter(MetricId id, const MetricTags &tags);

        Gauge *gauge(MetricId id, const MetricTags &tags);

        Timer *timer(MetricId id, const MetricTags &tags);

        // Optional name -> small-id mapping for db/table identifiers.
        uint16_t registerDb(std::string_view name);

        uint16_t registerTable(std::string_view name);

        // Global control (typically called during engine bootstrap from config).
        void setEnabled(bool enabled);

        void setFlushIntervalMs(uint32_t intervalMs);

        void setLogPath(const std::string &path);

        void startBackgroundFlush();

        void shutdown();

    private:
        MetricsRegistry();

        ~MetricsRegistry();

        MetricsRegistry(const MetricsRegistry &) = delete;

        MetricsRegistry &operator=(const MetricsRegistry &) = delete;

        struct KeyHash
        {
            std::size_t operator()(const std::pair<MetricId, MetricTags> &p) const noexcept
            {
                const std::size_t h1 = std::hash<uint16_t>{}(static_cast<uint16_t>(p.first));
                const std::size_t h2 = MetricTagsHash{}(p.second);
                return h1 ^ (h2 << 1);
            }
        };

        MetricEntry *getOrCreate(MetricId id, const MetricTags &tags);

        // Metric storage
        std::mutex mtx_;
        std::unordered_map<std::pair<MetricId, MetricTags>, std::unique_ptr<MetricEntry>, KeyHash> metrics_;

        // Name -> id mapping
        std::mutex nameMtx_;
        std::unordered_map<std::string, uint16_t> dbNameToId_;
        std::unordered_map<std::string, uint16_t> tableNameToId_;
        uint16_t nextDbId_{1};
        uint16_t nextTableId_{1};

        // Global settings
        std::atomic<bool> enabled_{true};
        std::atomic<uint32_t> flushIntervalMs_{5000};
        std::string logPath_;

        // Background flusher
        std::atomic<bool> stop_{false};
        std::thread flushThread_;

        void flushLoop();

        void flushOnce();
    };
} // namespace lsm::metrics
