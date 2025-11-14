#pragma once
#include <string>
#include <string_view>

inline constexpr std::string_view DEFAULT_DATA_DIR = "./data";
inline constexpr std::string_view DEFAULT_CONFIG_PATH = "./config/settings.config";

// Cache Size (Number of items to cache in memory)
inline constexpr std::size_t HOT_CACHE_NUMS_LIMIT = 4096; // Higher default for prod hot cache

// WAL segmentation defaults (can be overridden via config)
inline constexpr bool WAL_SEGMENT_COMPRESSION = true;
inline constexpr bool WAL_ENABLE_SHARDING = true;
inline constexpr std::uint64_t WAL_SHARD_COUNT = 1;
inline constexpr std::uint64_t WAL_SEGMENT_COMPRESSION_LEVEL = 1;
inline constexpr bool WAL_ASYNC_FLUSH = true;
inline constexpr std::uint64_t WAL_SEGMENT_SIZE_BYTES = 64ull * 1024ull * 1024ull; // 64MB
inline constexpr std::uint64_t WAL_MAX_SEGMENTS_PER_SHARD = 128ull;
inline constexpr std::string WAL_ZSTD_DICTIONARY{};
inline constexpr std::uint64_t WAL_BATCH_SIZE = 128;
inline constexpr std::uint64_t WAL_ASYNC_FLUSH_INTERVAL_IN_MS = 100;

// Sorted Runs (defaults; may be overridden by config)
inline constexpr std::size_t MAX_LEVELS = 7;
inline constexpr std::size_t MAX_RUNS_PER_LEVEL = 8;

// Sorted Run block size in bytes
inline constexpr std::size_t SORTED_RUN_BLOCK_SIZE = 4096;

// Bloom Filter defaults (for a prod-scale; config can tune further)
inline constexpr std::uint64_t BLOOM_FILTER_MAX_MEMORY = 64ull * 1024ull * 1024ull; // 64MB
inline constexpr std::uint64_t BLOOM_FILTER_ITEM_COUNT = 1'000'000ull; // 1M keys per filter
inline constexpr double BLOOM_FILTER_FALSE_POSITIVE_RATE = 0.01; // 1% FPR

// MemTable size in bytes (prod default; config overrides for tests)
inline constexpr std::size_t MEMTABLE_SIZE_LIMIT = 64ull * 1024ull * 1024ull; // 64MB

// SSTable Min/Max Key
inline const std::string MIN_KEY{};
inline const std::string MAX_KEY(1, '~');

// Database Catalog File Names
inline constexpr std::string_view DB_CATALOG_FILE_NAME = "db_catalog.json";
inline constexpr std::string_view TABLE_CATALOG_FILE_NAME = "table_catalog.json";
inline constexpr std::string_view COUNTERS_FILE_NAME = "counters.log";

inline constexpr std::string_view WAL_FOLDER = "wal";
inline constexpr std::string_view WAL_FILE_NAME = "wal.bin";

inline constexpr std::string_view SSTABLE_FOLDER = "sstable";
inline constexpr std::string_view SSTABLE_GLOBAL_BLOOM = "global_bloom.bin";
inline constexpr std::string_view SSTABLE_MANIFEST_FILE = "sstable_manifest.json";
inline constexpr std::string_view GLOBAL_BLOOM_FILE = "level_bloom";
inline constexpr std::string_view SORTEDRUN_FOLDER = "sortedruns";

// Logger Constants
inline constexpr std::uint64_t BUFFERED_LOG_BATCH_SIZE = 1000; // larger batch for prod
inline constexpr auto BUFFERED_LOG_FLUSH_INTERVAL_IN_MILLISECONDS = 100;
inline constexpr std::size_t BUFFERED_LOG_MAX_FILE_SIZE = 64 * 1024 * 1024; // 64MB log rotation

// FileManager
inline constexpr std::size_t FILE_BUFFER_SIZE = 64 * 1024; // 64K

// Block Cache default capacity (entries) - prod default; actual bytes via config
inline constexpr std::size_t BLOCK_CACHE_CAPACITY = 16 * 1024; // 16K blocks

// Flush interval in seconds
inline constexpr uint8_t FLUSH_INTERVAL_IN_MS = 10 * 1000;
