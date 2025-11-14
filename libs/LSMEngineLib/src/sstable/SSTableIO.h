#pragma once
#include <Header.h>
#include <zstd.h>
#include "bloom/BloomFilter.h"
#include "exception/Exceptions.h"
#include "fs/FileManager.h"
#include "fs/FileSystemSerializer.h"

struct SSTableEntry
{
    std::string key;
    std::string value;
    bool tombstone = false;
    uint64_t seqNum = 0;

    [[nodiscard]] std::string toString() const
    {
        std::ostringstream oss;
        oss << "{key: " << std::quoted(key)
            << ", value: " << std::quoted(value)
            << ", tombstone: " << (tombstone ? "true" : "false")
            << ", seqNum: " << seqNum << "}";

        return oss.str();
    }

    [[nodiscard]] std::string serialize() const
    {
        std::ostringstream oss(std::ios::binary);

        auto writeString = [&](const std::string &s) {
            fsser::Serializer::writeVarintToStream(oss, s.size());
            oss.write(s.data(), static_cast<std::streamsize>(s.size()));
        };

        writeString(key);
        writeString(value);
        oss.write(reinterpret_cast<const char *>(&tombstone), sizeof(tombstone));
        fsser::Serializer::writeVarintToStream(oss, seqNum);

        return oss.str();
    }

    static SSTableEntry deserialize(const std::string &data)
    {
        std::istringstream iss(data, std::ios::binary);
        SSTableEntry entry;

        auto readString = [&](std::string &out) {
            const uint64_t len = fsser::Serializer::readVarintFromStream(iss);
            out.resize(len);
            if (len > 0 && !iss.read(out.data(), static_cast<std::streamsize>(len))) {
                throw std::runtime_error("Deserialize error: cannot read string data");
            }
        };

        readString(entry.key);
        readString(entry.value);

        if (!iss.read(reinterpret_cast<char *>(&entry.tombstone), sizeof(entry.tombstone))) {
            throw std::runtime_error("Deserialize error: cannot read tombstone");
        }

        entry.seqNum = fsser::Serializer::readVarintFromStream(iss);

        return entry;
    }
};

struct BlockMetadata
{
    Key minKey;
    Key maxKey;
    uint64_t offset = 0;
    uint32_t size = 0;
    uint32_t compressedSize = 0;
    BloomFilter<Key> bloom;

    BlockMetadata() : offset(0), size(0), bloom()
    {
    }

    // Use explicit types for constructor to match stored fields
    BlockMetadata(Key minKey,
                  Key maxKey,
                  const uint64_t offset,
                  const uint32_t size,
                  const uint32_t compressedSize) : minKey(std::move(minKey)),
                                                   maxKey(std::move(maxKey)),
                                                   offset(offset),
                                                   size(size),
                                                   compressedSize(compressedSize),
                                                   bloom()
    {
    }

    // Serialize / deserialize using FileSystemSerializer helpers (Writer/Reader)
    void serializeToWriter(fsser::FileWriter &w) const
    {
        // write minKey/maxKey as varint-prefixed strings
        fsser::Serializer::putStringToWriter(w, minKey);
        fsser::Serializer::putStringToWriter(w, maxKey);
        fsser::Serializer::putU64ToWriter(w, offset);
        fsser::Serializer::putU64ToWriter(w, static_cast<uint64_t>(size));
        fsser::Serializer::putU64ToWriter(w, static_cast<uint64_t>(compressedSize));

        // write bloom as a raw blob (serialize to string, then write blob)
        const std::string bloomBlob = bloom.serializeToString();
        fsser::Serializer::putBlobToWriter(w, bloomBlob);
    }

    static BlockMetadata deserializeFromReader(const fsser::FileReader &r, off_t &offset, const size_t fileSize)
    {
        BlockMetadata meta;
        std::string s;

        if (!fsser::Serializer::getStringFromReader(r, offset, fileSize, s)) throw std::runtime_error("Failed to read BlockMetadata.minKey");
        meta.minKey = std::move(s);

        if (!fsser::Serializer::getStringFromReader(r, offset, fileSize, s)) throw std::runtime_error("Failed to read BlockMetadata.maxKey");
        meta.maxKey = std::move(s);

        uint64_t v64 = 0;
        if (!fsser::Serializer::getU64FromReader(r, offset, fileSize, v64)) throw std::runtime_error("Failed to read BlockMetadata.offset");
        meta.offset = v64;

        if (!fsser::Serializer::getU64FromReader(r, offset, fileSize, v64)) throw std::runtime_error("Failed to read BlockMetadata.size");
        meta.size = static_cast<uint32_t>(v64);

        if (!fsser::Serializer::getU64FromReader(r, offset, fileSize, v64)) throw std::runtime_error("Failed to read BlockMetadata.compressedSize");
        meta.compressedSize = static_cast<uint32_t>(v64);

        // read bloom blob
        Buffer buf(BLOOM_FILTER_ITEM_COUNT);
        if (!fsser::Serializer::getBlobFromReader(r, offset, fileSize, buf)) throw std::runtime_error("Failed to read BlockMetadata.bloom");
        const std::string bloomStr(static_cast<const char *>(buf.data()), buf.size());
        try { meta.bloom.deserializeFromBuffer(bloomStr); }
        catch (...)
        {
            /* ignore bloom errors (best-effort) */
        }

        return meta;
    }
};

