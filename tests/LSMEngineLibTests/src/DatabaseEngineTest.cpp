#include "TestBase.h"
#include "database/DatabaseEngine.h"
#include "database/Schema.h"
#include "lsm/LSMEngine.h"

class DatabaseEngineTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        filesystem::remove_all(dataDir);
        filesystem::create_directories(dataDir);
    }

    void TearDown() override
    {
        filesystem::remove_all(dataDir);
    }

    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";
};

TEST_F(DatabaseEngineTest, CreateAndGetDatabase)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    EXPECT_THROW(engine->getDatabase("UserDB1"), DatabaseNotFound);

    const auto db1 = engine->createDatabase("UserDB1");
    EXPECT_NE(db1, nullptr);
    EXPECT_EQ(engine->getDatabase("UserDB1"), db1);

    EXPECT_THROW(engine->getDatabase("UserDB2"), DatabaseNotFound);

    const auto db2 = engine->createDatabase("UserDB2");
    EXPECT_NE(db2, nullptr);
    EXPECT_EQ(engine->getDatabase("UserDB2"), db2);

    auto databases = engine->listDatabases();
    EXPECT_EQ(databases.size(), 2);

    EXPECT_THROW(engine->getDatabase("UserDB3"), DatabaseNotFound);

    SUCCEED();
}

TEST_F(DatabaseEngineTest, CreateDuplicateDatabaseFails)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    engine->createDatabase("UserDB");
    EXPECT_THROW(engine->createDatabase("UserDB"), DatabaseAlreadyExists);

    SUCCEED();
}

TEST_F(DatabaseEngineTest, TableCreateGetOrCreate)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA

    auto tbl1 = db->createTable(User);
    auto tbl2 = db->getOrCreateTable(User); // should return existing
    EXPECT_EQ(tbl1, tbl2);
    EXPECT_EQ(tbl1->getName(), "User");
    EXPECT_THROW(db->createTable(User), TableAlreadyExists);
}

TEST_F(DatabaseEngineTest, PutGetDeleteJsonKey)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
        COLUMN(age, int)
    END_SCHEMA

    auto tbl = db->createTable(User);

    nlohmann::json user1 = {{"id", "u1"}, {"name", "Alice"}, {"age", 30}};
    EXPECT_EQ(tbl->put(user1), Status::OK);
    auto got = tbl->get({{"id", "u1"}});
    ASSERT_TRUE(got.ok());
    EXPECT_EQ(got.value()["name"], "Alice");

    // delete
    EXPECT_EQ(tbl->del({{"id", "u1"}}), Status::OK);
    auto afterDel = tbl->get({{"id", "u1"}});
    EXPECT_FALSE(afterDel.ok());
}

TEST_F(DatabaseEngineTest, PutGetDeleteRawKey)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(Item)
        PRIMARY_KEY(id, string)
        COLUMN(v, string)
    END_SCHEMA
    auto tbl = db->createTable(Item);

    // Disambiguate overloads with explicit member pointers
    auto putJson = static_cast<Status(Table::*)(const nlohmann::json &) const>(&Table::put);
    auto putRaw = static_cast<Status(Table::*)(const Key &, const Value &) const>(&Table::put);
    auto getRaw = static_cast<StatusOr<Value>(Table::*)(const Key &) const>(&Table::get);
    auto delRaw = static_cast<Status(Table::*)(const Key &) const>(&Table::del);

    EXPECT_EQ((tbl.get()->*putRaw)("k1", "{\"v\":\"val1\"}"), Status::OK);
    auto v = (tbl.get()->*getRaw)("k1");
    ASSERT_TRUE(v.ok());
    EXPECT_EQ(v.value(), "{\"v\":\"val1\"}");
    EXPECT_EQ((tbl.get()->*delRaw)("k1"), Status::OK);
    auto v2 = (tbl.get()->*getRaw)("k1");
    EXPECT_FALSE(v2.ok());
}

