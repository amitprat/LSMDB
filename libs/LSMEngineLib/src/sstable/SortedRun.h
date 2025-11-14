#pragma once
#include <Header.h>
#include "SSTableIO.h"
#include "Types.h"
#include "sstable/BlockCache.h"

struct BlockDebugInfo
{
    size_t index = 0;
    Key minKey;
    Key maxKey;
    uint64_t offset = 0;
    uint64_t sizeBytes = 0;
};

struct SortedRunDebugInfo
{
    std::string file;
    size_t level = 0;
    Key minKey;
    Key maxKey;
    uint64_t totalBlocks = 0;
    std::vector<BlockDebugInfo> blocks;
};

class ISortedRun
{
public:
    virtual ~ISortedRun() = default;

    virtual void write(const MemTableMap &entries) = 0;

    virtual void loadExistingSegment() = 0;

    [[nodiscard]] virtual ValueType get(const Key &key) const = 0;

    [[nodiscard]] virtual MemTableMap rangeScan(const Key &start, const Key &end) const = 0;

    [[nodiscard]] virtual MemTableMap scan() const = 0;

    [[nodiscard]] virtual const std::vector<BlockMetadata> &blocks() const = 0;

    [[nodiscard]] virtual const std::string &file() const = 0;

    [[nodiscard]] virtual const Key &minKey() const = 0;

    [[nodiscard]] virtual const Key &maxKey() const = 0;

    virtual void reloadIndex() = 0;

    [[nodiscard]] virtual SortedRunDebugInfo debugInfo(bool includeBlocks) const = 0;
};

class SortedRun final : public ISortedRun
{
public:
    struct DataBlock
    {
        std::vector<SSTableEntry> entries;
    };

    struct IndexBlock
    {
        std::vector<std::pair<Key, BlockMetadata>> index;
    };

    struct FilterBlock
    {
        std::vector<BloomFilter<Key>> blockBlooms;

        explicit FilterBlock(const size_t reserveBlocks = 0)
        {
            blockBlooms.reserve(reserveBlocks);
        }
    };

    struct Footer
    {
        std::vector<BlockMetadata> blocks;
    };

public:
    explicit SortedRun(const std::string &dataDir,
                       const size_t level,
                       const size_t blockSize,
                       std::shared_ptr<ISSTableIO> io,
                       std::shared_ptr<BlockCache<DataBlock>> blockCache) : level(level),
                                                                             blockSize(blockSize),
                                                                             ssTableIO_(io ? std::move(io) : std::make_shared<JSONSSTableIO>()), // Initialize to safe defaults
                                                                             blockCache_(blockCache ? std::move(blockCache) : std::make_shared<BlockCache<DataBlock>>()),
                                                                             bloomFilter_(std::make_unique<BloomFilter<Key>>()),
                                                                             minKey_(MIN_KEY),
                                                                             maxKey_(MAX_KEY),
                                                                             isValid_(false)
    {
        fs::create_directories(dataDir);
        segmentName = generateSegmentName(dataDir, level);
    }

    explicit SortedRun(const std::string &dataDir,
                       std::string segmentName,
                       const size_t level,
                       const size_t blockSize,
                       std::shared_ptr<ISSTableIO> io,
                       std::shared_ptr<BlockCache<DataBlock>> blockCache) : level(level),
                                                                             blockSize(blockSize),
                                                                             segmentName(makePath(dataDir, segmentName)),
                                                                             ssTableIO_(io ? std::move(io) : std::make_shared<JSONSSTableIO>()), // Initialize to safe defaults
                                                                             blockCache_(blockCache ? std::move(blockCache) : std::make_shared<BlockCache<DataBlock>>()),
                                                                             bloomFilter_(std::make_unique<BloomFilter<Key>>()),
                                                                             minKey_(MIN_KEY),
                                                                             maxKey_(MAX_KEY),
                                                                             isValid_(false)
    {
    }

