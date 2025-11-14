#include "TestBase.h"
#include "bloom/BloomFilter.h"

class BloomFilterTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
    }

    void TearDown() override
    {
    }

    const uint64_t bloomFilterItemCount = 100;
    const double bloomFilterFalsPositiveRate = 0.01;
    const size_t bloomFilterMaxMemory = 1024 * 1024; // 1MB
};

TEST_F(BloomFilterTests, EmptyFilterNoContainment)
{
    const BloomFilter<std::string> bf(bloomFilterItemCount, bloomFilterFalsPositiveRate, bloomFilterMaxMemory); // small filter
    EXPECT_FALSE(bf.possiblyContains("any"));
    EXPECT_FALSE(bf.possiblyContainsRange("a", "z")); // endpoints and midpoint should be empty
}

TEST_F(BloomFilterTests, InsertAndContains)
{
    BloomFilter<std::string> bf(bloomFilterItemCount, bloomFilterFalsPositiveRate, bloomFilterMaxMemory); // small filter

    EXPECT_FALSE(bf.possiblyContains("apple"));
    bf.insert("apple");
    EXPECT_TRUE(bf.possiblyContains("apple"));
    // duplicate insert should not break
    bf.insert("apple");
    EXPECT_TRUE(bf.possiblyContains("apple"));

    EXPECT_FALSE(bf.possiblyContains("banana"));
    bf.insert("banana");
    EXPECT_TRUE(bf.possiblyContains("banana"));
}

TEST_F(BloomFilterTests, SerializeDeserialize)
{
    BloomFilter<std::string> bf(bloomFilterItemCount, bloomFilterFalsPositiveRate, bloomFilterMaxMemory); // small filter

    bf.insert("apple");
    bf.insert("banana");

    EXPECT_TRUE(bf.possiblyContains("apple"));
    EXPECT_TRUE(bf.possiblyContains("banana"));
    EXPECT_FALSE(bf.possiblyContains("cherry"));

    string oldDebugStr = bf.dumpDebug();

    const std::string blob = bf.serializeToString();
    ASSERT_GT(blob.size(), 0u);

    // Write to disk
    {
        std::ofstream ofs("bf_test.dat", std::ios::binary);
        ofs.write(blob.data(), static_cast<std::streamsize>(blob.size()));
    }

    // Read back
    std::string readBlob; {
        std::ifstream ifs("bf_test.dat", std::ios::binary);
        readBlob.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }

    BloomFilter<std::string> bf2(1000, bloomFilterFalsPositiveRate, bloomFilterMaxMemory); // parameters will be overwritten on deserializing
    bf2.deserializeFromBuffer(readBlob);

    string newDebugStr = bf2.dumpDebug();
    ASSERT_EQ(oldDebugStr, newDebugStr);

    EXPECT_TRUE(bf2.possiblyContains("apple"));
    EXPECT_TRUE(bf2.possiblyContains("banana"));
    EXPECT_FALSE(bf2.possiblyContains("cherry"));
}

TEST_F(BloomFilterTests, DeserializeTruncatedThrows)
{
    BloomFilter<std::string> bf1(bloomFilterItemCount, bloomFilterFalsPositiveRate, bloomFilterMaxMemory); // small filter

    bf1.insert("x");
    const std::string blob = bf1.serializeToString();
    // Remove the last 5 bytes to corrupt
    std::string truncated = blob.substr(0, blob.size() > 5 ? blob.size() - 5 : blob.size());

    BloomFilter<std::string> bf2(10, bloomFilterFalsPositiveRate, bloomFilterMaxMemory); // small filter
    EXPECT_THROW(bf2.deserializeFromBuffer(truncated), std::runtime_error);
}

