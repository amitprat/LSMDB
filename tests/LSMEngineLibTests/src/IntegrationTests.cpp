#include <gtest/gtest.h>
#include "TestBase.h"
#include "database/DatabaseConfiguration.h"
#include "database/DatabaseEngine.h"

class IntegrationTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        std::filesystem::remove_all(dataDir);
        std::filesystem::create_directories(dataDir);
    }

    void TearDown() override
    {
        std::filesystem::remove_all(dataDir);
    }

    [[nodiscard]] static std::unique_ptr<DatabaseEngine> createEngine()
    {
        return std::make_unique<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});
    }

    static std::string random_string(size_t n)
    {
        static thread_local std::mt19937_64 rng(std::random_device{}());
        static constexpr char alphanum[] =
                "0123456789"
                "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                "abcdefghijklmnopqrstuvwxyz";
        std::string s;
        s.reserve(n);
        std::uniform_int_distribution<int> dist(0, (int) (sizeof(alphanum) - 2));
        for (size_t i = 0; i < n; ++i) s.push_back(alphanum[dist(rng)]);
        return s;
    }

    static std::vector<std::string> generate_keys(size_t count, const std::string &prefix = "k")
    {
        std::vector<std::string> keys;
        keys.reserve(count);
        for (size_t i = 0; i < count; ++i) keys.push_back(prefix + std::to_string(i));
        return keys;
    }

    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        PRIMARY_KEY(region, string)
        COLUMN(name, string)
        COLUMN(age, int)
    END_SCHEMA

    [[nodiscard]] auto createTable() const
    {
        const auto engine = createEngine();
        const auto db = engine->getOrCreateDatabase("testdb1");
        return db->getOrCreateTable(User);
    }

    nlohmann::json user1 = {{"id", "u1"}, {"region", "us"}, {"name", "Alice"}, {"age", 25}};
    nlohmann::json user2 = {{"id", "u2"}, {"region", "ca"}, {"name", "Sol"}, {"age", 27}};
    nlohmann::json user3 = {{"id", "u3"}, {"region", "in"}, {"name", "John"}, {"age", 30}};

    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";
    static constexpr size_t SMALL_NUM_KEYS = 1000;
    static constexpr size_t MEDIUM_NUM_KEYS = 50'000;
    static constexpr size_t LARGE_NUM_KEYS = 250'000;
    static constexpr size_t NUM_WRITERS = 8;
    static constexpr size_t NUM_READERS = 8;
    static constexpr bool ENABLE_LONG_RUNNING_STRESS = false;
};

// -------------------- Functional tests --------------------
TEST_F(IntegrationTests, PutGetBasic)
{
    const auto table = createTable();
    ASSERT_EQ(table->put(user1), Status::OK);
    ASSERT_EQ(table->put(user2), Status::OK);
    ASSERT_EQ(table->put(user3), Status::OK);

    auto v1 = table->get(user1).value();
    EXPECT_EQ(v1["name"], "Alice");

    auto v2 = table->get(user2).value();
    EXPECT_EQ(v2["name"], "Sol");

    auto v3 = table->get(user3).value();
    EXPECT_EQ(v3["name"], "John");
}

// New: Verify that Get on non-existent key returns KEY_NOT_FOUND
TEST_F(IntegrationTests, GetMissingKey)
{
    const auto table = createTable();

    auto res = table->get(user1);
    EXPECT_FALSE(res.ok());
    EXPECT_EQ(res.status(), Status::KEY_NOT_FOUND);
}

TEST_F(IntegrationTests, DeleteTombstone)
{
    const auto table = createTable();

    ASSERT_EQ(table->put(user1), Status::OK);
    ASSERT_EQ(table->del(user1), Status::OK);

    auto v = table->get(user1);
    EXPECT_FALSE(v.ok()) << "Deleted key should not be found";
    EXPECT_EQ(v.status(), Status::KEY_NOT_FOUND);
}

TEST_F(IntegrationTests, OverwriteKey)
{
    const auto table = createTable();
    auto user = user1;

    user["name"] = "OldName";
    ASSERT_EQ(table->put(user), Status::OK);

    user["name"] = "NewName";
    ASSERT_EQ(table->put(user), Status::OK);

    auto v = table->get(user).value();
    EXPECT_EQ(v["name"], "NewName");
}