class ISSTableIO
{
public:
    virtual ~ISSTableIO() = default;

    virtual std::vector<BlockMetadata> writeSSTable(const std::string &filename,
                                                    const MemTableMap &entries,
                                                    size_t blockSize) = 0;

    virtual MemTableMap readAll(const std::string &filename) = 0;

    virtual ValueType get(const std::string &filename, const Key &key, const BlockMetadata &block) = 0;

    virtual MemTableMap rangeScan(const std::string &filename, const Key &start, const Key &end) = 0;

    virtual MemTableMap scan(const std::string &filename) = 0;

    virtual MemTableMap readBlockRange(const fsser::FileReader &in,
                                       const BlockMetadata &block,
                                       const Key &start,
                                       const Key &end) = 0;

    // Convenience helper: open the filename and read the given block's range.
    virtual MemTableMap readBlockRangeFromMeta(const std::string &filename,
                                               const BlockMetadata &block,
                                               const Key &start,
                                               const Key &end) = 0;

    // Load only the footer/metadata region (per-block metadata) without reading data blocks.
    virtual std::vector<BlockMetadata> loadMetadata(const std::string &filename) = 0;
};

class JSONSSTableIO final : public ISSTableIO
{
public:
    std::vector<BlockMetadata> writeSSTable(const std::string &filename,
                                            const MemTableMap &entries,
                                            size_t blockSize) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForWrite(false, true); // truncate/create
        fsser::FileWriter out(fm);

        std::vector<BlockMetadata> blocks;
        uint64_t offset = 0;
        size_t currentSize = 0;
        std::vector<nlohmann::json> block;
        BloomFilter<std::string> runBloom;

        for (const auto &[key, value]: entries)
        {
            nlohmann::json j
            {
                {"key", key},
                {"seq", value.seqNum},
                {"tombstone", value.tombstone},
                {"value", nlohmann::json(value.value)}
            };

            const std::string serialized = j.dump();
            currentSize += serialized.size();
            block.push_back(j);
            runBloom.insert(key);

            if (currentSize >= blockSize && !block.empty())
            {
                offset = writeBlock(out, block, blocks, offset);
                block.clear();
                currentSize = 0;
            }
        }
        if (!block.empty()) offset = writeBlock(out, block, blocks, offset);

        writeFooter(out, blocks);
        out.flush();

        // Persist per-run bloom filter alongside SST file atomically using FileManager/FileWriter
        try
        {
            const std::string bloomPath = filename + ".bloom";
            const std::string tmpPath = bloomPath + ".tmp";

            // write to tmp file
            storage::FileManager bfFm(tmpPath, storage::FileOpenMode::CACHED, storage::FileType::BLOCK_METADATA);
            bfFm.openForWrite(false, true);

            fsser::FileWriter bfWriter(bfFm);
            const std::string bloomBlob = runBloom.serializeToString();
            bfWriter.appendRaw(bloomBlob.data(), bloomBlob.size());
            bfWriter.flush();

            // atomic rename
            std::filesystem::rename(tmpPath, bloomPath);
        }
        catch (...)
        {
            /* non-fatal: bloom persistence failure shouldn't break SSTable write */
        }

