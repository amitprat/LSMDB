#pragma once
#include <Header.h>
#include "fs/FileSystemSerializer.h"
#include "sstable/SSTableIO.h"

namespace fsser
{
    // SSTableWriter: encapsulates writing an SSTable file (data blocks, index, bloom, footer)
    class SSTableWriter
    {
    public:
        explicit SSTableWriter(const std::string &path, size_t bufSize = FILE_BUFFER_SIZE) : fm_(path), writer_(fm_, bufSize)
        {
            fm_.openForWrite(false, true);
            fm_.adviseSequential();
        }

        // Write full SSTable from entries and metadata
        void write(const std::vector<SSTableEntry> &entries, const BlockMetadata & /*meta*/)
        {
            // 1) Data blocks
            std::vector<std::pair<std::string, uint64_t>> computed_index;
            computed_index.reserve(entries.size());
            for (const auto &[key, value, tombstone, seqNum]: entries)
            {
                const off_t entry_offset = writer_.position();
                writeSSTableEntry(writer_, key, value, tombstone, seqNum);
                computed_index.emplace_back(key, static_cast<uint64_t>(entry_offset));
            }

            // 2) Index block
            const off_t index_offset = writer_.position();
            Serializer::putVarintToWriter(writer_, computed_index.size());
            for (const auto &[fst, snd]: computed_index)
            {
                Serializer::writeString(writer_, fst);
                Serializer::putVarintToWriter(writer_, snd);
            }
            const off_t index_size = writer_.position() - index_offset;

            // 3) Bloom block (empty for now)
            const off_t bloom_offset = writer_.position();
            const Buffer empty_bloom(0);
            Serializer::writeBlob(writer_, empty_bloom);
            const off_t bloom_size = writer_.position() - bloom_offset;

            // 4) Footer
            Footer f{};
            f.index_offset = static_cast<uint64_t>(index_offset);
            f.index_size = static_cast<uint64_t>(index_size);
            f.bloom_offset = static_cast<uint64_t>(bloom_offset);
            f.bloom_size = static_cast<uint64_t>(bloom_size);
            f.magic = SSTABLE_FOOTER_MAGIC;

            Serializer::writeFixedTo(writer_, f.index_offset);
            Serializer::writeFixedTo(writer_, f.index_size);
            Serializer::writeFixedTo(writer_, f.bloom_offset);
            Serializer::writeFixedTo(writer_, f.bloom_size);
            Serializer::writeFixedTo(writer_, f.magic);

            writer_.flush();
            fm_.flush(storage::FlushMode::FULL_SYNC);
        }

        void flush()
        {
            writer_.flush();
            fm_.flush(FlushMode::DATA_ONLY);
        }

        void close() { flush(); }

    private:
        storage::FileManager fm_;
        FileWriter writer_;
    };

    // SSTableReader: encapsulates reading SSTable metadata and entries
    class SSTableReader
    {
    public:
        explicit SSTableReader(const std::string &path) : fm_(path)
        {
            fm_.openForRead();
        }