TEST_F(DatabaseEngineTest, MissingPrimaryKeyFieldThrows)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        PRIMARY_KEY(region, string)
        COLUMN(name, string)
    END_SCHEMA
    auto tbl = db->createTable(User);
    nlohmann::json badRow = {{"id", "u1"}}; // region missing
    EXPECT_THROW((void)tbl->put(badRow), std::runtime_error);
}

TEST_F(DatabaseEngineTest, RangeScanJson)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    const auto tbl = db->createTable(User);
    for (int i = 0; i < 10; ++i)
    {
        nlohmann::json row = {{"id", std::string("u") + std::to_string(i)}, {"name", "n" + std::to_string(i)}};
        ASSERT_EQ(Status::OK, tbl->put(row));
    }
    auto results = tbl->rangeScan({{"id", "u2"}}, {{"id", "u7"}});
    ASSERT_EQ(results.size(), 6u); // u2..u7 inclusive
    EXPECT_EQ(results.front()["id"], "u2");
    EXPECT_EQ(results.back()["id"], "u7");
}

TEST_F(DatabaseEngineTest, RangeScanRaw)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA

    std::shared_ptr<Table> table = db->createTable(User);
    ASSERT_EQ(table->getName(), "User");

    ASSERT_THROW(db->createTable(User), TableAlreadyExists);

    // Insert a JSON record
    nlohmann::json user1 = {
        {"id", "u1"},
        {"region", "us"},
        {"name", "Alice"},
        {"age", 25}
    };
    auto status = table->put(user1);
    ASSERT_EQ(status, Status::OK);

    // Fetch it back
    auto result = table->get({{"id", "u1"}, {"region", "us"}}).value();
    std::cout << "Fetched row: " << result.dump(2) << "\n";

    SUCCEED();
}

TEST_F(DatabaseEngineTest, QueryProjectAndFilter)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
        COLUMN(age, int)
    END_SCHEMA
    auto tbl = db->createTable(User);
    auto putJson = static_cast<Status(Table::*)(const nlohmann::json &) const>(&Table::put);
    (tbl.get()->*putJson)(nlohmann::json{{"id", "u1"}, {"name", "a"}, {"age", 20}});
    (tbl.get()->*putJson)(nlohmann::json{{"id", "u2"}, {"name", "b"}, {"age", 30}});
    (tbl.get()->*putJson)(nlohmann::json{{"id", "u3"}, {"name", "c"}, {"age", 40}});

    Query q;
    q.columns = {"id", "age"};
    q.conditions.push_back({"age", Operator::GT, "25"});
    auto out = tbl->query(q);
    ASSERT_EQ(out.size(), 2u);
    for (auto &row: out)
    {
        EXPECT_TRUE(row.contains("id"));
        EXPECT_TRUE(row.contains("age"));
        EXPECT_FALSE(row.contains("name"));
    }
}

TEST_F(DatabaseEngineTest, FlushAndCompactCalls)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    auto tbl = db->createTable(User);
    auto putRaw = static_cast<Status(Table::*)(const Key &, const Value &) const>(&Table::put);
    for (int i = 0; i < 50; ++i) (tbl.get()->*putRaw)("u" + std::to_string(i), R"({"name":"x"})");
    EXPECT_NO_THROW(tbl->flush());
    EXPECT_NO_THROW(tbl->compact());
}

TEST_F(DatabaseEngineTest, SchemaJsonRoundTrip)
{
    TableSchema s;
    s.name = "Test";
    s.columns = {{"id", "string", true}, {"region", "string", true}, {"age", "int", false}};
    auto j = s.toJson();
    auto s2 = TableSchema::fromJson(j);
    EXPECT_EQ(s2.name, s.name);
    EXPECT_EQ(s2.getPrimaryKeys().size(), 2u);
}

TEST_F(DatabaseEngineTest, EngineCatalogPersistence)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    engine->createDatabase("PersistDB1");
    engine->createDatabase("PersistDB2");
    // new engine instance reading the same dir
    auto engine2 = std::make_unique<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});
    auto names = engine2->listDatabases();
    EXPECT_EQ(names.size(), 2u);
    EXPECT_TRUE(std::find(names.begin(), names.end(), "PersistDB1") != names.end());
}