        return blocks;
    }

    MemTableMap readAll(const std::string &filename) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);
        const auto blocks = readFooter(filename);

        MemTableMap result;
        for (const auto &b: blocks)
        {
            auto entries = readBlock(reader, b);
            for (auto &e: entries) result[e.key] = {.value = e.value, .tombstone = e.tombstone, .seqNum = 0};
        }

        return result;
    }

    ValueType get(const std::string &filename, const Key &key, const BlockMetadata &block) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);

        if (block.size == 0) throw InternalServerError("Block size is 0");

        std::vector<char> data(block.compressedSize);
        reader.readAt(data.data(), block.compressedSize, static_cast<off_t>(block.offset));

        auto uncompressedData = decompressBlock(data.data(), data.size(), block.size);

        auto arr = nlohmann::json::parse(uncompressedData);
        for (const auto &entry: arr)
        {
            const std::string k = entry["key"].get<std::string>();
            const bool tombstone = entry["tombstone"].get<bool>();
            const auto value = entry["value"].get<std::string>();
            const auto seq = entry["seq"].get<uint64_t>();

            if (k == key)
            {
                return ValueType{.value = value, .tombstone = tombstone, .seqNum = seq};
            }
        }

        throw KeyNotFound(key);
    }

    MemTableMap rangeScan(const std::string &filename, const Key &start, const Key &end) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);
        const auto blocks = readFooter(filename);

        MemTableMap result;
        for (const auto &b: blocks)
        {
            if (b.maxKey < start || b.minKey > end) continue; // disjoint
            if (b.minKey > end) break;

            auto sub = readBlockRange(reader, b, start, end);
            for (auto &[k, v]: sub) result[k] = v;
        }

        return result;
    }

    MemTableMap scan(const std::string &filename) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);
        const auto blocks = readFooter(filename);

        MemTableMap result;
        for (const auto &b: blocks)
        {
            auto sub = readBlockRange(reader, b, MIN_KEY, MAX_KEY);
            for (auto &[k, v]: sub) result[k] = v;
        }

        return result;
    }

    MemTableMap readBlockRange(const fsser::FileReader &in,
                               const BlockMetadata &block,
                               const Key &start,
                               const Key &end) override
    {
        MemTableMap result;
        if (block.size == 0) return result;

        std::vector<char> data(block.compressedSize);
        in.readAt(data.data(), block.compressedSize, static_cast<off_t>(block.offset));
        std::string uncompressedData = decompressBlock(data.data(), data.size(), block.size);

        auto arr = nlohmann::json::parse(uncompressedData);
        for (const auto &entry: arr)
        {
            const std::string key = entry["key"].get<std::string>();
            const bool tombstone = entry["tombstone"].get<bool>();
            const auto value = entry["value"].get<std::string>();
            const auto seq = entry["seq"].get<uint64_t>();

            if (key < start) continue;
            if (key > end) break;

            result[key] = {.value = value, .tombstone = tombstone, .seqNum = seq};
        }

        return result;
    }

    // Convenience helper: open the filename and read the given block's range.
    MemTableMap readBlockRangeFromMeta(const std::string &filename,
                                       const BlockMetadata &block,
                                       const Key &start,
                                       const Key &end) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);
        return readBlockRange(reader, block, start, end);
    }

    // Load only the footer/metadata region (per-block metadata) without reading data blocks.
    std::vector<BlockMetadata> loadMetadata(const std::string &filename) override
    {
        return readFooter(filename);
    }

