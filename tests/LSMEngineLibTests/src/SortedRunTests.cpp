#include "TestBase.h"
#include "sstable/SortedRun.h"

class SortedRunTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        fs::remove_all(TEST_DB_PATH);
        fs::create_directories(TEST_DB_PATH);
    }

    void TearDown() override
    {
        fs::remove_all(TEST_DB_PATH);
    }

    static std::string randomString(size_t len)
    {
        static constexpr char charset[] =
                "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
        static thread_local std::mt19937 rng{std::random_device{}()};
        std::uniform_int_distribution<> dist(0, sizeof(charset) - 2);

        std::string s;
        s.reserve(len);
        for (size_t i = 0; i < len; ++i) s.push_back(charset[dist(rng)]);
        return s;
    }

    constexpr static const char *TEST_DB_PATH = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/trash/sortedrun/";
};

TEST_F(SortedRunTests, BasicWriteGetAndRangeScan)
{
    MemTableMap entries;
    entries["key1"] = {.value = "value1", .tombstone = false, .seqNum = 100};
    entries["key2"] = {.value = "value2", .tombstone = false, .seqNum = 200};
    entries["key3"] = {.value = "value3", .tombstone = false, .seqNum = 300};

    auto sstableIO = std::make_shared<JSONSSTableIO>();
    auto blockCache = std::make_shared<BlockCache<SortedRun::DataBlock>>();

    SortedRun run(TEST_DB_PATH, 0, 1024, sstableIO, blockCache);
    run.write(entries);

    EXPECT_EQ(run.get("key1").value, "value1");
    EXPECT_EQ(run.get("key2").value, "value2");
    EXPECT_EQ(run.get("key3").value, "value3");
    EXPECT_THROW((void) run.get("key4"), KeyNotFound);

    auto range = run.rangeScan("key0", "key400");
    ASSERT_EQ(range.size(), 3);
    EXPECT_EQ(range["key1"].value, "value1");
    EXPECT_EQ(range["key2"].value, "value2");
    EXPECT_EQ(range["key3"].value, "value3");
}

TEST_F(SortedRunTests, GetOutOfRangeThrows)
{
    MemTableMap entries;
    entries["mkey1"] = {.value = "v1", .tombstone = false, .seqNum = 1};
    entries["mkey2"] = {.value = "v2", .tombstone = false, .seqNum = 2};

    auto sstableIO = std::make_shared<JSONSSTableIO>();
    auto blockCache = std::make_shared<BlockCache<SortedRun::DataBlock>>();

    SortedRun run(TEST_DB_PATH, 0, 1024, sstableIO, blockCache);
    run.write(entries);

    // Keys strictly outside min/max should throw KeyNotFound quickly
    EXPECT_THROW((void) run.get("akey"), KeyNotFound); // less than min
    EXPECT_THROW((void) run.get("zkey"), KeyNotFound); // greater than max
}

TEST_F(SortedRunTests, RangeScanDisjointReturnsEmpty)
{
    MemTableMap entries;
    entries["a"] = {.value = "1", .tombstone = false, .seqNum = 1};
    entries["b"] = {.value = "2", .tombstone = false, .seqNum = 2};
    entries["c"] = {.value = "3", .tombstone = false, .seqNum = 3};

    auto sstableIO = std::make_shared<JSONSSTableIO>();
    auto blockCache = std::make_shared<BlockCache<SortedRun::DataBlock>>();

    SortedRun run(TEST_DB_PATH, 0, 1024, sstableIO, blockCache);
    run.write(entries);

    auto res = run.rangeScan("x", "z");
    EXPECT_TRUE(res.empty());
}

TEST_F(SortedRunTests, ReloadExistingSegmentRebuildsIndexAndBloom)
{
    // First, write a run
    MemTableMap entries;
    for (int i = 0; i < 100; ++i)
    {
        const auto key = "k" + std::to_string(i);
        entries[key] = {.value = "val" + std::to_string(i), .tombstone = false, .seqNum = static_cast<uint64_t>(i)};
    }

    auto sstableIO = std::make_shared<JSONSSTableIO>();
    auto blockCache = std::make_shared<BlockCache<SortedRun::DataBlock>>();

    // The first SortedRun will generate a segment file under TEST_DB_PATH
    SortedRun writer(TEST_DB_PATH, 0, 1024, sstableIO, blockCache);
    writer.write(entries);
    const std::string file = writer.file();
    ASSERT_FALSE(file.empty());

    // Now construct a new SortedRun pointing at the same file and call loadExistingSegment
    SortedRun reader(TEST_DB_PATH, file, 0, 1024, sstableIO, blockCache);
    reader.loadExistingSegment();

    // Spot-check a few keys to ensure index/bloom and block cache path work
    EXPECT_EQ(reader.get("k0").value, "val0");
    EXPECT_EQ(reader.get("k50").value, "val50");
    EXPECT_EQ(reader.get("k99").value, "val99");

    // Out-of-range key should still throw
    EXPECT_THROW((void) reader.get("k100"), KeyNotFound);
}

TEST_F(SortedRunTests, ScanReturnsAllKeysInOrder)
{
    MemTableMap entries;
    for (int i = 0; i < 50; ++i)
    {
        const auto key = "k" + std::to_string(i);
        entries[key] = {.value = "v" + std::to_string(i), .tombstone = false, .seqNum = static_cast<uint64_t>(i)};
    }

    auto sstableIO = std::make_shared<JSONSSTableIO>();
    auto blockCache = std::make_shared<BlockCache<SortedRun::DataBlock>>();

    SortedRun run(TEST_DB_PATH, 0, 16, sstableIO, blockCache); // small blockSize to create many blocks
    run.write(entries);

    auto all = run.scan();
    ASSERT_EQ(all.size(), entries.size());

    // Ensure ordering by key
    std::string prevKey;
    for (const auto &kv: all)
    {
        if (!prevKey.empty())
            EXPECT_LE(prevKey, kv.first);
        prevKey = kv.first;
        EXPECT_EQ(kv.second.value, entries.at(kv.first).value);
    }
}

TEST_F(SortedRunTests, RangeScanUsesBlockCache)
{
    MemTableMap entries;
    for (int i = 0; i < 200; ++i)
    {
        const auto key = "k" + std::to_string(i);
        entries[key] = {.value = randomString(64), .tombstone = false, .seqNum = static_cast<uint64_t>(i)};
    }

    auto sstableIO = std::make_shared<JSONSSTableIO>();
    auto blockCache = std::make_shared<BlockCache<SortedRun::DataBlock>>();

    SortedRun run(TEST_DB_PATH, 0, 64, sstableIO, blockCache);
    run.write(entries);

    // First rangeScan will populate the block cache
    auto res1 = run.rangeScan("k10", "k50");
    ASSERT_FALSE(res1.empty());

    // Second rangeScan over overlapping range should hit the cache; we just verify correctness
    auto res2 = run.rangeScan("k20", "k40");
    ASSERT_FALSE(res2.empty());
    for (const auto &kv: res2)
    {
        EXPECT_EQ(kv.second.value, entries.at(kv.first).value);
    }
}
