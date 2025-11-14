#pragma once

namespace ConfigNames
{
    // Top-level paths (match keys in config/default.json)
    static constexpr auto DATA_DIR = "dataDir";
    static constexpr auto MEMTABLE_SIZE_LIMIT = "memTableSizeLimit";
    static constexpr auto MAX_LEVELS = "maxLevels";
    static constexpr auto MAX_RUNS_PER_LEVEL = "maxRunsPerLevel";

    // Nested: wal.*
    static constexpr auto WAL_FILE_BUFFER_SIZE_BYTES = "wal.fileBufferSizeBytes";
    static constexpr auto WAL_SEGMENT_SIZE_BYTES = "wal.segmentSizeBytes";
    static constexpr auto WAL_SHARD_COUNT = "wal.shardCount";
    static constexpr auto WAL_MAX_SEGMENTS_PER_SHARD = "wal.maxSegmentsPerShard";
    static constexpr auto WAL_COMPRESSION_ENABLED = "wal.compression.enabled";
    static constexpr auto WAL_COMPRESSION_DICT = "wal.compression.dict";
    static constexpr auto WAL_BATCH_SIZE = "wal.batchsize";
    static constexpr auto WAL_FLUSH_INTERVAL_MS = "wal.flushintervalms";

    // Nested: features.*
    static constexpr auto FEATURE_ENABLE_BINARY_SSTABLE_FORMAT = "features.enableBinarySSTableFormat";
    static constexpr auto FEATURE_ENABLE_WAL_SHARDING = "features.enableWalSharding";
    static constexpr auto FEATURE_ENABLE_WRITE_ASYNC = "features.enableWriteAsync";
    static constexpr auto FEATURE_ENABLE_WAL_ASYNC = "features.enableWalAsync";
    static constexpr auto FEATURE_ENABLE_SHARED_BLOCK_CACHE = "features.enableSharedBlockCache";

    // Nested: blockCache.*
    static constexpr auto BLOCK_CACHE_CAPACITY_BYTES = "blockCache.capacityBytes";

    // Nested: bloom.*
    static constexpr auto BLOOM_ITEM_COUNT = "bloom.itemCount";
    static constexpr auto BLOOM_FALSE_POSITIVE_RATE = "bloom.falsePositiveRate";
    static constexpr auto BLOOM_MAX_MEMORY_BYTES = "bloom.maxMemoryBytes";

    // Nested: compaction.*
    static constexpr auto COMPACTION_LEVEL0_FILE_NUM_COMPACTION_TRIGGER = "compaction.level0FileNumCompactionTrigger";
    static constexpr auto COMPACTION_MAX_BYTES_FOR_LEVEL_BASE = "compaction.maxBytesForLevelBase";
    static constexpr auto COMPACTION_MAX_BYTES_FOR_LEVEL_MULTIPLIER = "compaction.maxBytesForLevelMultiplier";

    // Top-level paths (match keys in config/default.json)
    static constexpr auto BUFFERED_LOG_BATCH_SIZE = "log.batchsize";
    static constexpr auto BUFFERED_LOG_FLUSH_INTERVAL_MS = "log.flushinterval";
}
