#pragma once
#include <Header.h>
#include <zstd.h>

template<typename T> class IBloomFilter
{
public:
    virtual ~IBloomFilter() = default;

    virtual void insert(const T &item) = 0;

    [[nodiscard]] virtual bool possiblyContains(const T &item) const = 0;

    [[nodiscard]] virtual bool possiblyContainsRange(const T &startKey, const T &endKey) const = 0;

    [[nodiscard]] virtual size_t size() const = 0;

    virtual string dumpDebug() const = 0;
};

template<typename T> class BloomFilter final : public IBloomFilter<T>
{
public:
    explicit BloomFilter()
    {
        const uint64_t bloomFilterItemCount = getConfig<uint64_t>(ConfigNames::BLOOM_ITEM_COUNT, BLOOM_FILTER_ITEM_COUNT);
        const double bloomFilterFalsPositiveRate = getConfig<double>(ConfigNames::BLOOM_FALSE_POSITIVE_RATE, BLOOM_FILTER_FALSE_POSITIVE_RATE);
        const size_t bloomFilterMaxMemory = getConfig<size_t>(ConfigNames::BLOOM_MAX_MEMORY_BYTES, BLOOM_FILTER_MAX_MEMORY);

        if (bloomFilterFalsPositiveRate <= 0 || bloomFilterFalsPositiveRate >= 1)
        {
            throw std::invalid_argument("FPR must be between 0 and 1");
        }

        bitsCount_ = static_cast<size_t>(-static_cast<double>(bloomFilterItemCount) * std::log(bloomFilterFalsPositiveRate) / (std::log(2) * std::log(2)));
        if (bitsCount_ / 8 > bloomFilterMaxMemory) bitsCount_ = bloomFilterMaxMemory * 8;

        numHashes_ = static_cast<size_t>(std::round(static_cast<double>(bitsCount_) / static_cast<double>(bloomFilterItemCount) * std::log(2)));
        if (numHashes_ == 0) numHashes_ = 1;

        bits_.resize((bitsCount_ + 7) / 8, 0);

        // measure bloom size
        LSM_COUNTER_ADD_N(MetricId::BloomMemoryBytes, MetricsComponentId::BloomRun, static_cast<int64_t>(bits_.size() / 8));
    }

    explicit BloomFilter(const uint64_t bloomFilterItemCount, const double bloomFilterFalsPositiveRate, const size_t bloomFilterMaxMemory)
    {
        if (bloomFilterFalsPositiveRate <= 0 || bloomFilterFalsPositiveRate >= 1)
        {
            throw std::invalid_argument("FPR must be between 0 and 1");
        }

        bitsCount_ = static_cast<size_t>(-static_cast<double>(bloomFilterItemCount) * std::log(bloomFilterFalsPositiveRate) / (std::log(2) * std::log(2)));
        if (bitsCount_ / 8 > bloomFilterMaxMemory) bitsCount_ = bloomFilterMaxMemory * 8;

        numHashes_ = static_cast<size_t>(std::round(static_cast<double>(bitsCount_) / static_cast<double>(bloomFilterItemCount) * std::log(2)));
        if (numHashes_ == 0) numHashes_ = 1;

        bits_.resize((bitsCount_ + 7) / 8, 0);

        // measure bloom size
        LSM_COUNTER_ADD_N(MetricId::BloomMemoryBytes, MetricsComponentId::BloomRun, static_cast<int64_t>(bits_.size() / 8));
    }

    void insert(const T &item) override
    {
        LSM_COUNTER_ADD(MetricId::BloomInsertCount, MetricsComponentId::BloomRun);

        auto buf = serialize(item);
        uint64_t h[2]; // MurmurHash3_x64_128 generates two 64-bit hash values (h[0] and h[1])
        murmur3_x64_128(buf.data(), buf.size(), 0x12345678, h);
        for (size_t i = 0; i < numHashes_; i++) setBit(nthHash(h[0], h[1], i));
    }

    bool possiblyContains(const T &item) const override
    {
        LSM_COUNTER_ADD(MetricId::BloomProbeCount, MetricsComponentId::BloomRun);

        auto buf = serialize(item);
        uint64_t h[2]; // MurmurHash3_x64_128 generates two 64-bit hash values (h[0] and h[1])
        murmur3_x64_128(buf.data(), buf.size(), 0x12345678, h);
        for (size_t i = 0; i < numHashes_; i++)
        {
            if (!getBit(nthHash(h[0], h[1], i)))
            {
                LSM_COUNTER_ADD(MetricId::BloomProbeNegative, MetricsComponentId::BloomRun);
                return false;
            }
        }
        LSM_COUNTER_ADD(MetricId::BloomProbePositive, MetricsComponentId::BloomRun);

        return true;
    }

    [[nodiscard]] bool possiblyContainsRange(const T &startKey, const T &endKey) const override
    {
        LSM_COUNTER_ADD(MetricId::BloomProbeRangeCount, MetricsComponentId::BloomRun);

        // Simple heuristic: check start, end, and a few sample points in between
        // This works well for string keys without complex parsing logic

        // 1) Check the endpoints
        if (possiblyContains(startKey) || possiblyContains(endKey)) return true;

        // 2) For string keys, sample some points between start and end
        if constexpr (std::is_same_v<T, std::string>)
        {
            // Sample strategy: check some lexicographically interpolated points
            // For a range like ["key00", "key99"], we'll sample a few points
            constexpr int numSamples = 10;

            for (int i = 1; i < numSamples; ++i)
            {
                const float t = static_cast<float>(i) / static_cast<float>(numSamples);
                T midKey = interpolateKey(startKey, endKey, t);
                if (possiblyContains(midKey)) return true;
            }
        }
        else
        {
            // For numeric types, sample some midpoints
            constexpr int numSamples = 10;
            for (int i = 1; i < numSamples; ++i)
            {
                const float t = static_cast<float>(i) / static_cast<float>(numSamples);
                T midKey = interpolateKey(startKey, endKey, t);
                if (possiblyContains(midKey)) return true;
            }
        }

        return false;
    }

    [[nodiscard]] size_t size() const override { return bits_.size(); }

    // Merge another BloomFilter into this one (bitwise OR). Requires identical parameters.
    void merge(const BloomFilter &other)
    {
        LSM_COUNTER_ADD(MetricId::BloomMergeCount, MetricsComponentId::BloomRun);

        if (bitsCount_ != other.bitsCount_) throw std::invalid_argument("BloomFilter::merge: incompatible bit-size");
        if (numHashes_ != other.numHashes_) throw std::invalid_argument("BloomFilter::merge: incompatible hash-count");
        if (bits_.size() != other.bits_.size()) throw std::invalid_argument("BloomFilter::merge: incompatible internal storage size");

        for (size_t i = 0; i < bits_.size(); ++i) bits_[i] |= other.bits_[i];
    }

    // Serializes the Bloom filter to a compressed string, prepending the original size as a header
    [[nodiscard]] std::string serializeToString() const
    {
        const size_t totalSize = sizeof(uint64_t) // bitsCount
                                 + sizeof(uint32_t) // hashCount
                                 + bits_.size(); // bits actual size

        std::string uncompressed;
        uncompressed.resize(totalSize);
        char *ptr = uncompressed.data();

        std::memcpy(ptr, &bitsCount_, sizeof(bitsCount_));
        ptr += sizeof(bitsCount_);

        std::memcpy(ptr, &numHashes_, sizeof(numHashes_));
        ptr += sizeof(numHashes_);

        if (!bits_.empty()) std::memcpy(ptr, bits_.data(), bits_.size());

        // Compress
        const std::string compressed = compressBlock(uncompressed);

        // Write original size as header
        std::string out;
        const uint32_t origSize = static_cast<uint32_t>(uncompressed.size());
        const uint32_t compressedSize = static_cast<uint32_t>(compressed.size());

        out.resize(sizeof(origSize) + sizeof(compressedSize) + compressed.size());
        std::memcpy(out.data(), &origSize, sizeof(origSize));
        std::memcpy(out.data() + sizeof(origSize), &compressedSize, sizeof(compressedSize));
        std::memcpy(out.data() + sizeof(origSize) + sizeof(compressedSize), compressed.data(), compressed.size());

        return out;
    }

    // Deserializes the Bloom filter from a compressed string with the original size header
    void deserializeFromBuffer(const std::string_view buf)
    {
        if (buf.size() < sizeof(uint32_t)) throw std::runtime_error("BloomFilter::deserializeFromBuffer: buffer too small for header");

        uint32_t origSize;
        std::memcpy(&origSize, buf.data(), sizeof(origSize));

        uint32_t compressedSize;
        std::memcpy(&compressedSize, buf.data()+sizeof(origSize), sizeof(compressedSize));

        const char *compressedData = buf.data() + sizeof(origSize) + sizeof(compressedSize);
        const std::string decompressed = decompressBlock(compressedData, compressedSize, origSize);

        constexpr size_t headerSize = sizeof(bitsCount_) + sizeof(numHashes_);
        if (decompressed.size() < headerSize) throw std::runtime_error("BloomFilter::deserializeFromBuffer: decompressed header too small");

        const char *headerPtr = decompressed.data();

        uint64_t bitCount;
        std::memcpy(&bitCount, headerPtr, sizeof(bitCount));
        headerPtr += sizeof(bitCount);

        uint32_t hashCount;
        std::memcpy(&hashCount, headerPtr, sizeof(hashCount));

        bitsCount_ = bitCount;
        numHashes_ = hashCount;

        const size_t numBytes = (bitsCount_ + 7) / 8;

        if (decompressed.size() < headerSize + numBytes) throw std::runtime_error("BloomFilter::deserializeFromBuffer: incomplete bitset data");

        bits_.resize(numBytes);
        if (numBytes > 0) std::memcpy(bits_.data(), decompressed.data() + headerSize, numBytes);
    }

    // Debug: write to a file in human-readable format (optional)
    string dumpDebug() const override
    {
        std::stringstream ss;
        for (const bool bit: bits_) ss << (bit ? '1' : '0');
        return ss.str();
    }

private:
    static inline uint32_t murmur3_32(const uint8_t *key, const size_t len, const uint32_t seed = 42)
    {
        uint32_t h = seed;
        const size_t nBlocks = len / 4;
        const auto blocks = reinterpret_cast<const uint32_t *>(key);
        for (int i = 0; i < nBlocks; i++)
        {
            uint32_t k = blocks[i];
            k *= 0xcc9e2d51;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593;

            h ^= k;
            h = (h << 13) | (h >> 19);
            h = h * 5 + 0xe6546b64;
        }

        // tail
        const uint8_t *tail = key + nBlocks * 4;
        uint32_t k1 = 0;
        switch (len & 3)
        {
            case 3: k1 ^= tail[2] << 16;
            case 2: k1 ^= tail[1] << 8;
            case 1: k1 ^= tail[0];
                k1 *= 0xcc9e2d51;
                k1 = (k1 << 15) | (k1 >> 17);
                k1 *= 0x1b873593;
                h ^= k1;
            default: break;
        }

        // finalization
        h ^= len;
        h ^= (h >> 16);
        h *= 0x85ebca6b;
        h ^= (h >> 13);
        h *= 0xc2b2ae35;
        h ^= (h >> 16);

        return h;
    }

    static inline void murmur3_x64_128(const uint8_t *key, const size_t len, const uint64_t seed, uint64_t out[2])
    {
        constexpr uint64_t c1 = 0x87c37b91114253d5ULL;
        constexpr uint64_t c2 = 0x4cf5ad432745937fULL;

        uint64_t h1 = seed;
        uint64_t h2 = seed;

        const size_t nBlocks = len / 16;
        const uint64_t *blocks = reinterpret_cast<const uint64_t *>(key);
        for (size_t i = 0; i < nBlocks; i++)
        {
            uint64_t k1 = blocks[i * 2 + 0];
            uint64_t k2 = blocks[i * 2 + 1];

            k1 *= c1;
            k1 = (k1 << 31) | (k1 >> 33);
            k1 *= c2;
            h1 ^= k1;
            h1 = (h1 << 27) | (h1 >> 37);
            h1 += h2;
            h1 = h1 * 5 + 0x52dce729;

            k2 *= c2;
            k2 = (k2 << 33) | (k2 >> 31);
            k2 *= c1;
            h2 ^= k2;
            h2 = (h2 << 31) | (h2 >> 33);
            h2 += h1;
            h2 = h2 * 5 + 0x38495ab5;
        }

        // Tail
        const uint8_t *tail = key + nBlocks * 16;
        uint64_t k1 = 0, k2 = 0;
        switch (len & 15)
        {
            case 15: k2 ^= static_cast<uint64_t>(tail[14]) << 48;
            case 14: k2 ^= static_cast<uint64_t>(tail[13]) << 40;
            case 13: k2 ^= static_cast<uint64_t>(tail[12]) << 32;
            case 12: k2 ^= static_cast<uint64_t>(tail[11]) << 24;
            case 11: k2 ^= static_cast<uint64_t>(tail[10]) << 16;
            case 10: k2 ^= static_cast<uint64_t>(tail[9]) << 8;
            case 9: k2 ^= static_cast<uint64_t>(tail[8]);
                k2 *= c2;
                k2 = (k2 << 33) | (k2 >> 31);
                k2 *= c1;
                h2 ^= k2;
            case 8: k1 ^= static_cast<uint64_t>(tail[7]) << 56;
            case 7: k1 ^= static_cast<uint64_t>(tail[6]) << 48;
            case 6: k1 ^= static_cast<uint64_t>(tail[5]) << 40;
            case 5: k1 ^= static_cast<uint64_t>(tail[4]) << 32;
            case 4: k1 ^= static_cast<uint64_t>(tail[3]) << 24;
            case 3: k1 ^= static_cast<uint64_t>(tail[2]) << 16;
            case 2: k1 ^= static_cast<uint64_t>(tail[1]) << 8;
            case 1: k1 ^= static_cast<uint64_t>(tail[0]);
                k1 *= c1;
                k1 = (k1 << 31) | (k1 >> 33);
                k1 *= c2;
                h1 ^= k1;
        }

        // Finalization
        h1 ^= len;
        h2 ^= len;
        h1 += h2;
        h2 += h1;
        h1 ^= (h1 >> 33);
        h1 *= 0xff51afd7ed558ccdULL;
        h1 ^= (h1 >> 33);
        h1 *= 0xc4ceb9fe1a85ec53ULL;
        h1 ^= (h1 >> 33);
        h2 ^= (h2 >> 33);
        h2 *= 0xff51afd7ed558ccdULL;
        h2 ^= (h2 >> 33);
        h2 *= 0xc4ceb9fe1a85ec53ULL;
        h2 ^= (h2 >> 33);
        h1 += h2;
        h2 += h1;

        out[0] = h1;
        out[1] = h2;
    }

private:
    void setBit(const size_t pos) { bits_[pos >> 3] |= (1u << (pos & 7)); }
    [[nodiscard]] bool getBit(const size_t pos) const { return bits_[pos >> 3] & (1u << (pos & 7)); }

    [[nodiscard]] size_t nthHash(const uint64_t h1, const uint64_t h2, const size_t i) const
    {
        return (h1 + i * h2) % bitsCount_;
    }

    // Serialize an object to bytes
    static std::vector<uint8_t> serialize(const T &item)
    {
        if constexpr (std::is_arithmetic_v<T>)
        {
            std::vector<uint8_t> buf(sizeof(T));
            std::memcpy(buf.data(), &item, sizeof(T));
            return buf;
        }
        else if constexpr (std::is_same_v<T, std::string>)
        {
            return std::vector<uint8_t>(item.begin(), item.end());
        }
        else
        {
            // For POD structs
            static_assert(std::is_trivially_copyable_v<T>, "Type must be trivially copyable or std::string");
            std::vector<uint8_t> buf(sizeof(T));
            std::memcpy(buf.data(), &item, sizeof(T));
            return buf;
        }
    }

    // Generic interpolateKey for numeric types
    template<typename U = T> static auto interpolateKey(U a, U b, float t) -> std::enable_if_t<std::is_arithmetic_v<U>, U>
    {
        if (t < 0.f) t = 0.f;
        if (t > 1.f) t = 1.f;
        return static_cast<U>(a + t * (b - a));
    }

    // Specialization for strings
    template<typename U = T> static auto interpolateKey(const U &a, const U &b, float t) -> std::enable_if_t<std::is_same_v<U, std::string>, std::string>
    {
        const size_t len = std::min(a.size(), b.size());
        std::string key(len, '\0');
        for (size_t i = 0; i < len; ++i)
        {
            const auto c1 = static_cast<unsigned char>(a[i]);
            const auto c2 = static_cast<unsigned char>(b[i]);
            key[i] = static_cast<char>(c1 + t * (c2 - c1));
        }
        return key;
    }

private:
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

private:
    uint64_t bitsCount_; // total bits
    uint32_t numHashes_; // number of hash functions
    std::vector<uint8_t> bits_;
};