// New: Batch inserts and verifies all keys via point lookups
TEST_F(IntegrationTests, BulkInsertsAndGets)
{
    const auto table = createTable();
    const auto keys = generate_keys(SMALL_NUM_KEYS, "user_");

    for (const auto &k: keys)
    {
        nlohmann::json rec = {{"id", k}, {"region", "us"}, {"name", k}, {"age", 42}};
        ASSERT_EQ(table->put(rec), Status::OK);
    }

    for (const auto &k: keys)
    {
        nlohmann::json keyJson = {{"id", k}, {"region", "us"}};
        auto v = table->get(keyJson);
        ASSERT_TRUE(v.ok());
        EXPECT_EQ(v.value()["name"], k);
    }
}

TEST_F(IntegrationTests, RangeScan)
{
    const auto table = createTable();

    for (int i = 0; i < 10; ++i)
    {
        auto status = table->put({{"id", "u" + std::to_string(i)}, {"region", "us"}, {"name", "n" + std::to_string(i)}, {"age", 20 + i}});
        ASSERT_EQ(status, Status::OK);
    }

    const auto res = table->rangeScan({{"id", "u2"}, {"region", "us"}}, {{"id", "u6"}, {"region", "us"}});
    ASSERT_GT(res.size(), 0);
}

// New: RangeScan over an empty table must return an empty result
TEST_F(IntegrationTests, RangeScanOnEmptyTable)
{
    const auto table = createTable();
    const auto res = table->rangeScan({{"id", "u1"}, {"region", "us"}}, {{"id", "u9"}, {"region", "us"}});
    EXPECT_TRUE(res.empty());
}

// -------------------- Durability / Restart --------------------
TEST_F(IntegrationTests, RestartRecoverAllData)
{ {
        const auto table = createTable();
        for (int i = 0; i < 50; ++i)
        {
            auto status = table->put({{"id", "u" + std::to_string(i)}, {"region", "us"}, {"name", "N" + std::to_string(i)}, {"age", 20 + i}});
            ASSERT_EQ(status, Status::OK);
        }
    } // engine closed by scope

    const auto table2 = createTable();
    for (int i = 0; i < 50; ++i)
    {
        auto v = table2->get({{"id", "u" + std::to_string(i)}, {"region", "us"}});
        ASSERT_TRUE(v.ok());
        EXPECT_EQ(v.value()["name"], "N" + std::to_string(i));
    }
}

// New: Restart with compaction in between
TEST_F(IntegrationTests, RestartAfterCompaction)
{ {
        const auto table = createTable();
        for (int i = 0; i < 100; ++i)
        {
            auto status = table->put({{"id", "u" + std::to_string(i)}, {"region", "us"}, {"name", "N" + std::to_string(i)}, {"age", 20 + i}});
            ASSERT_EQ(status, Status::OK);
            if (i % 10 == 0) table->flush();
        }
        table->compact();
    }

    const auto table2 = createTable();
    for (int i = 0; i < 100; ++i)
    {
        auto v = table2->get({{"id", "u" + std::to_string(i)}, {"region", "us"}});
        ASSERT_TRUE(v.ok());
        EXPECT_EQ(v.value()["name"], "N" + std::to_string(i));
    }
}

// -------------------- Compaction --------------------
TEST_F(IntegrationTests, CompactionPreservesLatest)
{
    const auto table = createTable();

    for (int i = 0; i < 20; ++i)
    {
        auto rec = user1;
        rec["name"] = "ver" + std::to_string(i);
        auto status = table->put(rec);
        ASSERT_EQ(status, Status::OK);
        table->flush();
    }

    table->compact();

    auto v = table->get(user1).value();
    EXPECT_EQ(v["name"], "ver19");
}

// New: Compaction should drop tombstone keys
TEST_F(IntegrationTests, CompactionDropsDeletedKeys)
{
    const auto table = createTable();

    // Insert and delete several keys, then compact
    for (int i = 0; i < 20; ++i)
    {
        nlohmann::json rec = {{"id", "d" + std::to_string(i)}, {"region", "us"}, {"name", "del"}, {"age", 1}};
        ASSERT_EQ(table->put(rec), Status::OK);
    }
    for (int i = 0; i < 20; ++i)
    {
        nlohmann::json keyJson = {{"id", "d" + std::to_string(i)}, {"region", "us"}};
        ASSERT_EQ(table->del(keyJson), Status::OK);
    }

    table->flush();
    table->compact();

    for (int i = 0; i < 20; ++i)
    {
        nlohmann::json keyJson = {{"id", "d" + std::to_string(i)}, {"region", "us"}};
        auto v = table->get(keyJson);
        EXPECT_FALSE(v.ok());
        EXPECT_EQ(v.status(), Status::KEY_NOT_FOUND);
    }
}

