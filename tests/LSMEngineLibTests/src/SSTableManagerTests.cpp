#include "TestBase.h"
#include "Types.h"
#include "sstable/SSTableManager.h"

namespace fs = std::filesystem;

class SSTableManagerTests : public ::testing::Test
{
protected:
    // Use a repo-local trash directory rather than a hard-coded external path
    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";
    std::unique_ptr<SSTableManager> manager;

    void SetUp() override
    {
        fs::remove_all(dataDir);
        fs::create_directories(dataDir);
        auto database_configuration = DatabaseConfiguration{.dataDir = dataDir};
        manager = std::make_unique<SSTableManager>(dataDir, database_configuration);
    }

    void TearDown() override
    {
        manager.reset();
        fs::remove_all(dataDir);
    }

    static MemTableMap makeMap(std::initializer_list<std::pair<const std::string, std::string>> entries)
    {
        MemTableMap result;
        for (const auto &[key, val]: entries)
        {
            result[key] = ValueType(val, val.empty(), 0);
        }
        return result;
    }
};

TEST_F(SSTableManagerTests, AddAndRetrieveSingleRun)
{
    auto entries = makeMap({
        {"a", "apple"},
        {"b", "banana"},
        {"c", "cherry"}
    });

    manager->addSortedRun(entries);

    EXPECT_EQ(manager->get("a").value, "apple");
    EXPECT_EQ(manager->get("b").value, std::optional<std::string>("banana"));
    EXPECT_EQ(manager->get("c").value, std::optional<std::string>("cherry"));
    EXPECT_THROW(manager->get("x"), KeyNotFound);

    SUCCEED();
}

TEST_F(SSTableManagerTests, AddMultipleRuns_AndCompact)
{
    manager->addSortedRun(makeMap({
        {"a", "alpha"},
        {"b", "beta"}
    }));
    manager->addSortedRun(makeMap({
        {"c", "charlie"},
        {"d", "delta"}
    }));
    manager->addSortedRun(makeMap({
        {"e", "echo"},
        {"f", "foxtrot"}
    }));
    manager->addSortedRun(makeMap({
        {"g", "golf"},
        {"h", "hotel"}
    }));

    // Compaction should run automatically when L0 > 4
    manager->addSortedRun(makeMap({
        {"i", "india"},
        {"j", "juliet"}
    }));

    // All keys must still be retrievable
    EXPECT_EQ(manager->get("a").value, "alpha");
    EXPECT_EQ(manager->get("j").value, "juliet");

    SUCCEED();
}

TEST_F(SSTableManagerTests, RangeScanWithinSingleRun)
{
    manager->addSortedRun(makeMap({
        {"apple", "red"},
        {"banana", "yellow"},
        {"cherry", "dark red"},
        {"date", "brown"}
    }));

    auto result = manager->rangeScan("banana", "date");

    std::vector<std::string> keys;
    for (const auto &key: result | views::keys) keys.push_back(key);

    std::vector<std::string> expected = {"banana", "cherry", "date"};
    EXPECT_EQ(keys, expected);
    EXPECT_EQ(result["banana"].value, "yellow");
    EXPECT_EQ(result["date"].value, "brown");

    SUCCEED();
}

TEST_F(SSTableManagerTests, RangeScanAcrossLevels)
{
    manager->addSortedRun(makeMap({
        {"a", "apple"},
        {"b", "banana"}
    }));
    manager->addSortedRun(makeMap({
        {"c", "cherry"},
        {"d", "date"}
    }));

    // force compaction to move to L1
    manager->compact();

    manager->addSortedRun(makeMap({
        {"e", "egg"},
        {"f", "fig"}
    }));

    auto result = manager->rangeScan("b", "e");

    std::vector<std::string> keys;
    for (const auto &key: result | views::keys) keys.push_back(key);

    const std::vector<std::string> expected = {"b", "c", "d", "e"};
    EXPECT_EQ(keys, expected);

    SUCCEED();
}