TEST_F(BloomFilterTests, MergeFilters)
{
    BloomFilter<std::string> bf1(1000, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);
    BloomFilter<std::string> bf2(1000, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    bf1.insert("apple");
    bf2.insert("banana");
    bf1.merge(bf2);

    EXPECT_TRUE(bf1.possiblyContains("apple"));
    EXPECT_TRUE(bf1.possiblyContains("banana"));
}

TEST_F(BloomFilterTests, MergeIncompatibleThrows)
{
    BloomFilter<std::string> bfSmall(10, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);
    BloomFilter<std::string> bfLarge(1000, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    bfSmall.insert("a");
    bfLarge.insert("b");
    EXPECT_THROW(bfSmall.merge(bfLarge), std::invalid_argument);
}

TEST_F(BloomFilterTests, DumpDebug)
{
    BloomFilter<int> bf(128, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    bf.insert(42);
    string str1 = bf.dumpDebug();
    string serializedStr = bf.serializeToString();
    BloomFilter<int> bf2(128, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);
    bf2.deserializeFromBuffer(serializedStr);
    string str2 = bf2.dumpDebug();
    ASSERT_EQ(str1, str2);
}

TEST_F(BloomFilterTests, RangeContainsHeuristicSmallRange)
{
    BloomFilter<string> bf(500, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    bf.insert("key10");
    bf.insert("key50");
    bf.insert("key90");

    EXPECT_TRUE(bf.possiblyContainsRange("key00", "key99")); // enumerates all <=100 range
    EXPECT_TRUE(bf.possiblyContainsRange("key49", "key51")); // midpoint / direct key
    EXPECT_TRUE(bf.possiblyContainsRange("key40", "key60")); // includes key50
    EXPECT_FALSE(bf.possiblyContainsRange("zzz", "zzzz"));
}

TEST_F(BloomFilterTests, RangeContainsHeuristicLargeRangeSampling)
{
    BloomFilter<string> bf(2000, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    // Choose a range where sampling points are multiples of 10: range 0..490 with 50 samples => step = 10
    bf.insert("key250");
    EXPECT_TRUE(bf.possiblyContainsRange("key000", "key490"));
    EXPECT_FALSE(bf.possiblyContainsRange("aaa", "bbb")); // unrelated
}

TEST_F(BloomFilterTests, DISABLED_RangeNonNumericFallbackMidpoint)
{
    BloomFilter<string> bf(1000, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    bf.insert("mango");

    // Range without a numeric suffix; midpoint interpolation should eventually hit hashed bits for endpoints or midpoint only if inserted
    EXPECT_TRUE(bf.possiblyContainsRange("m", "z"));
    EXPECT_FALSE(bf.possiblyContainsRange("aaa", "bbb"));
}

TEST_F(BloomFilterTests, IntegerTypeSupport)
{
    BloomFilter<uint64_t> bf(1000, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    for (uint64_t i = 0; i < 100; ++i) bf.insert(i * 10);
    for (uint64_t i = 0; i < 100; ++i)
        EXPECT_TRUE(bf.possiblyContains(i * 10));

    // Check a few not inserted (maybe false positives but unlikely)
    size_t misses = 0;
    for (uint64_t i = 1; i < 100; ++i) if (!bf.possiblyContains(i * 10 + 1)) ++misses; // counting likely true negatives

    EXPECT_GT(misses, 0u); // ensure we had some negatives
}

TEST_F(BloomFilterTests, FalsePositiveRateSanity)
{
    constexpr size_t numItems = 50'000;
    constexpr double targetFPR = 0.01;
    BloomFilter<string> bf(numItems, targetFPR, bloomFilterMaxMemory);

    std::unordered_set<std::string> inserted;
    std::mt19937 rng(42);
    std::uniform_int_distribution<int> dist('a', 'z');
    auto randomString = [&](size_t len) {
        std::string s;
        s.reserve(len);
        for (size_t i = 0; i < len; ++i) s.push_back(static_cast<char>(dist(rng)));
        return s;
    };
    for (size_t i = 0; i < numItems; ++i)
    {
        auto s = randomString(16);
        inserted.insert(s);
        bf.insert(s);
    }

    // no false negatives
    for (const auto &k: inserted)
        EXPECT_TRUE(bf.possiblyContains(k));

    size_t falsePositives = 0;
    constexpr size_t trials = 10'000;
    for (size_t i = 0; i < trials; ++i)
    {
        auto s = randomString(16);
        if (!inserted.contains(s) && bf.possiblyContains(s)) ++falsePositives;
    }
    double actualFPR = static_cast<double>(falsePositives) / static_cast<double>(trials);
    std::cout << "BloomFilter sanity FPR: " << actualFPR << std::endl;

    EXPECT_LE(actualFPR, targetFPR * 3.0);
}

// Stress tests (disabled by default due to runtime)
TEST_F(BloomFilterTests, DISABLED_LargeInsertions)
{
    constexpr size_t numItems = 500'000; // half-million
    BloomFilter<string> bf(numItems, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    std::mt19937 rng(123);
    std::uniform_int_distribution<int> dist('a', 'z');
    for (size_t i = 0; i < numItems; ++i)
    {
        std::string s;
        for (size_t j = 0; j < 16; ++j) s += static_cast<char>(dist(rng));
        bf.insert(s);
    }
    SUCCEED();
}

TEST_F(BloomFilterTests, DISABLED_PerformanceInsertRate)
{
    constexpr size_t numItems = 1'000'00; // 100k
    BloomFilter<string> bf(numItems, bloomFilterFalsPositiveRate, bloomFilterMaxMemory);

    std::mt19937 rng(2025);
    std::uniform_int_distribution<int> dist('a', 'z');
    std::vector<std::string> keys;
    keys.reserve(numItems);
    for (size_t i = 0; i < numItems; ++i)
    {
        std::string s;
        for (size_t j = 0; j < 16; ++j) s += static_cast<char>(dist(rng));
        keys.push_back(std::move(s));
    }

    const auto start = std::chrono::high_resolution_clock::now();
    for (const auto &k: keys) bf.insert(k);
    const auto end = std::chrono::high_resolution_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(end - start).count();
    std::cout << "Inserted " << numItems << " items in " << ms << " ms\n";

    SUCCEED();
}
