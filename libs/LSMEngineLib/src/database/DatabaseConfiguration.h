#pragma once
#include "Constants.h"

// Storage format for SSTables
enum class SSTableFormat
{
    JSON = 0,
    BINARY = 1
};

struct DatabaseConfiguration
{
    std::string_view dataDir = DEFAULT_DATA_DIR;

    // LSM layout
    size_t maxLevels = MAX_LEVELS;
    size_t maxRunsPerLevel = MAX_RUNS_PER_LEVEL;

    // SSTable/options
    uint64_t blockSize = SORTED_RUN_BLOCK_SIZE; // logical block size in bytes
    SSTableFormat sstableFormat = SSTableFormat::BINARY; // default to faster binary format

    // MemTable sizing (bytes)
    uint64_t memTableSizeLimit = MEMTABLE_SIZE_LIMIT;

    // Bloom filter configuration
    uint64_t bloomFilterItemCount = BLOOM_FILTER_ITEM_COUNT;
    double bloomFilterFalsPositiveRate = BLOOM_FILTER_FALSE_POSITIVE_RATE;
    size_t bloomFilterMaxMemory = BLOOM_FILTER_MAX_MEMORY;

    // Cache sizes
    uint64_t hotCacheSize = HOT_CACHE_NUMS_LIMIT;
};
