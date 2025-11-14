#pragma once
#include <Header.h>
#include "bloom/BloomFilter.h"
#include "fs/FileManager.h"
#include "fs/FileSystemSerializer.h"
#include "sstable/SortedRun.h"

struct RunMetadata
{
    std::string file;
    Key minKey;
    Key maxKey;
    size_t level = 0;

    // Bloom filter info
    std::string bloomFile;
    std::shared_ptr<BloomFilter<Key>> bloom;

    // Optional: file size for size-tiered compaction
    size_t fileSize = 0;

    // Optional: creation timestamp for FIFO or time-based policies
    uint64_t timestamp = 0;

    bool loadBloom(const std::string &baseDir)
    {
        if (bloom) return true;

        if (bloomFile.empty())
        {
            bloomFile = file + ".bloom";
        }

        try
        {
            const std::string path = (std::filesystem::path(baseDir) / bloomFile).string();
            if (!std::filesystem::exists(path)) return false;

            storage::FileManager fm(path, storage::FileOpenMode::CACHED, storage::FileType::BLOCK_METADATA);
            fm.openForRead();

            const auto sz = fm.size();
            if (sz == 0) return false;

            const fsser::FileReader reader(fm);
            std::vector<char> buf(sz);
            reader.readAt(buf.data(), sz, 0);

            bloom = std::make_shared<BloomFilter<Key>>();
            bloom->deserializeFromBuffer(std::string(buf.data(), sz));
            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Warn, "Failed to load bloom for {}: {}", file, e.what());
            return false;
        }
    }

    // Save bloom filter
    [[nodiscard]] bool saveBloom(const std::string &baseDir) const
    {
        if (!bloom) return false;

        try
        {
            const std::string path = (std::filesystem::path(baseDir) / bloomFile).string();
            const std::string tmp = path + ".tmp";

            storage::FileManager fm(tmp, storage::FileOpenMode::CACHED, storage::FileType::BLOCK_METADATA);
            fm.openForWrite(false, true);

            fsser::FileWriter writer(fm);
            const std::string blob = bloom->serializeToString();
            if (!blob.empty())
            {
                writer.appendRaw(blob.data(), blob.size());
            }
            writer.flush();

            std::filesystem::rename(tmp, path);
            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Warn, "Failed to save bloom for {}: {}", file, e.what());
            return false;
        }
    }
};

// Computed level metadata (not persisted, calculated on-demand)
struct LevelMetadata
{
    Key minKey = MAX_KEY;
    Key maxKey = MIN_KEY;
    size_t runCount = 0;
    size_t totalSize = 0;
    std::shared_ptr<BloomFilter<Key>> mergedBloom;
};

struct LevelDebugInfo
{
    size_t level = 0;
    Key levelMinKey;
    Key levelMaxKey;
    std::vector<SortedRunDebugInfo> runs;
};

class ISSTableManager
{
public:
    virtual ~ISSTableManager() = default;

    [[nodiscard]] virtual std::string addSortedRun(const MemTableMap &entries) = 0;

    [[nodiscard]] virtual ValueType get(const Key &key) const = 0;

    [[nodiscard]] virtual bool contains(const Key &key) const = 0;

    [[nodiscard]] virtual MemTableMap rangeScan(const Key &startKey, const Key &endKey) const = 0;

    [[nodiscard]] virtual MemTableMap scan() const = 0;

    virtual void compact() = 0;

    [[nodiscard]] virtual std::vector<std::vector<std::shared_ptr<SortedRun>>> getLevels() const = 0;

    [[nodiscard]] virtual std::vector<std::string> getSegmentFiles() const = 0;

    [[nodiscard]] virtual uint32_t getMaxLevels() const = 0;

    [[nodiscard]] virtual bool compactLevel(size_t level) = 0;

    virtual void printLayout() const = 0;

    [[nodiscard]] virtual std::vector<LevelDebugInfo> debugLayout(bool includeBlocks = true) const = 0;
};