private:
    static uint64_t writeBlock(fsser::FileWriter &out,
                               const std::vector<nlohmann::json> &block,
                               std::vector<BlockMetadata> &blocks,
                               const uint64_t offset)
    {
        if (block.empty()) return offset;

        // Compress block data
        const std::string jsonData = nlohmann::json(block).dump();
        const std::string compressed = compressBlock(jsonData);

        BlockMetadata meta;
        meta.offset = offset;
        meta.size = static_cast<uint32_t>(jsonData.size());
        meta.compressedSize = static_cast<uint32_t>(compressed.size());
        meta.minKey = block.front()["key"].get<std::string>();
        meta.maxKey = block.back()["key"].get<std::string>();

        // populate block bloom filter with keys
        for (const auto &entry: block) meta.bloom.insert(entry["key"].get<std::string>());

        // write compressed block bytes
        out.appendRaw(compressed.data(), compressed.size());

        // advance offset by compressed size
        blocks.push_back(std::move(meta));

        return offset + static_cast<uint64_t>(compressed.size());
    }

    static void writeFooter(fsser::FileWriter &out, const std::vector<BlockMetadata> &blocks)
    {
        // Record where a metadata region starts
        const auto metaStart = out.position();

        // Serialize each BlockMetadata (this writes bloom as well)
        for (const auto &b: blocks)
        {
            b.serializeToWriter(out);
        }

        // Compute metadata region size
        const auto metaEnd = out.position();
        if (metaEnd < metaStart) throw std::runtime_error("Invalid metadata region size");
        const auto metaRegionSize = static_cast<uint64_t>(metaEnd - metaStart);
        const auto numBlocks = static_cast<uint64_t>(blocks.size());

        // Write metaRegionSize then numBlocks then magic
        fsser::Serializer::putU64ToWriter(out, metaRegionSize);
        fsser::Serializer::putU64ToWriter(out, numBlocks);
        out.appendRaw("META", 4);
        out.flush();
    }

    static std::vector<BlockMetadata> readFooter(const std::string &filename)
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        if (fm.size() < sizeof(uint64_t) * 2 + 4) throw std::runtime_error("File too small to contain footer");

        // read magic
        char magic[4];
        fsser::FileReader reader(fm);
        reader.readAt(magic, 4, static_cast<off_t>(fm.size() - 4));
        if (std::string(magic, 4) != "META") throw std::runtime_error("Invalid or missing SSTable footer magic");

        // read metaRegionSize and numBlocks using Serializer helpers
        off_t offset = static_cast<off_t>(fm.size() - 4 - 2 * sizeof(uint64_t));

        uint64_t metaRegionSize = 0;
        if (!fsser::Serializer::getU64FromReader(reader, offset, fm.size(), metaRegionSize)) {
            throw std::runtime_error("Failed to read metaRegionSize from footer");
        }

        uint64_t numBlocks = 0;
        if (!fsser::Serializer::getU64FromReader(reader, offset, fm.size(), numBlocks)) {
            throw std::runtime_error("Failed to read numBlocks from footer");
        }

        const off_t metaStart = static_cast<off_t>(fm.size() - (4 + 2 * sizeof(uint64_t) + metaRegionSize));
        if (metaStart < 0) throw std::runtime_error("Invalid metaRegionSize / corrupt file");

        // deserialize numBlocks entries
        std::vector<BlockMetadata> blocks;
        blocks.reserve(numBlocks);
        off_t readOffset = metaStart;
        for (uint64_t i = 0; i < numBlocks; ++i)
        {
            auto meta = BlockMetadata::deserializeFromReader(reader, readOffset, fm.size());
            blocks.push_back(std::move(meta));
        }

        return blocks;
    }

    // Helpers using zstd
    static std::string compressBlock(const std::string &data)
    {
        const size_t compressedSize = ZSTD_compressBound(data.size());
        std::vector<char> compressedBuf(compressedSize);
        const size_t outSize = ZSTD_compress(compressedBuf.data(), compressedSize, data.data(), data.size(), 1);
        if (ZSTD_isError(outSize)) throw std::runtime_error(std::string("ZSTD compression failed: ") + ZSTD_getErrorName(outSize));
        return std::string(compressedBuf.data(), compressedBuf.data() + outSize);
    }

    static std::string decompressBlock(const char *data, size_t len, const size_t originalSize)
    {
        std::string decompressed;
        decompressed.resize(originalSize);
        const size_t ret = ZSTD_decompress(decompressed.data(), originalSize, data, len);
        if (ZSTD_isError(ret)) throw std::runtime_error(std::string("ZSTD decompression failed: ") + ZSTD_getErrorName(ret));
        if (ret != originalSize) decompressed.resize(ret);
        return decompressed;
    }

    static std::vector<SSTableEntry> readBlock(const fsser::FileReader &in, const BlockMetadata &meta)
    {
        if (meta.size == 0) return {};
        std::vector<char> data(meta.compressedSize);
        in.readAt(data.data(), meta.compressedSize, static_cast<off_t>(meta.offset));

        auto uncompressedData = decompressBlock(data.data(), data.size(), meta.size);

        auto arr = nlohmann::json::parse(uncompressedData);
        std::vector<SSTableEntry> entries;
        entries.reserve(arr.size());
        for (const auto &j: arr)
        {
            const std::string k = j["key"].get<std::string>();
            const bool tombstone = j["tombstone"].get<bool>();
            const std::string val = j["value"].get<std::string>();
            const uint64_t seq = j["seq"].get<uint64_t>();
            entries.push_back(SSTableEntry{std::move(k), std::move(val), tombstone, seq});
        }
        return entries;
    }
};

// ============================================================================
// Binary SSTable IO with Prefix Compression and Inline Values
// ============================================================================
class BinarySSTableIO final : public ISSTableIO
{
public:
    // Binary format with PREFIX-COMPRESSED KEYS and INLINE VALUES:
    // [Block 1 compressed data] [Block 2 compressed data] ... [Block N compressed data]
    // [Metadata region with all BlockMetadata serialized]
    // [metaRegionSize: u64] [numBlocks: u64] [magic: "META"]
    std::vector<BlockMetadata> writeSSTable(const std::string &filename,
                                            const MemTableMap &entries,
                                            size_t blockSize) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForWrite(false, true); // truncate/create
        fsser::FileWriter out(fm);