TEST_F(SSTableManagerTests, TombstoneDeletesAreRespected)
{
    manager->addSortedRun(makeMap({
        {"a", "alive"},
        {"b", "banana"}
    }));
    manager->addSortedRun(makeMap({
        {"b", ""}, // tombstone for b
        {"c", "cherry"}
    }));

    EXPECT_EQ(manager->get("a"), ValueType("alive", false, 0));
    EXPECT_EQ(manager->get("b"), ValueType("", true, 0)); // deleted
    EXPECT_EQ(manager->get("c"), ValueType("cherry", false, 0));

    SUCCEED();
}

TEST_F(SSTableManagerTests, ReloadAfterDiskPersistence)
{
    // Step 1: write a table and destroy the manager
    {
        SSTableManager mgr(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        mgr.addSortedRun(makeMap({
            {"x", "xray"},
            {"y", "yellow"},
            {"z", "zulu"}
        }));
    }

    // Step 2: recreate manager, ensure files still readable
    const SSTableManager mgr2(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    EXPECT_EQ(mgr2.get("y").value, "yellow");

    SUCCEED();
}

TEST_F(SSTableManagerTests, TestSimpleCompaction)
{
    SSTableManager mgr(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    // Insert multiple small runs to fill L0 and trigger compaction
    for (int i = 0; i < 10; ++i)
    {
        auto entries = makeMap({
            {"key" + std::to_string(i), "val" + std::to_string(i)}
        });
        mgr.addSortedRun(entries); // assume you have a method that writes new L0 SSTable
    }

    mgr.compact();

    // Verify everything compacted properly
    for (int i = 0; i < 10; ++i)
    {
        EXPECT_EQ(mgr.get("key" + std::to_string(i)).value, "val" + std::to_string(i));
    }

    SUCCEED();
}

TEST_F(SSTableManagerTests, TestMultiLevelCompaction)
{
    SSTableManager mgr(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    // Create many small L0 runs to cascade compaction
    for (int r = 0; r < 100; ++r)
    {
        auto entries = makeMap({
            {"k" + std::to_string(r), "v" + std::to_string(r)}
        });
        mgr.addSortedRun(entries);
        mgr.compact();
    }

    // Should have reached L2 or L3
    size_t nonEmptyLevels = 0;
    for (auto &lvl: mgr.getLevels())
    {
        if (!lvl.empty()) ++nonEmptyLevels;
    }
    EXPECT_GE(nonEmptyLevels, 1);

    // Verify values
    for (int r = 0; r < 20; ++r)
    {
        EXPECT_EQ(mgr.get("k" + std::to_string(r)).value, "v" + std::to_string(r));
    }

    SUCCEED();
}

TEST_F(SSTableManagerTests, TestOverwriteAndDeletes)
{
    SSTableManager mgr(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    mgr.addSortedRun(makeMap({
        {"a", "1"},
        {"b", "2"},
        {"c", "3"}
    }));
    mgr.addSortedRun(makeMap({
        {"b", "22"},
        {"c", ""}, // delete
        {"d", "4"}
    }));

    mgr.compact();

    EXPECT_EQ(mgr.get("a").value, "1");
    EXPECT_EQ(mgr.get("b").value, "22");
    EXPECT_EQ(mgr.get("c"), ValueType("", true, 0)); // deleted
    EXPECT_EQ(mgr.get("d").value, "4");

    SUCCEED();
}

TEST_F(SSTableManagerTests, TestRangeScanMultiLevel)
{
    SSTableManager mgr(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    mgr.addSortedRun(makeMap({
        {"a", "1"},
        {"b", "2"},
        {"c", "3"}
    }));
    mgr.addSortedRun(makeMap({
        {"d", "4"},
        {"e", "5"},
        {"f", "6"}
    }));
    mgr.compact();

    auto result = mgr.rangeScan("b", "e");
    std::map<std::string, std::string> expected = {
        {"b", "2"},
        {"c", "3"},
        {"d", "4"},
        {"e", "5"},
    };
    EXPECT_EQ(result.size(), expected.size());
    for (auto &[k, v]: expected)
    {
        EXPECT_EQ(result[k].value, v);
    }

    SUCCEED();
}

TEST_F(SSTableManagerTests, TestPersistenceAfterRestart)
{
    // add entries
    {
        SSTableManager mgr(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        mgr.addSortedRun(makeMap({
            {"x", "1"},
            {"y", "2"}
        }));
        mgr.compact();
    }

    // Reload manager from existing SSTables
    const SSTableManager mgr2(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    EXPECT_EQ(mgr2.get("x").value, "1");
    EXPECT_EQ(mgr2.get("y").value, "2");

    SUCCEED();
}

// New: Overlapping keys across multiple runs, newest wins without explicit compaction
TEST_F(SSTableManagerTests, OverlappingKeysAcrossRuns)
{
    manager->addSortedRun(makeMap({
        {"a", "v1"},
        {"b", "v1"},
        {"c", "v1"}
    }));

    manager->addSortedRun(makeMap({
        {"b", "v2"},
        {"c", "v2"}
    }));

    manager->addSortedRun(makeMap({
        {"c", "v3"}
    }));

    EXPECT_EQ(manager->get("a").value, "v1");
    EXPECT_EQ(manager->get("b").value, "v2");
    EXPECT_EQ(manager->get("c").value, "v3");
}

// New: Range scan should honor tombstones (deleted keys not visible even if present in older runs)
TEST_F(SSTableManagerTests, RangeScanHonorsTombstones)
{
    manager->addSortedRun(makeMap({
        {"a", "1"},
        {"b", "2"},
        {"c", "3"},
        {"d", "4"}
    }));

    // Second run tombstones b and c
    manager->addSortedRun(makeMap({
        {"b", ""},
        {"c", ""}
    }));

    auto result = manager->rangeScan("a", "d");

    std::vector<std::string> keys;
    for (const auto &key: result | views::keys) keys.push_back(key);

    // b and c should still appear in the internal map but be marked tombstone
    EXPECT_EQ(result["a"].value, "1");
    EXPECT_TRUE(result["b"].tombstone);
    EXPECT_TRUE(result["c"].tombstone);
    EXPECT_EQ(result["d"].value, "4");
}

// New: Compact after mixed overwriting and tombstones; a verified result is equivalent to logical last-writer-wins view
TEST_F(SSTableManagerTests, CompactMixedOverwritesAndDeletes)
{
    manager->addSortedRun(makeMap({
        {"k1", "v1"},
        {"k2", "v1"},
        {"k3", "v1"}
    }));

    manager->addSortedRun(makeMap({
        {"k2", "v2"},
        {"k3", ""}, // delete k3
        {"k4", "v2"}
    }));

    manager->addSortedRun(makeMap({
        {"k1", "v3"}, // overwrite k1
        {"k4", ""} // delete k4
    }));

    manager->compact();

    EXPECT_EQ(manager->get("k1").value, "v3");
    EXPECT_EQ(manager->get("k2").value, "v2");
    EXPECT_EQ(manager->get("k3"), ValueType("", true, 0));
    EXPECT_EQ(manager->get("k4"), ValueType("", true, 0));
}

// New: Reload after compaction keeps the latest values and deletions
TEST_F(SSTableManagerTests, ReloadAfterCompactionKeepsState)
{ {
        SSTableManager mgr(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        mgr.addSortedRun(makeMap({{"x", "1"}, {"y", "2"}}));
        mgr.addSortedRun(makeMap({{"y", ""}, {"z", "3"}}));
        mgr.compact();
    }

    const SSTableManager mgr2(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    EXPECT_EQ(mgr2.get("x").value, "1");
    EXPECT_EQ(mgr2.get("y"), ValueType("", true, 0));
    EXPECT_EQ(mgr2.get("z").value, "3");
}

// New: Defensive tests for empty manager
TEST_F(SSTableManagerTests, EmptyManagerBehavesReasonably)
{
    // No runs added; get should throw, and rangeScan should be empty
    EXPECT_THROW(manager->get("any"), KeyNotFound);

    auto res = manager->rangeScan("a", "z");
    EXPECT_TRUE(res.empty());
}

// New: Range scan with start > the end should return empty
TEST_F(SSTableManagerTests, RangeScanWithInvertedBounds)
{
    manager->addSortedRun(makeMap({{"a", "1"}, {"b", "2"}}));
    auto res = manager->rangeScan("z", "a");
    EXPECT_TRUE(res.empty());
}
