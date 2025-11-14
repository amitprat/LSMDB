#include "tools/Metrics.h"
#include "Types.h"
#include "config/ConfigManager.h"
#include "config/ConfigurationConstants.h"

namespace lsm::metrics
{
    MetricsRegistry &MetricsRegistry::instance()
    {
        static MetricsRegistry inst;
        const std::string dataDir = getConfig<std::string>(ConfigNames::DATA_DIR, std::string{DEFAULT_DATA_DIR});
        inst.setLogPath(makePath(dataDir, COUNTERS_FILE_NAME));
        inst.startBackgroundFlush();
        return inst;
    }

    Counter *MetricsRegistry::counter(const MetricId id, const MetricTags &tags)
    {
        if (!enabled_.load(std::memory_order_relaxed)) return nullptr;
        auto *entry = getOrCreate(id, tags);
        return &entry->counter;
    }

    Gauge *MetricsRegistry::gauge(const MetricId id, const MetricTags &tags)
    {
        if (!enabled_.load(std::memory_order_relaxed)) return nullptr;
        auto *entry = getOrCreate(id, tags);
        return &entry->gauge;
    }

    Timer *MetricsRegistry::timer(const MetricId id, const MetricTags &tags)
    {
        if (!enabled_.load(std::memory_order_relaxed)) return nullptr;
        auto *entry = getOrCreate(id, tags);
        return &entry->timer;
    }

    uint16_t MetricsRegistry::registerDb(const std::string_view name)
    {
        std::lock_guard lk(nameMtx_);
        if (const auto it = dbNameToId_.find(std::string(name)); it != dbNameToId_.end()) return it->second;
        uint16_t id = nextDbId_++;
        dbNameToId_.emplace(std::string(name), id);
        return id;
    }

    uint16_t MetricsRegistry::registerTable(const std::string_view name)
    {
        std::lock_guard lk(nameMtx_);
        if (const auto it = tableNameToId_.find(std::string(name)); it != tableNameToId_.end()) return it->second;
        uint16_t id = nextTableId_++;
        tableNameToId_.emplace(std::string(name), id);
        return id;
    }

    void MetricsRegistry::setEnabled(const bool enabled)
    {
        enabled_.store(enabled, std::memory_order_relaxed);
    }

    void MetricsRegistry::setFlushIntervalMs(const uint32_t intervalMs)
    {
        flushIntervalMs_.store(intervalMs, std::memory_order_relaxed);
    }

    void MetricsRegistry::setLogPath(const std::string &path)
    {
        std::lock_guard lk(mtx_);
        logPath_ = path;
    }

    void MetricsRegistry::startBackgroundFlush()
    {
        if (!enabled_.load(std::memory_order_relaxed)) return;

        // Check if the thread is already running
        if (flushThread_.joinable()) return;

        stop_.store(false, std::memory_order_relaxed);
        flushThread_ = std::thread([this] { flushLoop(); });
    }

    void MetricsRegistry::shutdown()
    {
        stop_.store(true, std::memory_order_relaxed);
        if (flushThread_.joinable()) flushThread_.join();
        // Final best-effort flush
        if (!logPath_.empty()) flushOnce();
    }

    MetricsRegistry::MetricsRegistry() = default;

    MetricsRegistry::~MetricsRegistry()
    {
        shutdown();
    }

    MetricEntry *MetricsRegistry::getOrCreate(MetricId id, const MetricTags &tags)
    {
        std::lock_guard lk(mtx_);
        auto key = std::make_pair(id, tags);
        if (const auto it = metrics_.find(key); it != metrics_.end()) return it->second.get();

        auto entry = std::make_unique<MetricEntry>();
        entry->key = MetricKey{.id = id, .kind = MetricKind::Counter}; // kind is mostly informational for now
        entry->tags = tags;

        auto *ptr = entry.get();
        metrics_.emplace(std::move(key), std::move(entry));

        return ptr;
    }

    void MetricsRegistry::flushLoop()
    {
        while (!stop_.load(std::memory_order_relaxed))
        {
            const auto interval = flushIntervalMs_.load(std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(interval));
            if (stop_.load(std::memory_order_relaxed)) break;
            flushOnce();
        }
    }