    void write(const MemTableMap &entries) override
    {
        LOG(LogLevel::Info, "SortedRun::write entries={} file={}", entries.size(), segmentName);
        LSM_COUNTER_ADD(MetricId::SortedRunWriteCount, MetricsComponentId::SortedRun);
        LSM_SCOPED_TIMER(MetricId::SortedRunWriteLatency, MetricsComponentId::SortedRun);

        if (entries.empty())
        {
            LOG(LogLevel::Warn, "SortedRun::write called with empty entries for file={}", segmentName);
            isValid_ = false;
            return;
        }

        try
        {
            WriteLock writeLock(mutex_);

            // Write SSTable to disk
            metadataBlocks_ = ssTableIO_->writeSSTable(segmentName, entries, blockSize);

            if (metadataBlocks_.empty())
            {
                LOG(LogLevel::Error, "SortedRun::write produced no metadata blocks for file={}", segmentName);
                isValid_ = false;
                throw std::runtime_error("Failed to write SSTable - no metadata blocks produced");
            }

            // Validate metadata consistency
            if (!validateMetadata())
            {
                LOG(LogLevel::Error, "SortedRun::write produced invalid metadata for file={}", segmentName);
                isValid_ = false;
                throw std::runtime_error("Invalid metadata produced during write");
            }

            // Set key range
            minKey_ = metadataBlocks_.front().minKey;
            maxKey_ = metadataBlocks_.back().maxKey;

            // Build run-level bloom from all keys (not just min/max)
            bloomFilter_ = std::make_unique<BloomFilter<Key>>();
            for (const auto &key: entries | views::keys)
            {
                bloomFilter_->insert(key);
            }

            // Persist bloom filter
            if (!saveBloomFilter())
            {
                LOG(LogLevel::Warn, "Failed to persist bloom filter for {}", segmentName);
                // Non-fatal - can rebuild on a load
            }

            // Rebuild index structures
            rebuildIndexAndFilters();

            isValid_ = true;

            LOG(LogLevel::Info, "SortedRun::write completed successfully: {} blocks, range[{}, {}]",
                metadataBlocks_.size(), minKey_, maxKey_);
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "SortedRun::write failed for {}: {}", segmentName, e.what());
            WriteLock writeLock(mutex_);
            isValid_ = false;
            metadataBlocks_.clear();
            indexBlock_.index.clear();
            filterBlock_.reset();
            bloomFilter_.reset();
            throw;
        }
    }

    void loadExistingSegment() override
    {
        LOG(LogLevel::Info, "SortedRun::loadExistingSegment file={}", segmentName);
        LSM_COUNTER_ADD(MetricId::SortedRunLoadSegmentCount, MetricsComponentId::SortedRun);
        LSM_SCOPED_TIMER(MetricId::SortedRunLoadSegmentLatency, MetricsComponentId::SortedRun);

        try
        {
            WriteLock writeLock(mutex_);

            // Check if a segment file exists
            if (!fs::exists(segmentName))
            {
                LOG(LogLevel::Error, "Segment file not found: {}", segmentName);
                isValid_ = false;
                throw std::runtime_error("Segment file does not exist: " + segmentName);
            }

            // Verify the file is readable and non-empty
            std::error_code ec;
            auto fileSize = fs::file_size(segmentName, ec);
            if (ec || fileSize == 0)
            {
                LOG(LogLevel::Error, "Segment file is empty or unreadable: {}", segmentName);
                isValid_ = false;
                throw std::runtime_error("Invalid segment file: " + segmentName);
            }

            // Load metadata from SSTable
            metadataBlocks_ = ssTableIO_->loadMetadata(segmentName);

            if (metadataBlocks_.empty())
            {
                LOG(LogLevel::Error, "No metadata blocks found for segment: {}", segmentName);
                isValid_ = false;
                throw std::runtime_error("Failed to load metadata from: " + segmentName);
            }

            // Validate loaded metadata
            if (!validateMetadata())
            {
                LOG(LogLevel::Error, "Invalid metadata in segment: {}", segmentName);
                isValid_ = false;
                throw std::runtime_error("Corrupted metadata in: " + segmentName);
            }

            // Set key range from metadata
            minKey_ = metadataBlocks_.front().minKey;
            maxKey_ = metadataBlocks_.back().maxKey;

            LOG(LogLevel::Info, "Loaded {} blocks from {}, range[{}, {}]",
                metadataBlocks_.size(), segmentName, minKey_, maxKey_);

            // Rebuild index and filters from metadata
            rebuildIndexAndFilters();

            // Try to load the persisted bloom filter
            if (!loadBloomFilter())
            {
                LOG(LogLevel::Warn, "Could not load bloom filter for {}, will rebuild", segmentName);
                // Fallback: rebuild from data (expensive but necessary)
                if (!rebuildRunLevelBloomFromData())
                {
                    LOG(LogLevel::Error, "Failed to rebuild bloom filter for {}", segmentName);
                    // Still mark as valid - bloom is optimization, not correctness
                }
            }

            isValid_ = true;
            LOG(LogLevel::Info, "Successfully loaded segment: {}", segmentName);
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "loadExistingSegment failed for {}: {}", segmentName, e.what());
            WriteLock writeLock(mutex_);
            isValid_ = false;
            metadataBlocks_.clear();
            indexBlock_.index.clear();
            filterBlock_.reset();
            bloomFilter_.reset();
            minKey_ = MIN_KEY;
            maxKey_ = MAX_KEY;
            throw;
        }
    }

    [[nodiscard]] ValueType get(const Key &key) const override
    {
        LOG(LogLevel::Debug, "SortedRun::get key={} file={}", key, segmentName);
        LSM_COUNTER_ADD(MetricId::SortedRunGetCount, MetricsComponentId::SortedRun);
        LSM_SCOPED_TIMER(MetricId::SortedRunGetLatency, MetricsComponentId::SortedRun);

        ReadLock readLock(mutex_);

        if (!isValid_ || metadataBlocks_.empty())
        {
            LOG(LogLevel::Debug, "SortedRun::get on invalid/empty segment: {}", segmentName);
            throw KeyNotFound(key);
        }

        // Quick range check
        if (key < minKey_ || key > maxKey_)
        {
            throw KeyNotFound(key);
        }

        // Run-level bloom filter check (best-effort optimization)
        if (bloomFilter_ && !bloomFilter_->possiblyContains(key))
        {
            throw KeyNotFound(key);
        }

        // Use index for binary search to narrow down candidate blocks
        size_t startIdx = 0;
        size_t endIdx = metadataBlocks_.size();

        if (!indexBlock_.index.empty())
        {
            auto it = std::upper_bound(
                indexBlock_.index.begin(),
                indexBlock_.index.end(),
                key,
                [](const Key &k, const auto &p) { return k < p.first; }
            );

            if (it != indexBlock_.index.begin())
            {
                --it;
            }

            if (it != indexBlock_.index.end())
            {
                startIdx = static_cast<size_t>(std::distance(indexBlock_.index.begin(), it));

                // Search nearby blocks to handle edge cases
                constexpr size_t scanRadius = 2;
                startIdx = (startIdx > scanRadius) ? (startIdx - scanRadius) : 0;
                endIdx = std::min(metadataBlocks_.size(), startIdx + scanRadius + 3);
            }
        }

        // Search candidate blocks
        for (size_t i = startIdx; i < endIdx; ++i)
        {
            const auto &meta = metadataBlocks_[i];

            // Block range check
            if (key < meta.minKey || key > meta.maxKey)
            {
                continue;
            }

            // Block-level bloom check
            if (filterBlock_ && i < filterBlock_->blockBlooms.size())
            {
                if (!filterBlock_->blockBlooms[i].possiblyContains(key))
                {
                    continue;
                }
            }
            else if (!meta.bloom.possiblyContains(key))
            {
                continue;
            }

            // Try block cache first
            const std::string cacheKey = makeCacheKey(meta.offset, meta.size);

            if (blockCache_)
            {
                if (auto cached = blockCache_->get(cacheKey))
                {
                    // Binary search in cached block
                    auto it = std::lower_bound(
                        cached->entries.begin(),
                        cached->entries.end(),
                        key,
                        [](const SSTableEntry &e, const Key &k) { return e.key < k; }
                    );

                    if (it != cached->entries.end() && it->key == key)
                    {
                        return ValueType{
                            .value = it->value,
                            .tombstone = it->tombstone,
                            .seqNum = it->seqNum
                        };
                    }
                    continue; // Key not in this block
                }
            }

            // Cache miss - read from disk
            try
            {
                auto entries = ssTableIO_->readBlockRangeFromMeta(
                    segmentName, meta, MIN_KEY, MAX_KEY
                );

                // Create and populate DataBlock
                auto dbPtr = std::make_shared<DataBlock>();
                dbPtr->entries.reserve(entries.size());

                for (auto &[k, v]: entries)
                {
                    dbPtr->entries.push_back(SSTableEntry{
                        k,
                        std::move(v.value),
                        v.tombstone,
                        v.seqNum
                    });
                }

                // Cache the block
                if (blockCache_)
                {
                    blockCache_->put(cacheKey, dbPtr);
                }

                // Binary search in a newly loaded block
                auto it = std::lower_bound(
                    dbPtr->entries.begin(),
                    dbPtr->entries.end(),
                    key,
                    [](const SSTableEntry &e, const Key &k) { return e.key < k; }
                );

                if (it != dbPtr->entries.end() && it->key == key)
                {
                    return ValueType{
                        .value = it->value,
                        .tombstone = it->tombstone,
                        .seqNum = it->seqNum
                    };
                }
            }
            catch (const std::exception &e)
            {
                LOG(LogLevel::Warn, "Failed to read block at offset {} in {}: {}",
                    meta.offset, segmentName, e.what());
                continue; // Try the next block
            }
        }

        throw KeyNotFound(key);
    }

    [[nodiscard]] MemTableMap rangeScan(const Key &start, const Key &end) const override
    {
        LOG(LogLevel::Debug, "SortedRun::rangeScan start={} end={} file={}", start, end, segmentName);
        LSM_COUNTER_ADD(MetricId::SortedRunRangeScanCount, MetricsComponentId::SortedRun);
        LSM_SCOPED_TIMER(MetricId::SortedRunRangeScanLatency, MetricsComponentId::SortedRun);

        ReadLock readLock(mutex_);

        if (!isValid_ || metadataBlocks_.empty())
        {
            LOG(LogLevel::Debug, "SortedRun::rangeScan on invalid/empty segment: {}", segmentName);
            return {};
        }

        // Fast disjoint check
        if (maxKey_ < start || minKey_ > end)
        {
            return {};
        }

        MemTableMap result;
        for (const auto &meta: metadataBlocks_)
        {
            // Skip non-overlapping blocks
            if (meta.maxKey < start || meta.minKey > end)
            {
                continue;
            }

            const std::string cacheKey = makeCacheKey(meta.offset, meta.size);

            // Try cache first
            if (blockCache_)
            {
                if (auto cached = blockCache_->get(cacheKey))
                {
                    for (const auto &e: cached->entries)
                    {
                        if (e.key < start) continue;
                        if (e.key > end) break;

                        result.insert_or_assign(e.key, ValueType{
                                                    .value = e.value,
                                                    .tombstone = e.tombstone,
                                                    .seqNum = e.seqNum
                                                });
                    }
                    continue;
                }
            }

            // Cache miss - read from disk with range filtering
            try
            {
                auto sub = ssTableIO_->readBlockRangeFromMeta(segmentName, meta, start, end);

                // Create DataBlock for caching
                auto dbPtr = std::make_shared<DataBlock>();
                dbPtr->entries.reserve(sub.size());

                for (auto &[k, v]: sub)
                {
                    dbPtr->entries.push_back(SSTableEntry{
                        k,
                        std::move(v.value),
                        v.tombstone,
                        v.seqNum
                    });

                    result.insert_or_assign(
                        dbPtr->entries.back().key,
                        ValueType{
                            .value = dbPtr->entries.back().value,
                            .tombstone = dbPtr->entries.back().tombstone,
                            .seqNum = dbPtr->entries.back().seqNum
                        }
                    );
                }

                // Cache the block
                if (blockCache_)
                {
                    blockCache_->put(cacheKey, dbPtr);
                }
            }
            catch (const std::exception &e)
            {
                LOG(LogLevel::Warn, "Failed to read block at offset {} during range scan in {}: {}",
                    meta.offset, segmentName, e.what());
                // Continue with other blocks
            }
        }

        return result;
    }

    [[nodiscard]] MemTableMap scan() const override
    {
        LOG(LogLevel::Debug, "SortedRun::scan in segment={}", segmentName);
        LSM_COUNTER_ADD(MetricId::SortedRunScanCount, MetricsComponentId::SortedRun);
        LSM_SCOPED_TIMER(MetricId::SortedRunScanLatency, MetricsComponentId::SortedRun);

        ReadLock readLock(mutex_);

        if (!isValid_ || metadataBlocks_.empty())
        {
            LOG(LogLevel::Debug, "SortedRun::scan on invalid/empty segment: {}", segmentName);
            return {};
        }

        MemTableMap result;
        for (const auto &meta: metadataBlocks_)
        {
            const std::string cacheKey = makeCacheKey(meta.offset, meta.size);

            // Try cache first
            if (blockCache_)
            {
                if (auto cached = blockCache_->get(cacheKey))
                {
                    for (const auto &e: cached->entries)
                    {
                        result.insert_or_assign(e.key, ValueType{
                                                    .value = e.value,
                                                    .tombstone = e.tombstone,
                                                    .seqNum = e.seqNum
                                                });
                    }
                    continue;
                }
            }

            // Cache miss - read from disk
            try
            {
                auto sub = ssTableIO_->readBlockRangeFromMeta(segmentName, meta, MIN_KEY, MAX_KEY);

                auto dbPtr = std::make_shared<DataBlock>();
                dbPtr->entries.reserve(sub.size());

                for (auto &[k, v]: sub)
                {
                    dbPtr->entries.push_back(SSTableEntry{
                        k,
                        std::move(v.value),
                        v.tombstone,
                        v.seqNum
                    });

                    result.insert_or_assign(
                        dbPtr->entries.back().key,
                        ValueType{
                            .value = dbPtr->entries.back().value,
                            .tombstone = dbPtr->entries.back().tombstone,
                            .seqNum = dbPtr->entries.back().seqNum
                        }
                    );
                }

                // Cache the block
                if (blockCache_)
                {
                    blockCache_->put(cacheKey, dbPtr);
                }
            }
            catch (const std::exception &e)
            {
                LOG(LogLevel::Error, "Failed to read block at offset {} during full scan in {}: {}",
                    meta.offset, segmentName, e.what());
                // Continue with other blocks - partial results are better than failure
            }
        }

        return result;
    }

    [[nodiscard]] const std::vector<BlockMetadata> &blocks() const override
    {
        return metadataBlocks_;
    }

    [[nodiscard]] const std::string &file() const override
    {
        return segmentName;
    }

    [[nodiscard]] const Key &minKey() const override
    {
        return minKey_;
    }

    [[nodiscard]] const Key &maxKey() const override
    {
        return maxKey_;
    }

    void reloadIndex() override
    {
        LOG(LogLevel::Info, "SortedRun::reloadIndex for {}", segmentName);

        try
        {
            WriteLock writeLock(mutex_);

            if (!fs::exists(segmentName))
            {
                LOG(LogLevel::Error, "Cannot reload - segment file missing: {}", segmentName);
                isValid_ = false;
                metadataBlocks_.clear();
                indexBlock_.index.clear();
                filterBlock_.reset();
                bloomFilter_.reset();
                return;
            }

            // Reload metadata
            metadataBlocks_ = ssTableIO_->loadMetadata(segmentName);

            if (metadataBlocks_.empty())
            {
                LOG(LogLevel::Warn, "Reload produced empty metadata for {}", segmentName);
                isValid_ = false;
                indexBlock_.index.clear();
                filterBlock_.reset();
                bloomFilter_.reset();
                return;
            }

            // Validate reloaded metadata
            if (!validateMetadata())
            {
                LOG(LogLevel::Error, "Reloaded metadata is invalid for {}", segmentName);
                isValid_ = false;
                return;
            }

            // Update key range
            minKey_ = metadataBlocks_.front().minKey;
            maxKey_ = metadataBlocks_.back().maxKey;

            // Rebuild structures
            rebuildIndexAndFilters();

            // Try to reload bloom, fallback to rebuild if needed
            if (!loadBloomFilter())
            {
                LOG(LogLevel::Info, "Rebuilding bloom after index reload for {}", segmentName);
                (void) rebuildRunLevelBloomFromData();
            }

            isValid_ = true;
            LOG(LogLevel::Info, "Index reloaded successfully for {}", segmentName);
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "reloadIndex failed for {}: {}", segmentName, e.what());
            WriteLock writeLock(mutex_);
            isValid_ = false;
        }
    }

    [[nodiscard]] SortedRunDebugInfo debugInfo(bool includeBlocks) const override
    {
        ReadLock readLock(mutex_);

        SortedRunDebugInfo info;
        info.file = segmentName;
        info.level = level;
        info.minKey = minKey_;
        info.maxKey = maxKey_;
        info.totalBlocks = static_cast<uint64_t>(metadataBlocks_.size());

        if (includeBlocks)
        {
            info.blocks.reserve(metadataBlocks_.size());
            for (size_t i = 0; i < metadataBlocks_.size(); ++i)
            {
                const auto &m = metadataBlocks_[i];
                BlockDebugInfo bd;
                bd.index = i;
                bd.minKey = m.minKey;
                bd.maxKey = m.maxKey;
                bd.offset = m.offset;
                bd.sizeBytes = m.size;
                info.blocks.push_back(std::move(bd));
            }
        }

        return info;
    }

