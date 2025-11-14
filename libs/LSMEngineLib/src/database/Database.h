#pragma once
#include <Header.h>
#include "DatabaseConfiguration.h"
#include "Schema.h"
#include "Table.h"

class IDatabase
{
public:
    virtual ~IDatabase() = default;

    virtual std::shared_ptr<ITable> getOrCreateTable(const TableSchema &schema) = 0;

    virtual std::shared_ptr<Table> createTable(const TableSchema &schema) = 0;

    virtual void dropTable(const std::string &name) = 0;

    virtual std::shared_ptr<Table> getTable(const std::string &name) = 0;

    virtual std::vector<std::string> listTables() = 0;

    [[nodiscard]] virtual const std::string &getName() const = 0;
};

class Database final : public IDatabase
{
public:
    explicit Database(const DatabaseConfiguration &config,
                      const std::string &databaseName) : databaseDir(makePath(config.dataDir, databaseName)),
                                                         databaseName(databaseName),
                                                         dbConfig(config)
    {
        fs::create_directories(databaseDir);
        metaPath = makePath(databaseDir, TABLE_CATALOG_FILE_NAME);
        loadMetadata();
    }

    std::shared_ptr<ITable> getOrCreateTable(const TableSchema &schema) override
    {
        try
        {
            return getTable(schema.name);
        }
        catch (TableNotFound &)
        {
            return createTable(schema);
        }
    }

    std::shared_ptr<Table> createTable(const TableSchema &schema) override
    {
        WriteLock lock(m_rw);
        if (tables.contains(schema.name)) throw TableAlreadyExists(schema.name);

        LOG(LogLevel::Info, "Creating table: {}", schema.name);

        auto tbl = std::make_shared<Table>(databaseDir, schema.name, schema, dbConfig);
        tables[schema.name] = tbl;

        persistMetadata();

        return tbl;
    }

    void dropTable(const std::string &name) override
    {
        WriteLock lock(m_rw);
        if (!tables.contains(name)) throw TableNotFound(name);
        tables.erase(name);
        persistMetadata();
    }

    std::shared_ptr<Table> getTable(const std::string &name) override
    {
        ReadLock lock(m_rw);
        if (tables.contains(name)) return tables[name];
        throw TableNotFound(name);
    }

    std::vector<std::string> listTables() override
    {
        ReadLock lock(m_rw);
        std::vector<std::string> result;
        for (const auto &name: tables | std::views::keys) result.push_back(name);
        return result;
    }

    [[nodiscard]] const std::string &getName() const override { return databaseName; }

private:
    void loadMetadata()
    {
        std::ifstream file(metaPath);
        if (!file.good()) return;

        json j;
        file >> j;

        WriteLock lock(m_rw);

        for (auto &t: j["tables"])
        {
            TableSchema schema;
            schema.name = t["name"];
            for (auto &c: t["columns"])
            {
                schema.columns.push_back({c["name"], c["type"], c["primaryKey"]});
            }
            tables[schema.name] = std::make_shared<Table>(databaseDir, schema.name, schema, dbConfig);
        }
    }

    void persistMetadata()
    {
        json j;
        for (auto &table: tables | views::values)
        {
            json tjson;
            auto [name, columns] = table->getSchema();
            tjson["name"] = name;
            for (auto &c: columns)
                tjson["columns"].push_back({
                    {"name", c.name},
                    {"type", c.type},
                    {"primaryKey", c.primaryKey}
                });
            j["tables"].push_back(tjson);
        }

        // write to file
        std::ofstream file(metaPath);
        file << j.dump(2);
    }

private:
    // Input params
    std::string databaseDir;
    std::string databaseName;
    std::string metaPath;
    DatabaseConfiguration dbConfig;

    // mutable state
    std::unordered_map<std::string, std::shared_ptr<Table>> tables;

    std::shared_mutex m_rw;
};
