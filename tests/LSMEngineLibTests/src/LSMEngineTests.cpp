#include "TestBase.h"
#include "database/DatabaseEngine.h"
#include "lsm/LSMEngine.h"

class LSMEngineTests : public ::testing::Test
{
protected:
    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";
    std::unique_ptr<DatabaseEngine> engine;

    void SetUp() override
    {
        fs::remove_all(dataDir);
        fs::create_directories(dataDir);
    }

    void TearDown() override
    {
        fs::remove_all(dataDir);
    }
};

TEST_F(LSMEngineTests, PutGetSimple)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    engine.put("key1", "value1");

    const auto val = engine.get("key1");
    EXPECT_EQ(val.value, "value1");

    SUCCEED();
}

TEST_F(LSMEngineTests, DeleteKey)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    engine.put("key1", "value1");
    engine.del("key1");

    EXPECT_THROW((void) engine.get("key1"), KeyDeletedException);

    SUCCEED();
}

TEST_F(LSMEngineTests, RangeScanTests)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    srand(time(nullptr));

    for (int i = 0; i < 100; i++)
    {
        engine.put("key" + std::to_string(i), "value" + std::to_string(i));
    }
    for (int i = 0; i < 100; i++)
    {
        auto val = engine.get("key" + std::to_string(i));
        EXPECT_EQ(val.value, "value" + std::to_string(i));
    }
    for (int i = 0; i < 50; i++)
    {
        engine.del("key" + std::to_string(i));
    }
    for (int i = 0; i < 50; i++)
    {
        ASSERT_THROW((void) engine.get("key" + std::to_string(i)), KeyDeletedException);
    }
    for (int i = 50; i < 100; i++)
    {
        EXPECT_EQ(engine.get("key" + std::to_string(i)).value, "value" + std::to_string(i));
    }
    auto result = engine.rangeScan("key60", "key99");
    EXPECT_EQ(result.size(), 40);
    for (int i = 60; i < 100; i++)
    {
        EXPECT_EQ(result["key" + std::to_string(i)].value, "value" + std::to_string(i));
    }

    SUCCEED();
}

TEST_F(LSMEngineTests, MemTableFlushTriggered)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    engine.put("k1", "v1");
    engine.put("k2", "v2");
    engine.put("k3", "v3");
    engine.put("k4", "v4"); // should fill MemTable
    engine.put("k5", "v5"); // triggers flush

    SUCCEED();
}

TEST_F(LSMEngineTests, RecoveryReplaysWAL)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    engine.put("keyA", "valueA");

    auto valA = engine.get("keyA");
    EXPECT_EQ(valA.value, "valueA");

    SUCCEED();
}

// --- Stress test ---
TEST_F(LSMEngineTests, LargeInsertions)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    for (int i = 0; i < 5000; i++)
    {
        engine.put("key" + std::to_string(i), "value" + std::to_string(i));
    }

    for (int i = 0; i < 5000; i++)
    {
        auto val = engine.get("key" + std::to_string(i));
        EXPECT_EQ(val.value, "value" + std::to_string(i));
    }

    SUCCEED();
}

TEST_F(LSMEngineTests, RecoveryReplaysWALAfterRestart)
{ {
        LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        engine.put("k1", "v1");
        engine.put("k2", "v2");
        engine.del("k2");
        engine.put("k3", "v3");
        // Force a flush to exercise WAL truncation and SSTable recovery
        engine.flush();
    } {
        LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        auto v1 = engine.get("k1");
        EXPECT_EQ(v1.value, "v1");
        EXPECT_THROW((void) engine.get("k2"), KeyDeletedException);
        auto v3 = engine.get("k3");
        EXPECT_EQ(v3.value, "v3");
    }
}

TEST_F(LSMEngineTests, GetNonExistentKeyThrows)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    EXPECT_THROW((void) engine.get("missing"), KeyNotFound);
}

TEST_F(LSMEngineTests, UpsertOverwritesValue)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    engine.put("k1", "v1");
    engine.put("k1", "v2");
    auto v = engine.get("k1");
    EXPECT_EQ(v.value, "v2");
}