        std::vector<BlockMetadata> blocks;
        uint64_t offset = 0;
        size_t currentSize = 0;
        std::vector<SSTableEntry> block;
        BloomFilter<std::string> runBloom;

        for (const auto &[key, value]: entries)
        {
            const SSTableEntry entry{key, value.value, value.tombstone, value.seqNum};
            // Estimate compressed size with prefix compression (conservative estimate)
            currentSize += key.size() / 2 + value.value.size() + 10;
            block.push_back(entry);
            runBloom.insert(key);

            if (currentSize >= blockSize && !block.empty())
            {
                offset = writePrefixCompressedBlock(out, block, blocks, offset);
                block.clear();
                currentSize = 0;
            }
        }
        if (!block.empty()) offset = writePrefixCompressedBlock(out, block, blocks, offset);

        writeBinaryFooter(out, blocks);
        out.flush();

        // Persist a per-run bloom filter alongside the SST file atomically
        try
        {
            const std::string bloomPath = filename + ".bloom";
            const std::string tmpPath = bloomPath + ".tmp";

            storage::FileManager bfFm(tmpPath, storage::FileOpenMode::CACHED, storage::FileType::BLOCK_METADATA);
            bfFm.openForWrite(false, true);

            fsser::FileWriter bfWriter(bfFm);
            const std::string bloomBlob = runBloom.serializeToString();
            if (!bloomBlob.empty()) bfWriter.appendRaw(bloomBlob.data(), bloomBlob.size());
            bfWriter.flush();
            std::filesystem::rename(tmpPath, bloomPath);
        }
        catch (...)
        {
            /* non-fatal: bloom persistence failure shouldn't break SSTable write */
        }

        return blocks;
    }

    MemTableMap readAll(const std::string &filename) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);
        const auto blocks = readBinaryFooter(filename);

        MemTableMap result;
        for (const auto &b: blocks)
        {
            auto entries = readPrefixCompressedBlock(reader, b);
            for (auto &e: entries)
            {
                result[e.key] = {.value = e.value, .tombstone = e.tombstone, .seqNum = e.seqNum};
            }
        }
        return result;
    }

    ValueType get(const std::string &filename, const Key &key, const BlockMetadata &block) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        if (block.size == 0) throw InternalServerError("Block size is 0");

        std::vector<char> data(block.compressedSize);
        fsser::FileReader reader(fm);
        reader.readAt(data.data(), block.compressedSize, static_cast<off_t>(block.offset));

        const auto uncompressedData = decompressBinaryBlock(data.data(), data.size(), block.size);

        // Parse PREFIX-COMPRESSED entries
        std::istringstream iss(uncompressedData, std::ios::binary);
        const uint64_t numEntries = fsser::Serializer::readVarintFromStream(iss);

        std::string prevKey;
        for (uint64_t i = 0; i < numEntries; ++i)
        {
            const uint64_t sharedLen = fsser::Serializer::readVarintFromStream(iss);
            const uint64_t uniqueLen = fsser::Serializer::readVarintFromStream(iss);

            std::string suffix(uniqueLen, '\0');
            if (uniqueLen > 0 && !iss.read(suffix.data(), static_cast<std::streamsize>(uniqueLen))) throw std::runtime_error("Failed to read key suffix");

            // Reconstruct key from prefix compression
            std::string currentKey = prevKey.substr(0, sharedLen) + suffix;

            const uint64_t valueLen = fsser::Serializer::readVarintFromStream(iss);
            std::string value(valueLen, '\0');
            if (valueLen > 0 && !iss.read(value.data(), static_cast<std::streamsize>(valueLen))) throw std::runtime_error("Failed to read value");

            char tombstone;
            if (!iss.read(&tombstone, 1)) throw std::runtime_error("Failed to read tombstone");

            const uint64_t seqNum = fsser::Serializer::readVarintFromStream(iss);

            if (currentKey == key)
            {
                return ValueType{.value = value, .tombstone = static_cast<bool>(tombstone), .seqNum = seqNum};
            }

            prevKey = std::move(currentKey);
        }

        throw KeyNotFound(key);
    }

    MemTableMap rangeScan(const std::string &filename, const Key &start, const Key &end) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);
        const auto blocks = readBinaryFooter(filename);
        MemTableMap result;

        for (const auto &b: blocks)
        {
            if (b.maxKey < start || b.minKey > end) continue; // disjoint
            if (b.minKey > end) break; // sorted blocks, early exit

            auto sub = readPrefixCompressedBlockRange(reader, b, start, end);
            for (auto &[k, v]: sub) result[k] = v;
        }

        return result;
    }

    MemTableMap scan(const std::string &filename) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        fsser::FileReader reader(fm);
        const auto blocks = readBinaryFooter(filename);
        MemTableMap result;

        for (const auto &b: blocks)
        {
            auto sub = readPrefixCompressedBlockRange(reader, b, MIN_KEY, MAX_KEY);
            for (auto &[k, v]: sub) result[k] = v;
        }

        return result;
    }

    MemTableMap readBlockRange(const fsser::FileReader &in,
                               const BlockMetadata &block,
                               const Key &start,
                               const Key &end) override
    {
        return readPrefixCompressedBlockRange(in, block, start, end);
    }

    MemTableMap readBlockRangeFromMeta(const std::string &filename,
                                       const BlockMetadata &block,
                                       const Key &start,
                                       const Key &end) override
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();
        fsser::FileReader reader(fm);
        return readPrefixCompressedBlockRange(reader, block, start, end);
    }

    std::vector<BlockMetadata> loadMetadata(const std::string &filename) override
    {
        return readBinaryFooter(filename);
    }