TEST_F(DatabaseEngineTest, TableCatalogPersistence)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    auto db = engine->createDatabase("PersistDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        PRIMARY_KEY(region, string)
        COLUMN(name, string)
        COLUMN(age, int)
    END_SCHEMA
    auto tbl = db->createTable(User);
    // recreate an engine and db object
    auto engine2 = std::make_unique<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});
    auto db2 = engine2->getDatabase("PersistDB");
    auto tbl2 = db2->getTable("User");
    EXPECT_EQ(tbl2->getSchema().getPrimaryKeys().size(), 2u);
    EXPECT_EQ(tbl2->getSchema().columns.size(), 4u);
}

TEST_F(DatabaseEngineTest, ConcurrentDatabaseCreateGet)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);

    constexpr int N = 10;
    std::vector<std::thread> threads;
    threads.reserve(N);

    for (int i = 0; i < N; ++i)
    {
        threads.emplace_back([&, i] {
            try
            {
                engine->getOrCreateDatabase("CDB" + std::to_string(i % 3));
            }
            catch (DatabaseAlreadyExists &)
            {
            }
        });
    }
    for (auto &t: threads) t.join();
    auto names = engine->listDatabases();
    // At most 3 unique names
    EXPECT_LE(names.size(), 3u);
}

TEST_F(DatabaseEngineTest, TableDeleteAndRecreate)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    auto tbl = db->createTable(User);
    EXPECT_NO_THROW(db->dropTable("User"));
    EXPECT_THROW(db->getTable("User"), TableNotFound);
    // Recreate
    auto tbl2 = db->createTable(User);
    EXPECT_NE(tbl2, nullptr);
}

TEST_F(DatabaseEngineTest, DatabaseDeleteAndRecreate)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    engine->createDatabase("UserDB");
    EXPECT_NO_THROW(engine->dropDatabase("UserDB"));
    EXPECT_THROW(engine->getDatabase("UserDB"), DatabaseNotFound);
    // Recreate
    auto db2 = engine->createDatabase("UserDB");
    EXPECT_NE(db2, nullptr);
}

TEST_F(DatabaseEngineTest, ListTablesAndSchemaValidation)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    BEGIN_SCHEMA(Product)
        PRIMARY_KEY(pid, string)
        COLUMN(price, int)
    END_SCHEMA
    db->createTable(User);
    db->createTable(Product);
    auto tables = db->listTables();
    EXPECT_EQ(tables.size(), 2u);
    auto userSchema = db->getTable("User")->getSchema();
    EXPECT_EQ(userSchema.name, "User");
    EXPECT_EQ(userSchema.getPrimaryKeys().size(), 1u);
}

TEST_F(DatabaseEngineTest, DISABLED_InvalidSchemaDefinition)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    TableSchema s;
    s.name = "BadTable";
    s.columns = {{"id", "string", false}}; // No primary key
    EXPECT_THROW(db->createTable(s), std::invalid_argument);
}

TEST_F(DatabaseEngineTest, ConcurrentTableCreateGet)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    constexpr int N = 10;
    std::vector<std::thread> threads;
    threads.reserve(N);
    for (int i = 0; i < N; ++i)
    {
        threads.emplace_back([&] {
            try
            {
                db->getOrCreateTable(User);
            }
            catch (TableAlreadyExists &)
            {
            }
        });
    }
    for (auto &t: threads) t.join();
    auto tables = db->listTables();
    EXPECT_EQ(tables.size(), 1u);
}