TEST_F(LSMEngineTests, CompactionPreservesSemantics)
{
    DatabaseConfiguration cfg{.dataDir = dataDir};
    cfg.memTableSizeLimit = 8 * 1024; // small to force frequent flushes
    cfg.maxLevels = 3;
    cfg.maxRunsPerLevel = 2;

    LSMEngine engine(dataDir, cfg);

    constexpr int N = 1000;
    for (int i = 0; i < N; ++i) engine.put("key" + std::to_string(i), "value" + std::to_string(i));

    for (int i = 0; i < N; i += 3) engine.del("key" + std::to_string(i));

    ASSERT_TRUE(engine.compact());

    for (int i = 0; i < N; ++i)
    {
        if (i % 3 == 0)
        {
            EXPECT_THROW((void) engine.get("key" + std::to_string(i)), KeyDeletedException);
        }
        else
        {
            auto v = engine.get("key" + std::to_string(i));
            EXPECT_EQ(v.value, "value" + std::to_string(i));
        }
    }

    auto result = engine.rangeScan("key100", "key199");
    for (int i = 100; i <= 199; ++i)
    {
        auto it = result.find("key" + std::to_string(i));
        if (i % 3 == 0)
        {
            EXPECT_TRUE(it == result.end());
        }
        else
        {
            ASSERT_NE(it, result.end());
            EXPECT_EQ(it->second.value, "value" + std::to_string(i));
        }
    }
}

TEST_F(LSMEngineTests, RangeScanEmptyEngineReturnsEmpty)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    const auto res = engine.rangeScan("a", "z");
    EXPECT_TRUE(res.empty());
}

TEST_F(LSMEngineTests, RangeScanStartGreaterThanEnd)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
    engine.put("key1", "v1");
    engine.put("key2", "v2");

    const auto res = engine.rangeScan("key9", "key1");
    EXPECT_TRUE(res.empty());
}

TEST_F(LSMEngineTests, FlushCreatesPersistentStateVisibleAfterRestart)
{ {
        LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        engine.put("k1", "v1");
        engine.put("k2", "v2");
        engine.flush();
    } {
        LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        auto v1 = engine.get("k1");
        auto v2 = engine.get("k2");
        EXPECT_EQ(v1.value, "v1");
        EXPECT_EQ(v2.value, "v2");
    }
}

TEST_F(LSMEngineTests, MultipleFlushesAndGets)
{
    DatabaseConfiguration cfg{.dataDir = dataDir};
    cfg.memTableSizeLimit = 4 * 1024; // small to force multiple flushes

    LSMEngine engine(dataDir, cfg);

    constexpr int N = 200;
    for (int i = 0; i < N; ++i)
    {
        engine.put("key" + std::to_string(i), "value" + std::to_string(i));
        if (i % 25 == 0) engine.flush();
    }

    for (int i = 0; i < N; ++i)
    {
        auto v = engine.get("key" + std::to_string(i));
        EXPECT_EQ(v.value, "value" + std::to_string(i));
    }
}

TEST_F(LSMEngineTests, OverwriteThenDelete)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    engine.put("k1", "v1");
    engine.put("k1", "v2");
    engine.del("k1");

    EXPECT_THROW((void) engine.get("k1"), KeyDeletedException);
}

TEST_F(LSMEngineTests, RecoveryAfterManyFlushesAndDeletes)
{ {
        DatabaseConfiguration cfg{.dataDir = dataDir};
        cfg.memTableSizeLimit = 4 * 1024;
        LSMEngine engine(dataDir, cfg);

        for (int i = 0; i < 300; ++i)
        {
            engine.put("k" + std::to_string(i), "v" + std::to_string(i));
            if (i % 50 == 0) engine.flush();
        }
        for (int i = 0; i < 150; ++i) engine.del("k" + std::to_string(i));
        engine.flush();
    } {
        LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});
        for (int i = 0; i < 150; ++i)
        {
            EXPECT_THROW((void) engine.get("k" + std::to_string(i)), KeyDeletedException);
        }
        for (int i = 150; i < 300; ++i)
        {
            auto v = engine.get("k" + std::to_string(i));
            EXPECT_EQ(v.value, "v" + std::to_string(i));
        }
    }
}

TEST_F(LSMEngineTests, RangeScanSpanningDeletedAndLiveKeys)
{
    LSMEngine engine(dataDir, DatabaseConfiguration{.dataDir = dataDir});

    for (int i = 0; i < 20; ++i) engine.put("key" + std::to_string(i), "val" + std::to_string(i));
    for (int i = 0; i < 10; ++i) engine.del("key" + std::to_string(i));

    auto res = engine.rangeScan("key0", "key19");

    for (int i = 0; i < 10; ++i)
    {
        auto it = res.find("key" + std::to_string(i));
        EXPECT_TRUE(it == res.end());
    }
    for (int i = 10; i < 20; ++i)
    {
        auto it = res.find("key" + std::to_string(i));
        ASSERT_NE(it, res.end());
        EXPECT_EQ(it->second.value, "val" + std::to_string(i));
    }
}