private:
    // ========================================================================
    // Helper: Calculate shared prefix length between two strings
    // ========================================================================
    static size_t sharedPrefixLength(const std::string &a, const std::string &b)
    {
        const size_t minLen = std::min(a.size(), b.size());
        size_t i = 0;
        while (i < minLen && a[i] == b[i]) ++i;
        return i;
    }

    // ========================================================================
    // Write block with PREFIX-COMPRESSED keys and INLINE values
    // ========================================================================
    // Format: [numEntries: varint]
    //         For each entry:
    //           [sharedLen: varint] [uniqueLen: varint] [suffix: bytes]
    //           [valueLen: varint] [value: bytes]
    //           [tombstone: 1 byte] [seqNum: varint]
    //
    // Example: Keys ["user:1000:name", "user:1000:email", "user:1000:phone"]
    //   Entry 1: shared=0, unique=14, "user:1000:name"
    //   Entry 2: shared=10, unique=5, "email"  (saves 10 bytes!)
    //   Entry 3: shared=10, unique=5, "phone"  (saves 10 bytes!)
    static uint64_t writePrefixCompressedBlock(fsser::FileWriter &out,
                                               const std::vector<SSTableEntry> &entries,
                                               std::vector<BlockMetadata> &blocks,
                                               uint64_t offset)
    {
        if (entries.empty()) return offset;

        std::ostringstream oss(std::ios::binary);
        fsser::Serializer::writeVarintToStream(oss, entries.size());

        std::string prevKey;
        for (const auto &entry: entries)
        {
            // Calculate shared prefix with previous key
            const size_t sharedLen = sharedPrefixLength(prevKey, entry.key);
            const size_t uniqueLen = entry.key.size() - sharedLen;

            // Write prefix-compressed key
            fsser::Serializer::writeVarintToStream(oss, sharedLen);
            fsser::Serializer::writeVarintToStream(oss, uniqueLen);
            if (uniqueLen > 0)
            {
                oss.write(entry.key.data() + sharedLen, static_cast<std::streamsize>(uniqueLen));
            }

            // Write value inline
            fsser::Serializer::writeVarintToStream(oss, entry.value.size());
            if (!entry.value.empty())
            {
                oss.write(entry.value.data(), static_cast<std::streamsize>(entry.value.size()));
            }

            // Write tombstone (1 byte)
            const char tomb = entry.tombstone ? 1 : 0;
            oss.write(&tomb, 1);

            // Write seqNum as varint
            fsser::Serializer::writeVarintToStream(oss, entry.seqNum);

            prevKey = entry.key;
        }

        const std::string uncompressed = oss.str();
        const std::string compressed = compressBinaryBlock(uncompressed);

        BlockMetadata meta;
        meta.offset = offset;
        meta.size = static_cast<uint32_t>(uncompressed.size());
        meta.compressedSize = static_cast<uint32_t>(compressed.size());
        meta.minKey = entries.front().key;
        meta.maxKey = entries.back().key;

        // Populate block bloom with all keys
        for (const auto &entry: entries) meta.bloom.insert(entry.key);

        // Write compressed data
        out.appendRaw(compressed.data(), compressed.size());
        blocks.push_back(std::move(meta));
        return offset + static_cast<uint64_t>(compressed.size());
    }

    static void writeBinaryFooter(fsser::FileWriter &out, const std::vector<BlockMetadata> &blocks)
    {
        const auto metaStart = out.position();

        // Serialize each BlockMetadata
        for (const auto &b: blocks)
        {
            b.serializeToWriter(out);
        }

        const auto metaEnd = out.position();
        if (metaEnd < metaStart) throw std::runtime_error("Invalid metadata region size");

        const auto metaRegionSize = static_cast<uint64_t>(metaEnd - metaStart);
        const auto numBlocks = static_cast<uint64_t>(blocks.size());

        // Write footer
        fsser::Serializer::putU64ToWriter(out, metaRegionSize);
        fsser::Serializer::putU64ToWriter(out, numBlocks);
        out.appendRaw("META", 4);
        out.flush();
    }

    static std::vector<BlockMetadata> readBinaryFooter(const std::string &filename)
    {
        storage::FileManager fm(filename, storage::FileOpenMode::CACHED, storage::FileType::SORTED_RUN);
        fm.openForRead();

        if (fm.size() < sizeof(uint64_t) * 2 + 4) throw std::runtime_error("File too small to contain footer");

        // Read magic
        char magic[4];
        fsser::FileReader reader(fm);
        reader.readAt(magic, 4, static_cast<off_t>(fm.size() - 4));
        if (std::string(magic, 4) != "META") throw std::runtime_error("Invalid or missing SSTable footer magic");

        // Read metaRegionSize and numBlocks
        off_t offset = static_cast<off_t>(fm.size() - 4 - 2 * sizeof(uint64_t));
        uint64_t metaRegionSize = 0;
        if (!fsser::Serializer::getU64FromReader(reader, offset, fm.size(), metaRegionSize)) throw std::runtime_error("Failed to read metaRegionSize from footer");

        uint64_t numBlocks = 0;
        if (!fsser::Serializer::getU64FromReader(reader, offset, fm.size(), numBlocks)) throw std::runtime_error("Failed to read numBlocks from footer");

        const off_t metaStart = static_cast<off_t>(fm.size() - (4 + 2 * sizeof(uint64_t) + metaRegionSize));
        if (metaStart < 0) throw std::runtime_error("Invalid metaRegionSize / corrupt file");

        // Deserialize BlockMetadata entries
        std::vector<BlockMetadata> blocks;
        blocks.reserve(numBlocks);
        off_t readOffset = metaStart;
        for (uint64_t i = 0; i < numBlocks; ++i)
        {
            auto meta = BlockMetadata::deserializeFromReader(reader, readOffset, fm.size());
            blocks.push_back(std::move(meta));
        }

        return blocks;
    }

    // ========================================================================
    // Read and decompress PREFIX-COMPRESSED block
    // ========================================================================
    static std::vector<SSTableEntry> readPrefixCompressedBlock(const fsser::FileReader &in, const BlockMetadata &meta)
    {
        if (meta.size == 0) return {};

        std::vector<char> data(meta.compressedSize);
        in.readAt(data.data(), meta.compressedSize, static_cast<off_t>(meta.offset));

        const std::string uncompressed = decompressBinaryBlock(data.data(), data.size(), meta.size);

        // Parse prefix-compressed entries
        std::istringstream iss(uncompressed, std::ios::binary);
        const uint64_t numEntries = fsser::Serializer::readVarintFromStream(iss);

        std::vector<SSTableEntry> entries;
        entries.reserve(numEntries);

        std::string prevKey;
        for (uint64_t i = 0; i < numEntries; ++i)
        {
            const uint64_t sharedLen = fsser::Serializer::readVarintFromStream(iss);
            const uint64_t uniqueLen = fsser::Serializer::readVarintFromStream(iss);

            std::string suffix(uniqueLen, '\0');
            if (uniqueLen > 0 && !iss.read(suffix.data(), static_cast<std::streamsize>(uniqueLen))) throw std::runtime_error("Failed to read key suffix");

            // Reconstruct key from prefix compression
            std::string currentKey = prevKey.substr(0, sharedLen) + suffix;

            const uint64_t valueLen = fsser::Serializer::readVarintFromStream(iss);
            std::string value(valueLen, '\0');
            if (valueLen > 0 && !iss.read(value.data(), static_cast<std::streamsize>(valueLen))) throw std::runtime_error("Failed to read value");

            char tombstone;
            if (!iss.read(&tombstone, 1)) throw std::runtime_error("Failed to read tombstone");

            const uint64_t seqNum = fsser::Serializer::readVarintFromStream(iss);

            entries.push_back(SSTableEntry{
                std::move(currentKey),
                std::move(value),
                static_cast<bool>(tombstone),
                seqNum
            });

            prevKey = entries.back().key;
        }

        return entries;
    }

    // ========================================================================
    // Read prefix-compressed block with range filtering (for range scans)
    // ========================================================================
    static MemTableMap readPrefixCompressedBlockRange(const fsser::FileReader &in,
                                                      const BlockMetadata &block,
                                                      const Key &start,
                                                      const Key &end)
    {
        MemTableMap result;
        if (block.size == 0) return result;

        std::vector<char> data(block.compressedSize);
        in.readAt(data.data(), block.compressedSize, static_cast<off_t>(block.offset));

        const std::string uncompressed = decompressBinaryBlock(data.data(), data.size(), block.size);

        // Parse prefix-compressed entries with range filtering
        std::istringstream iss(uncompressed, std::ios::binary);
        const uint64_t numEntries = fsser::Serializer::readVarintFromStream(iss);

        std::string prevKey;
        for (uint64_t i = 0; i < numEntries; ++i)
        {
            const uint64_t sharedLen = fsser::Serializer::readVarintFromStream(iss);
            const uint64_t uniqueLen = fsser::Serializer::readVarintFromStream(iss);

            std::string suffix(uniqueLen, '\0');
            if (uniqueLen > 0 && !iss.read(suffix.data(), static_cast<std::streamsize>(uniqueLen))) throw std::runtime_error("Failed to read key suffix");

            // Reconstruct key from prefix compression
            std::string currentKey = prevKey.substr(0, sharedLen) + suffix;

            const uint64_t valueLen = fsser::Serializer::readVarintFromStream(iss);
            std::string value(valueLen, '\0');
            if (valueLen > 0 && !iss.read(value.data(), static_cast<std::streamsize>(valueLen))) throw std::runtime_error("Failed to read value");

            char tombstone;
            if (!iss.read(&tombstone, 1)) throw std::runtime_error("Failed to read tombstone");

            const uint64_t seqNum = fsser::Serializer::readVarintFromStream(iss);

            // Apply range filter (keys are sorted, can early exit)
            if (currentKey < start)
            {
                prevKey = std::move(currentKey);
                continue;
            }
            if (currentKey > end) break; // Early exit for sorted data

            result[currentKey] = {.value = std::move(value), .tombstone = static_cast<bool>(tombstone), .seqNum = seqNum};
            prevKey = result.rbegin()->first; // Use key from result map
        }

        return result;
    }

    // ========================================================================
    // Compression helpers with tuned settings
    // ========================================================================
    // Compress block data using zstd with tuned compression level
    // Level 3 provides good balance between compression ratio and speed
    static std::string compressBinaryBlock(const std::string &data)
    {
        if (data.empty()) return {};

        const size_t compressedSize = ZSTD_compressBound(data.size());
        std::vector<char> compressedBuf(compressedSize);

        // Use compression level 3 for good speed/ratio tradeoff
        // Levels: 1 (fastest) to 22 (best compression)
        constexpr int compressionLevel = 3;
        const size_t outSize = ZSTD_compress(compressedBuf.data(), compressedSize,
                                             data.data(), data.size(), compressionLevel);

        if (ZSTD_isError(outSize))
        {
            throw std::runtime_error(std::string("ZSTD compression failed: ") + ZSTD_getErrorName(outSize));
        }

        return std::string(compressedBuf.data(), compressedBuf.data() + outSize);
    }

    // Decompress block data with validation
    static std::string decompressBinaryBlock(const char *data, size_t len, const size_t originalSize)
    {
        if (len == 0 || originalSize == 0) return {};

        std::string decompressed;
        decompressed.resize(originalSize);

        const size_t ret = ZSTD_decompress(decompressed.data(), originalSize, data, len);

        if (ZSTD_isError(ret))
        {
            throw std::runtime_error(std::string("ZSTD decompression failed: ") + ZSTD_getErrorName(ret));
        }

        // Validate decompressed size matches expected
        if (ret != originalSize)
        {
            throw std::runtime_error("Decompressed size mismatch: expected " +
                                     std::to_string(originalSize) + " got " + std::to_string(ret));
        }

        return decompressed;
    }
};