    static const char *metricIdToName(const MetricId id)
    {
        switch (id)
        {
            case MetricId::LsmReadGetCount: return "lsm.read.get.count";
            case MetricId::LsmReadGetLatency: return "lsm.read.get.latency";
            case MetricId::LsmReadRangeCount: return "lsm.read.range.count";
            case MetricId::LsmReadRangeLatency: return "lsm.read.range.latency";
            case MetricId::LsmReadScanCount: return "lsm.read.scan.count";
            case MetricId::LsmReadScanLatency: return "lsm.read.scan.latency";
            case MetricId::LsmWritePutCount: return "lsm.write.put.count";
            case MetricId::LsmWritePutLatency: return "lsm.write.put.latency";
            case MetricId::LsmWriteDelCount: return "lsm.write.del.count";
            case MetricId::LsmWriteDelLatency: return "lsm.write.del.latency";
            case MetricId::LsmFlushCount: return "lsm.flush.count";
            case MetricId::LsmFlushLatency: return "lsm.flush.latency";
            case MetricId::LsmFlushBytes: return "lsm.flush.bytes";
            case MetricId::LsmRecoveryCount: return "lsm.recovery.count";
            case MetricId::LsmRecoveryLatency: return "lsm.recovery.latency";
            case MetricId::LsmTruncateCount: return "lsm.truncate.count";
            case MetricId::LsmTruncateLatency: return "lsm.truncate.latency";
            case MetricId::LsmCompactCount: return "lsm.compact.count";
            case MetricId::LsmCompactLatency: return "lsm.compact.latency";

            case MetricId::HotKeyCacheHit: return "cache.hot.key.hit";
            case MetricId::HotKeyCacheMiss: return "cache.hot.key.miss";
            case MetricId::HotKeyCacheInsert: return "cache.hot.key.insert";
            case MetricId::HotKeyCacheEvict: return "cache.hot.key.evict";
            case MetricId::HotKeyCacheSizeBytes: return "cache.hot.key.size.bytes";

            case MetricId::BlockCacheHit: return "cache.block.hit";
            case MetricId::BlockCacheMiss: return "cache.block.miss";
            case MetricId::BlockCacheInsert: return "cache.block.insert";
            case MetricId::BlockCacheEvict: return "cache.block.evict";
            case MetricId::BlockCacheBytesFromCache: return "cache.block.bytes.from_cache";
            case MetricId::BlockCacheBytesFromDisk: return "cache.block.bytes.from_disk";
            case MetricId::BlockCacheSizeBytes: return "cache.block.size.bytes";
            case MetricId::BlockCacheCapacityBytes: return "cache.block.capacity.bytes";
            case MetricId::BlockCacheUpdate: return "cache.block.upsert";
            case MetricId::BlockCacheCurrentBytes: return "cache.block.current.bytes";
            case MetricId::BlockCacheErase: return "cache.block.erase";

            case MetricId::BloomProbeCount: return "bloom.probe.count";
            case MetricId::BloomProbePositive: return "bloom.probe.positive";
            case MetricId::BloomProbeNegative: return "bloom.probe.negative";
            case MetricId::BloomProbeRangeCount: return "bloom.probe.range.count";
            case MetricId::BloomInsertCount: return "bloom.insert.count";
            case MetricId::BloomFalsePositiveObserved: return "bloom.false_positive.observed";
            case MetricId::BloomMemoryBytes: return "bloom.memory.bytes";
            case MetricId::BloomMergeCount: return "bloom.merge.count";

            case MetricId::CompactionRunCount: return "compaction.run.count";
            case MetricId::CompactionRunDuration: return "compaction.run.duration";
            case MetricId::CompactionBytesIn: return "compaction.bytes.in";
            case MetricId::CompactionBytesOut: return "compaction.bytes.out";

            case MetricId::WalAppendPutCount: return "wal.append.put.count";
            case MetricId::WalAppendDelCount: return "wal.append.del.count";
            case MetricId::WalAppendBytes: return "wal.append.bytes";
            case MetricId::WalAppendLatency: return "wal.append.latency";
            case MetricId::WalFsyncDuration: return "wal.fsync.duration";
            case MetricId::WalRecoveryCount: return "wal.recovery.count";
            case MetricId::WalRecoveryLatency: return "wal.recovery.latency";
            case MetricId::WalTruncateCount: return "wal.truncate.count";
            case MetricId::WalTruncateLatency: return "wal.truncate.latency";
            case MetricId::WalLoadCount: return "wal.load.count";
            case MetricId::WalLoadLatency: return "wal.load.latency";
            case MetricId::WalFlushCount: return "wal.flush.count";
            case MetricId::WalFlushLatency: return "wal.flush.latency";

            case MetricId::FsReadCount: return "fs.read.count";
            case MetricId::FsReadBytes: return "fs.read.bytes";
            case MetricId::FsWriteCount: return "fs.write.count";
            case MetricId::FsWriteBytes: return "fs.write.bytes";
            case MetricId::FsFlushCount: return "fs.flush.count";
            case MetricId::FsFlushDuration: return "fs.flush.duration";
            case MetricId::FsErrorCount: return "fs.error.count";

            case MetricId::MemTableFlushTriggerCount: return "memtable.flush.trigger.count";
            case MetricId::MemTableFlushDuration: return "memtable.flush.duration";
            case MetricId::MemTableActiveApproxBytes: return "memtable.active.approx_bytes";
            case MetricId::MemTableImmutableApproxBytes: return "memtable.immutable.approx_bytes";

            case MetricId::SortedRunWriteCount: return "sortedrun.write.count";
            case MetricId::SortedRunWriteLatency: return "sortedrun.write.duration";
            case MetricId::SortedRunLoadSegmentCount: return "sortedrun.loadsegment.count";
            case MetricId::SortedRunLoadSegmentLatency: return "sortedrun.loadsegment.duration";
            case MetricId::SortedRunGetCount: return "sortedrun.get.count";
            case MetricId::SortedRunGetLatency: return "sortedrun.get.duration";
            case MetricId::SortedRunRangeScanCount: return "sortedrun.rangescan.count";
            case MetricId::SortedRunRangeScanLatency: return "sortedrun.rangescan.duration";
            case MetricId::SortedRunScanCount: return "sortedrun.scan.count";
            case MetricId::SortedRunScanLatency: return "sortedrun.scan.duration";

            case MetricId::SSTableAccessMgrGetCount: return "sstableaccessmgr.get.count";
            case MetricId::SSTableAccessMgrGetLatency: return "sstableaccessmgr.get.duration";
            case MetricId::SSTableAccessMgrHotCacheHitCount: return "sstableaccessmgr.hotcache.hit.count";
            case MetricId::SSTableAccessMgrHotCacheMissCount: return "sstableaccessmgr.hotcache.miss.count";

            case MetricId::SSTableInitCount: return "sstable.init.count";
            case MetricId::SSTableInitLatency: return "sstable.init.duration";
            case MetricId::SSTableAddSortedRunCount: return "sstable.addsortedrun.count";
            case MetricId::SSTableAddSortedRunLatency: return "sstable.addsortedrun.duration";
            case MetricId::SSTableGetCount: return "sstable.get.count";
            case MetricId::SSTableGetLatency: return "sstable.get.duration";
            case MetricId::SSTableRangeScanCount: return "sstable.rangescan.count";
            case MetricId::SSTableRangeScanLatency: return "sstable.rangescan.duration";
            case MetricId::SSTableScanCount: return "sstable.scan.count";
            case MetricId::SSTableScanLatency: return "sstable.scan.duration";
            case MetricId::SSTableCompactCount: return "sstable.compact.count";
            case MetricId::SSTableCompactLatency: return "sstable.compact.duration";
        }
        return "unknown";
    }

    void MetricsRegistry::flushOnce()
    {
        std::lock_guard lk(mtx_);
        if (logPath_.empty()) return;

        std::ofstream out(logPath_, std::ios::app);
        if (!out.is_open()) return;

        const auto ts = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();

        for (const auto &val: metrics_ | views::values)
        {
            const MetricEntry &m = *val;
            const char *name = metricIdToName(m.key.id);
            out << "ts=" << ts;
            out << " metric=" << name;
            out << " uuid=" << m.tags.uuid;
            out << " dbId=" << m.tags.dbId;
            out << " tableId=" << m.tags.tableId;
            out << " level=" << static_cast<int>(m.tags.level);
            out << " shard=" << static_cast<int>(m.tags.shard);
            out << " component=" << static_cast<int>(m.tags.component);
            out << " counter=" << m.counter.load();
            out << " gauge=" << m.gauge.load();
            out << " timer.count=" << m.timer.count.load();
            out << " timer.totalNs=" << m.timer.totalNs.load();
            out << '\n';
        }
    }
} // namespace lsm::metrics