TEST_F(DatabaseEngineTest, PersistenceAfterSimulatedCrash)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir}; {
        auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
        auto db = engine->createDatabase("CrashDB");
        BEGIN_SCHEMA(User)
            PRIMARY_KEY(id, string)
            COLUMN(name, string)
        END_SCHEMA
        auto tbl = db->createTable(User);
        nlohmann::json user = {{"id", "u1"}, {"name", "Alice"}};
        (void) tbl->put(user);
    }
    // Simulate crash by destroying and recreating the engine
    auto engine2 = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db2 = engine2->getDatabase("CrashDB");
    auto tbl2 = db2->getTable("User");
    auto got = tbl2->get({{"id", "u1"}});
    ASSERT_TRUE(got.ok());
    EXPECT_EQ(got.value()["name"], "Alice");
}

TEST_F(DatabaseEngineTest, EdgeCasesEmptyAndLargeKeys)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    auto tbl = db->createTable(User);
    // Empty key
    nlohmann::json emptyKey = {{"id", ""}, {"name", "Empty"}};
    EXPECT_EQ(tbl->put(emptyKey), Status::OK);
    auto got = tbl->get({{"id", ""}});
    EXPECT_TRUE(got.ok());
    // Large key
    std::string largeKey(4096, 'x');
    nlohmann::json largeRow = {{"id", largeKey}, {"name", "Big"}};
    EXPECT_EQ(tbl->put(largeRow), Status::OK);
    auto got2 = tbl->get({{"id", largeKey}});
    EXPECT_TRUE(got2.ok());
}

TEST_F(DatabaseEngineTest, MultiTableMultiDatabaseInteraction)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db1 = engine->createDatabase("DB1");
    auto db2 = engine->createDatabase("DB2");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    BEGIN_SCHEMA(Product)
        PRIMARY_KEY(pid, string)
        COLUMN(price, int)
    END_SCHEMA
    auto userTbl = db1->createTable(User);
    auto prodTbl = db2->createTable(Product);
    nlohmann::json user = {{"id", "u1"}, {"name", "A"}};
    nlohmann::json prod = {{"pid", "p1"}, {"price", 100}};
    (void) userTbl->put(user);
    (void) prodTbl->put(prod);
    EXPECT_TRUE(userTbl->get({{"id", "u1"}}).ok());
    EXPECT_TRUE(prodTbl->get({{"pid", "p1"}}).ok());
}

TEST_F(DatabaseEngineTest, RangeScanEmptyAndFull)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
    END_SCHEMA
    auto tbl = db->createTable(User);
    // No data
    auto empty = tbl->rangeScan({{"id", "a"}}, {{"id", "b"}});
    EXPECT_TRUE(empty.empty());
    // Insert data
    for (int i = 0; i < 5; ++i)
    {
        (void) tbl->put({{"id", std::to_string(i)}, {"name", "n" + std::to_string(i)}});
    }
    auto all = tbl->rangeScan({{"id", "0"}}, {{"id", "4"}});
    EXPECT_EQ(all.size(), 5u);
}

TEST_F(DatabaseEngineTest, QueryNoMatchingRows)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
        COLUMN(age, int)
    END_SCHEMA
    auto tbl = db->createTable(User);
    Query q;
    q.columns = {"id", "age"};
    q.conditions.push_back({"age", Operator::GT, "100"});
    auto out = tbl->query(q);
    EXPECT_TRUE(out.empty());
}

TEST_F(DatabaseEngineTest, DISABLED_InsertWithPartialColumns)
{
    auto databaseConfig = DatabaseConfiguration{.dataDir = dataDir};
    auto engine = std::make_unique<DatabaseEngine>(databaseConfig);
    auto db = engine->createDatabase("UserDB");
    BEGIN_SCHEMA(User)
        PRIMARY_KEY(id, string)
        COLUMN(name, string)
        COLUMN(age, int)
    END_SCHEMA
    auto tbl = db->createTable(User);
    nlohmann::json row = {{"id", "u1"}, {"name", "A"}}; // age missing
    EXPECT_EQ(tbl->put(row), Status::OK);
    auto got = tbl->get({{"id", "u1"}});
    EXPECT_TRUE(got.ok());
    EXPECT_TRUE(got.value().contains("age")); // Should be default/null
}
