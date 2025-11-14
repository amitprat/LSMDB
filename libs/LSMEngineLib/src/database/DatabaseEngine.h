#pragma once
#include <Header.h>
#include "Database.h"
#include "DatabaseConfiguration.h"

// ========== Schema Definition Macros ==========
#define BEGIN_SCHEMA(name) \
    TableSchema name = {#name, {
#define COLUMN(col, type) {#col, #type, false},
#define PRIMARY_KEY(col, type) {#col, #type, true},
#define END_SCHEMA }};

class IDatabaseEngine
{
public:
    virtual ~IDatabaseEngine() = default;

    virtual std::shared_ptr<Database> getOrCreateDatabase(const std::string &databaseName) = 0;

    virtual std::shared_ptr<Database> createDatabase(const std::string &name) = 0;

    virtual std::shared_ptr<Database> getDatabase(const std::string &name) = 0;

    virtual void dropDatabase(const std::string &name) = 0;

    virtual std::vector<std::string> listDatabases() = 0;
};

class DatabaseEngine final : public IDatabaseEngine
{
public:
    explicit DatabaseEngine(const DatabaseConfiguration &config) : databaseConfiguration(config)
    {
        filesystem::create_directories(databaseConfiguration.dataDir);
        this->catalogPath = makePath(databaseConfiguration.dataDir, DB_CATALOG_FILE_NAME);
        loadCatalog();
    }

    std::shared_ptr<Database> getOrCreateDatabase(const std::string &databaseName) override
    {
        try
        {
            return getDatabase(databaseName);
        }
        catch (DatabaseNotFound &)
        {
            return createDatabase(databaseName);
        }
    }

    std::shared_ptr<Database> createDatabase(const std::string &databaseName) override
    {
        WriteLock lock(m_rw);
        if (databases.contains(databaseName)) throw DatabaseAlreadyExists(databaseName);

        LOG(LogLevel::Info, "Creating database: {}", databaseName);

        auto db = std::make_shared<Database>(databaseConfiguration, databaseName);
        databases[databaseName] = db;

        persistCatalog();

        return db;
    }

    void dropDatabase(const std::string &name) override
    {
        WriteLock lock(m_rw);
        databases.erase(name);
        persistCatalog();
    }

    std::shared_ptr<Database> getDatabase(const std::string &databaseName) override
    {
        ReadLock lock(m_rw);
        if (databases.contains(databaseName)) return databases[databaseName];
        throw DatabaseNotFound(databaseName);
    }

    std::vector<std::string> listDatabases() override
    {
        ReadLock lock(m_rw);
        std::vector<std::string> result;
        for (const auto &name: databases | std::views::keys) result.push_back(name);
        return result;
    }

private:
    void loadCatalog()
    {
        std::ifstream file(catalogPath);
        if (!file.good()) return;

        nlohmann::json j;
        file >> j;

        WriteLock lock(m_rw);
        for (auto &name: j["databases"])
        {
            databases[name] = std::make_shared<Database>(databaseConfiguration, name);
        }
    }

    void persistCatalog()
    {
        nlohmann::json j;
        for (const auto &name: databases | std::views::keys) j["databases"].push_back(name);
        std::ofstream f(catalogPath);
        f << j.dump(2);
    }

private:
    // input state
    DatabaseConfiguration databaseConfiguration;
    std::string catalogPath;

    // mutable state
    std::unordered_map<std::string, std::shared_ptr<Database>> databases;

    std::shared_mutex m_rw;
};

class DatabaseEngineFactory
{
public:
    static std::shared_ptr<IDatabaseEngine> create()
    {
        DatabaseConfiguration config{.dataDir = DEFAULT_DATA_DIR};
        const auto dbEngine = std::make_shared<DatabaseEngine>(config);
        return std::static_pointer_cast<IDatabaseEngine>(dbEngine);
    }
};