        BlockMetadata readMetadata(std::vector<SSTableEntry> &entries)
        {
            size_t footer_sz = sizeof(Footer);
            const size_t fsize = fm_.size();
            if (fsize < footer_sz) throw std::runtime_error("file too small for footer");

            auto footer_offset = static_cast<off_t>(fsize - footer_sz);
            unsigned char footer_stack[sizeof(Footer)];
            fm_.preadInto(footer_stack, footer_sz, footer_offset);

            auto read_u64_from_ptr = [](const byte *p)-> uint64_t {
                uint64_t v;
                std::memcpy(&v, p, sizeof(uint64_t));
                if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
                return v;
            };

            const std::byte *cur = reinterpret_cast<const byte *>(footer_stack);
            uint64_t index_offset = read_u64_from_ptr(cur);
            cur += 8;
            uint64_t index_size = read_u64_from_ptr(cur);
            cur += 8;
            uint64_t bloom_offset = read_u64_from_ptr(cur);
            cur += 8;
            uint64_t bloom_size = read_u64_from_ptr(cur);
            cur += 8;
            uint64_t magic = read_u64_from_ptr(cur);
            cur += 8;

            if (magic != SSTABLE_FOOTER_MAGIC) throw std::runtime_error("bad sstable footer magic");

            // Read the index block
            if (index_size == 0) throw std::runtime_error("empty index in sstable");
            std::vector<std::byte> index_vec;
            index_vec.resize(index_size);
            fm_.preadInto(index_vec.data(), index_size, static_cast<off_t>(index_offset));

            const std::byte *idx_ptr = index_vec.data();
            size_t idx_remaining = index_size;

            uint64_t num_entries = 0;
            size_t consumed = Serializer::decodeVarintFromBuffer(idx_ptr, idx_remaining, num_entries);
            if (consumed == 0) throw std::runtime_error("Failed to read entry count");
            idx_ptr += consumed;
            idx_remaining -= consumed;

            std::vector<std::pair<std::string, uint64_t>> index_entries;
            index_entries.reserve(num_entries);
            for (uint64_t i = 0; i < num_entries; ++i)
            {
                uint64_t key_len = 0;
                consumed = Serializer::decodeVarintFromBuffer(idx_ptr, idx_remaining, key_len);
                if (consumed == 0) throw std::runtime_error("Failed to read key length");
                idx_ptr += consumed;
                idx_remaining -= consumed;

                if (key_len > idx_remaining) throw std::runtime_error("corrupt index: key length too large");
                std::string key(reinterpret_cast<const char *>(idx_ptr), key_len);
                idx_ptr += key_len;
                idx_remaining -= key_len;

                uint64_t offset = 0;
                consumed = Serializer::decodeVarintFromBuffer(idx_ptr, idx_remaining, offset);
                if (consumed == 0) throw std::runtime_error("Failed to read offset");
                idx_ptr += consumed;
                idx_remaining -= consumed;

                index_entries.emplace_back(key, offset);
            }

            BlockMetadata meta;
            if (!index_entries.empty())
            {
                meta.minKey = index_entries.front().first;
                meta.maxKey = index_entries.back().first;
                meta.numEntries = num_entries;
            }
            (void) bloom_offset;
            (void) bloom_size; // not stored in BlockMetadata

            // Read entries using buffer reads guided by index offsets
            for (size_t i = 0; i < index_entries.size(); ++i)
            {
                uint64_t entry_offset = index_entries[i].second;
                uint64_t next_offset = (i + 1 < index_entries.size()) ? index_entries[i + 1].second : index_offset;
                if (next_offset < entry_offset) throw std::runtime_error("corrupt index offsets");
                size_t entry_size = next_offset - entry_offset;
                if (entry_size == 0) continue;

                std::vector<byte> entry_vec;
                entry_vec.resize(entry_size);
                fm_.preadInto(entry_vec.data(), entry_size, static_cast<off_t>(entry_offset));

                const byte *entry_ptr = entry_vec.data();
                size_t entry_remaining = entry_size;

                uint64_t key_len = 0;
                consumed = Serializer::decodeVarintFromBuffer(entry_ptr, entry_remaining, key_len);
                if (consumed == 0) throw std::runtime_error("Failed to decode key length in entry");
                entry_ptr += consumed;
                entry_remaining -= consumed;
                if (key_len > entry_remaining) throw std::runtime_error("corrupt entry: key length too large");
                std::string key(reinterpret_cast<const char *>(entry_ptr), key_len);
                entry_ptr += key_len;
                entry_remaining -= key_len;

                uint64_t val_len = 0;
                consumed = Serializer::decodeVarintFromBuffer(entry_ptr, entry_remaining, val_len);
                if (consumed == 0) throw std::runtime_error("Failed to decode value length in entry");
                entry_ptr += consumed;
                entry_remaining -= consumed;
                if (val_len > entry_remaining) throw std::runtime_error("corrupt entry: value length too large");
                std::string value(reinterpret_cast<const char *>(entry_ptr), val_len);
                entry_ptr += val_len;
                entry_remaining -= val_len;

                if (entry_remaining < 1) throw std::runtime_error("corrupt entry: missing tombstone byte");
                uint8_t tomb = *reinterpret_cast<const uint8_t *>(entry_ptr);
                entry_ptr += 1;
                entry_remaining -= 1;

                if (entry_remaining < sizeof(uint64_t)) throw std::runtime_error("corrupt entry: missing seqNum");
                uint64_t seqNum = 0;
                std::memcpy(&seqNum, entry_ptr, sizeof(uint64_t));
                if constexpr (std::endian::native == std::endian::little) seqNum = std::byteswap(seqNum);

                SSTableEntry e;
                e.key = key;
                e.value = value;
                e.tombstone = (tomb != 0);
                e.seqNum = seqNum;
                entries.push_back(e);
            }

            return meta;
        }

    private:
        storage::FileManager fm_;
    };

    // Backwards-compatible free functions
    inline void writeSSTable(const std::vector<SSTableEntry> &entries, const BlockMetadata &meta, const std::string &path_out)
    {
        SSTableWriter w(path_out);
        w.write(entries, meta);
    }

    inline BlockMetadata readSSTableMetadata(const std::string &path, std::vector<SSTableEntry> &entries)
    {
        SSTableReader r(path);
        return r.readMetadata(entries);
    }
} // namespace fsser