// -------------------- Concurrency --------------------
TEST_F(IntegrationTests, ConcurrentReadersWriters)
{
    const auto table = createTable();
    std::atomic<bool> stop{false};

    std::vector<std::thread> readers;
    for (size_t i = 0; i < NUM_READERS; ++i)
    {
        readers.emplace_back([&]() {
            while (!stop)
            {
                auto v = table->get(user1);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }

    std::vector<std::thread> writers;
    for (size_t w = 0; w < NUM_WRITERS; ++w)
    {
        writers.emplace_back([&, w]() {
            for (int i = 0; i < 100; ++i)
            {
                auto rec = user1;
                rec["name"] = "writer" + std::to_string(w) + "_" + std::to_string(i);
                auto status = table->put(rec);
                ASSERT_EQ(status, Status::OK);
            }
        });
    }

    for (auto &t: writers) t.join();
    stop = true;
    for (auto &t: readers) t.join();

    SUCCEED();
}

// New: Concurrent range scans with ongoing writes and occasional compaction
TEST_F(IntegrationTests, ConcurrentRangeScanAndCompaction)
{
    const auto table = createTable();
    std::atomic<bool> stop{false};

    // Writer thread doing continuous upserts
    std::thread writer([&]() {
        for (int round = 0; round < 50; ++round)
        {
            for (int i = 0; i < 100; ++i)
            {
                nlohmann::json rec = {{"id", "u" + std::to_string(i)}, {"region", "us"}, {"name", "round" + std::to_string(round)}, {"age", round}};
                auto status = table->put(rec);
                ASSERT_EQ(status, Status::OK);
            }
            table->flush();
            if (round % 10 == 0) table->compact();
        }
        stop = true;
    });

    // Reader doing range scans
    std::thread reader([&]() {
        while (!stop)
        {
            auto res = table->rangeScan({{"id", "u0"}, {"region", "us"}}, {{"id", "u99"}, {"region", "us"}});
            // Just ensure we never crash and results are self-consistent
            for (const auto &r: res)
            {
                ASSERT_TRUE(r.contains("id"));
                ASSERT_TRUE(r.contains("region"));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    writer.join();
    reader.join();

    SUCCEED();
}

// -------------------- Large Data --------------------
TEST_F(IntegrationTests, LargeDataInserts)
{
    const auto table = createTable();
    std::string large1(1024, 'X');
    std::string large2(2048, 'Y');

    nlohmann::json r1 = {{"id", "1"}, {"region", "us"}, {"payload", large1}};
    nlohmann::json r2 = {{"id", "2"}, {"region", "us"}, {"payload", large2}};

    ASSERT_EQ(table->put(r1), Status::OK);
    ASSERT_EQ(table->put(r2), Status::OK);

    auto v = table->get({{"id", "2"}, {"region", "us"}}).value();
    EXPECT_EQ(v["payload"].get<std::string>().size(), 2048);
}

// -------------------- Query Tests --------------------
TEST_F(IntegrationTests, BasicQueryTest)
{
    const auto table = createTable();
    ASSERT_EQ(table->put(user1), Status::OK);
    ASSERT_EQ(table->put(user2), Status::OK);
    ASSERT_EQ(table->put(user3), Status::OK);

    const Query query{.table = table->getName(), .columns = {"id", "age"}, .conditions = {Condition{.field = "age", .op = Operator::GTE, .value = "30"}}};
    const auto result = table->query(query);
    for (auto &r: result)
    {
        std::cout << r.dump(2) << "\n";
    }

    SUCCEED();
}

// New: Query with no matching rows should return an empty result
TEST_F(IntegrationTests, QueryNoMatch)
{
    const auto table = createTable();
    ASSERT_EQ(table->put(user1), Status::OK);
    ASSERT_EQ(table->put(user2), Status::OK);

    const Query query{
        .table = table->getName(),
        .columns = {"id", "age"},
        .conditions = {Condition{.field = "age", .op = Operator::GT, .value = "1000"}}
    };

    const auto result = table->query(query);
    EXPECT_TRUE(result.empty());
}