private:
    // Generate a unique cache key that includes both offset and size to avoid collisions
    [[nodiscard]] std::string makeCacheKey(uint64_t offset, uint64_t size) const
    {
        return segmentName + ":" + std::to_string(offset) + ":" + std::to_string(size);
    }

    bool validateMetadata() const
    {
        if (metadataBlocks_.empty())
        {
            return false;
        }

        // Check that blocks are sorted by minKey
        for (size_t i = 1; i < metadataBlocks_.size(); ++i)
        {
            if (metadataBlocks_[i].minKey < metadataBlocks_[i - 1].maxKey)
            {
                LOG(LogLevel::Error, "Metadata blocks are not properly ordered at index {}", i);
                return false;
            }
        }

        // Check each block has a valid range
        for (size_t i = 0; i < metadataBlocks_.size(); ++i)
        {
            const auto &block = metadataBlocks_[i];
            if (block.minKey.empty() || block.maxKey.empty())
            {
                LOG(LogLevel::Error, "Block {} has empty key range", i);
                return false;
            }
            if (block.minKey > block.maxKey)
            {
                LOG(LogLevel::Error, "Block {} has inverted key range: {} > {}",
                    i, block.minKey, block.maxKey);
                return false;
            }
            if (block.size == 0)
            {
                LOG(LogLevel::Warn, "Block {} has zero size", i);
            }
        }

        return true;
    }

    void rebuildIndexAndFilters()
    {
        indexBlock_.index.clear();
        indexBlock_.index.reserve(metadataBlocks_.size());

        filterBlock_ = FilterBlock(metadataBlocks_.size());

        for (const auto &m: metadataBlocks_)
        {
            indexBlock_.index.emplace_back(m.minKey, m);
            filterBlock_->blockBlooms.emplace_back(m.bloom);
        }

        LOG(LogLevel::Debug, "Rebuilt index with {} entries for {}",
            indexBlock_.index.size(), segmentName);
    }

    // Rebuild bloom filter by actually scanning all keys in the run (expensive but thorough)
    bool rebuildRunLevelBloomFromData()
    {
        try
        {
            LOG(LogLevel::Info, "Rebuilding bloom from data for {}", segmentName);

            auto newBloom = std::make_unique<BloomFilter<Key>>();

            // Scan all blocks and insert all keys
            for (const auto &meta: metadataBlocks_)
            {
                try
                {
                    auto entries = ssTableIO_->readBlockRangeFromMeta(
                        segmentName, meta, MIN_KEY, MAX_KEY
                    );

                    for (const auto &key: entries | views::keys)
                    {
                        newBloom->insert(key);
                    }
                }
                catch (const std::exception &e)
                {
                    LOG(LogLevel::Error, "Failed to read block at offset {} for bloom rebuild: {}",
                        meta.offset, e.what());
                    return false;
                }
            }

            bloomFilter_ = std::move(newBloom);

            // Try to persist the rebuilt bloom
            (void) saveBloomFilter();

            LOG(LogLevel::Info, "Successfully rebuilt bloom filter from data for {}", segmentName);
            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "Failed to rebuild bloom from data for {}: {}", segmentName, e.what());
            return false;
        }
    }

    bool saveBloomFilter() const
    {
        try
        {
            if (!bloomFilter_)
            {
                return false;
            }

            const std::string bloomPath = segmentName + ".bloom";
            const std::string tmpPath = bloomPath + ".tmp";

            storage::FileManager fm(tmpPath, storage::FileOpenMode::CACHED,
                                    storage::FileType::BLOCK_METADATA);
            fm.openForWrite(false, true);

            fsser::FileWriter bloomWriter(fm);
            const std::string bloomBlob = bloomFilter_->serializeToString();

            if (bloomBlob.empty())
            {
                LOG(LogLevel::Warn, "Bloom serialization produced empty data for {}", segmentName);
                return false;
            }

            bloomWriter.appendRaw(bloomBlob.data(), bloomBlob.size());
            bloomWriter.flush();

            // Atomic rename
            std::filesystem::rename(tmpPath, bloomPath);

            LOG(LogLevel::Debug, "Saved bloom filter ({} bytes) for {}",
                bloomBlob.size(), segmentName);

            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Warn, "Failed to save bloom filter for {}: {}", segmentName, e.what());

            // Clean up the tmp file if it exists
            try
            {
                const std::string tmpPath = segmentName + ".bloom.tmp";
                if (fs::exists(tmpPath))
                {
                    fs::remove(tmpPath);
                }
            }
            catch (...)
            {
            }

            return false;
        }
    }

    bool loadBloomFilter()
    {
        try
        {
            const std::string bloomPath = segmentName + ".bloom";

            if (!fs::exists(bloomPath))
            {
                LOG(LogLevel::Debug, "Bloom file does not exist: {}", bloomPath);
                return false;
            }

            storage::FileManager fm(bloomPath, storage::FileOpenMode::CACHED,
                                    storage::FileType::BLOCK_METADATA);
            fm.openForRead();

            const auto fileSize = fm.size();
            if (fileSize == 0)
            {
                LOG(LogLevel::Warn, "Bloom file is empty: {}", bloomPath);
                return false;
            }

            fsser::FileReader bloomReader(fm);
            std::vector<char> buf(fileSize);
            bloomReader.readAt(buf.data(), fileSize, 0);

            std::string bloomBlob(buf.data(), fileSize);

            auto newBloom = std::make_unique<BloomFilter<Key>>();
            newBloom->deserializeFromBuffer(bloomBlob);

            bloomFilter_ = std::move(newBloom);

            LOG(LogLevel::Debug, "Loaded bloom filter ({} bytes) from {}", fileSize, bloomPath);
            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Warn, "Failed to load bloom filter for {}: {}", segmentName, e.what());
            bloomFilter_.reset();
            return false;
        }
    }

    static std::string generateSegmentName(const std::string &dataDir, size_t level)
    {
        // Use nanosecond timestamp and random component to ensure uniqueness
        static std::atomic<uint64_t> counter{0};
        uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);

        return dataDir + "/sortedrun_level" + std::to_string(level) +
               "_" + std::to_string(nowNs()) + "_" + std::to_string(seq) + ".sst";
    }

private:
    // Configuration
    size_t level;
    size_t blockSize;
    std::string segmentName;

    // Core components
    std::shared_ptr<ISSTableIO> ssTableIO_;
    std::shared_ptr<BlockCache<DataBlock>> blockCache_;
    std::unique_ptr<BloomFilter<Key>> bloomFilter_;

    // Metadata and indexes
    std::vector<BlockMetadata> metadataBlocks_;
    IndexBlock indexBlock_;
    std::optional<FilterBlock> filterBlock_;

    // Key range (initialized to safe defaults)
    Key minKey_;
    Key maxKey_;

    // State tracking
    atomic<bool> isValid_;

    // Thread safety
    mutable std::shared_mutex mutex_;
};
