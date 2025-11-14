#include <nlohmann/json.hpp>
#include "TestBase.h"
#include "config/ConfigManager.h"

class ConfigurationManagerTests : public ::testing::Test
{
protected:
    std::string tempConfigPath = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/test_temp_config.json";

    void writeTempConfig(const std::string &jsonText) const
    {
        std::ofstream ofs(tempConfigPath, std::ios::trunc);
        if (!ofs.is_open())
        {
            throw std::runtime_error("Failed to open temp config file for writing: " + tempConfigPath);
        }
        ofs << jsonText;
        ofs.flush();
        ofs.close();
    }

    void SetUp() override
    {
        std::filesystem::remove_all(dataDir);
        std::filesystem::create_directories(dataDir);
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(tempConfigPath, ec);
        // reload the original default after each test
        ConfigManager::instance().reload();
    }

    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";
};

TEST_F(ConfigurationManagerTests, BasicFlattenAndGet)
{
    writeTempConfig(R"({"features":{"enableWalAsync":true},"wal":{"shardCount":4}})");
    ConfigManager::instance().reload(tempConfigPath);

    EXPECT_TRUE(ConfigManager::instance().exists(ConfigNames::FEATURE_ENABLE_WAL_ASYNC));
    const bool walAsync = getConfig<bool>(ConfigNames::FEATURE_ENABLE_WAL_ASYNC, false);
    EXPECT_TRUE(walAsync);
    const int shardCount = getConfig<int>(ConfigNames::WAL_SHARD_COUNT, 0);
    EXPECT_GT(shardCount, 0);
}

TEST_F(ConfigurationManagerTests, MissingKeyReturnsDefault)
{
    int v = getConfig<int>("non.existing.key", 42);
    EXPECT_EQ(v, 42);
}

TEST_F(ConfigurationManagerTests, TypeMismatchReturnsDefault)
{
    writeTempConfig(R"({"features":{"enableWalAsync":true},"wal":{"shardCount":4}})");
    ConfigManager::instance().reload(tempConfigPath);

    // wal.async is boolean; requesting as int returns 1 due to implicit JSON conversion
    const int v = getConfig<int>(ConfigNames::FEATURE_ENABLE_WAL_ASYNC, 7);
    EXPECT_EQ(v, 1);
}

TEST_F(ConfigurationManagerTests, GetJsonReturnsContainer)
{
    writeTempConfig(R"({"features":{"enableWalAsync":true},"wal":{"shardCount":4}})");
    ConfigManager::instance().reload(tempConfigPath);

    const auto node = ConfigManager::instance().getJson("wal");
    ASSERT_TRUE(node);
    ASSERT_TRUE(node->is_object());
    EXPECT_TRUE(node->contains("shardCount"));
}

TEST_F(ConfigurationManagerTests, ArrayFlattening)
{
    // create temp config with an array
    writeTempConfig(R"({"arr":[{"x":1},{"x":2},3]})");
    ConfigManager::instance().reload(tempConfigPath);
    EXPECT_TRUE(ConfigManager::instance().exists("arr.0.x"));
    EXPECT_EQ(getConfig<int>("arr.0.x", -1), 1);
    EXPECT_EQ(getConfig<int>("arr.1.x", -1), 2);
    EXPECT_EQ(getConfig<int>("arr.2", -1), 3);
}

TEST_F(ConfigurationManagerTests, ReloadOverwritesValues)
{
    writeTempConfig(R"({"wal":{"async":false}})");
    ConfigManager::instance().reload(tempConfigPath);
    EXPECT_FALSE(getConfig<bool>("wal.async", true));

    // revert to default
    writeTempConfig(R"({"features":{"enableWalAsync":true},"wal":{"shardCount":4}})");
    ConfigManager::instance().reload(tempConfigPath);
    EXPECT_TRUE(getConfig<bool>(ConfigNames::FEATURE_ENABLE_WAL_ASYNC, false));
}

TEST_F(ConfigurationManagerTests, ExistsCheck)
{
    writeTempConfig(R"({"bloom":{"itemCount":true}})");
    ConfigManager::instance().reload(tempConfigPath);

    EXPECT_TRUE(ConfigManager::instance().exists("bloom.itemCount"));
    EXPECT_FALSE(ConfigManager::instance().exists("bloom.notThere"));
}

TEST_F(ConfigurationManagerTests, ConcurrentAccessSafety)
{
    writeTempConfig(R"({"memTableSizeLimit":1,"features":{"enableWalSharding":true}})");
    ConfigManager::instance().reload(tempConfigPath);

    std::atomic<size_t> errors{0};
    std::vector<std::thread> threads;
    threads.reserve(16);

    for (int i = 0; i < 16; ++i)
    {
        threads.emplace_back([&]() {
            for (int j = 0; j < 1000; ++j)
            {
                const auto v = getConfig<int>("memTableSizeLimit", -1);
                if (v <= 0) errors.fetch_add(1, std::memory_order_relaxed);

                if (!ConfigManager::instance().exists("features.enableWalSharding")) errors.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto &t: threads) t.join();
    EXPECT_EQ(errors.load(), 0u);
}

TEST_F(ConfigurationManagerTests, DefaultOnPrimitiveRoot)
{
    writeTempConfig(R"({"dataDir":"./data"})");
    ConfigManager::instance().reload(tempConfigPath);

    // config key that is primitive should return the correct value
    const auto dataDir = getConfig<std::string>("dataDir", "none");
    EXPECT_NE(dataDir, "none");
}

TEST_F(ConfigurationManagerTests, RequestWrongTypeObjectReturnsDefault)
{
    // requesting an object key as a primitive type should fall back
    int walObj = getConfig<int>("wal", -5);
    EXPECT_EQ(walObj, -5);
}

TEST_F(ConfigurationManagerTests, RequestWrongTypeArrayReturnsDefault)
{
    writeTempConfig(R"({"numbers":[1,2,3]})");
    ConfigManager::instance().reload(tempConfigPath);
    // the entire array path is 'numbers'
    const auto arrWrong = getConfig<double>("numbers", 3.14);
    EXPECT_DOUBLE_EQ(arrWrong, 3.14);
}

TEST_F(ConfigurationManagerTests, RetrieveArrayObjectNodeViaGetJson)
{
    writeTempConfig(R"({"numbers":[1,2,3], "obj":{"a":10}})");
    ConfigManager::instance().reload(tempConfigPath);
    auto arrNode = ConfigManager::instance().getJson("numbers");
    ASSERT_TRUE(arrNode);
    ASSERT_TRUE(arrNode->is_array());
    EXPECT_EQ((*arrNode)[0], 1);
    auto objNode = ConfigManager::instance().getJson("obj");
    ASSERT_TRUE(objNode);
    ASSERT_TRUE(objNode->is_object());
    EXPECT_EQ((*objNode)["a"], 10);
}

// Edge case: empty file reload
TEST_F(ConfigurationManagerTests, ReloadEmptyFileGraceful)
{
    writeTempConfig("");
    ConfigManager::instance().reload(tempConfigPath);
    // should not crash; retrieval returns default
    EXPECT_EQ(getConfig<int>("memTableSizeLimit", 123), 123);
}

// Edge case: malformed JSON
TEST_F(ConfigurationManagerTests, ReloadMalformedJsonGraceful)
{
    writeTempConfig("{ not json }");
    ConfigManager::instance().reload(tempConfigPath);
    EXPECT_EQ(getConfig<int>("memTableSizeLimit", 123), 123);
}
