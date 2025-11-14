#pragma once
#include <Header.h>
#include "database/Database.h"
#include "database/DatabaseEngine.h"
#include "database/Table.h"

class DatabaseEngineCLI
{
public:
    explicit DatabaseEngineCLI(const std::shared_ptr<IDatabaseEngine> &engine) : dbEngine(engine)
    {
    }

    void run()
    {
        std::string line;
        while (true)
        {
            std::cout << "DB> ";
            if (!std::getline(std::cin, line)) break;
            if (line.empty()) continue;

            std::istringstream iss(line);
            std::string cmd;
            iss >> cmd;

            if (cmd == "exit" || cmd == "quit") break;
            else if (cmd == "create_db") handleCreateDB(iss);
            else if (cmd == "create_table") handleCreateTable(iss);
            else if (cmd == "use_db") handleUseDB(iss);
            else if (cmd == "put") handlePut(iss);
            else if (cmd == "get") handleGet(iss);
            else if (cmd == "del") handleDel(iss);
            else if (cmd == "range") handleRange(iss);
            else std::cout << "Unknown command: " << cmd << "\n";
        }
    }

    void handleCreateDB(std::istringstream &iss) const
    {
        std::string dbName;
        iss >> dbName;
        if (dbName.empty())
        {
            std::cout << "Usage: create_db <dbName>\n";
            return;
        }

        const auto db = dbEngine->getOrCreateDatabase(dbName);
        std::cout << "Database created: " << db->getName() << "\n";
    }

    void handleUseDB(std::istringstream &iss)
    {
        std::string dbName;
        iss >> dbName;
        if (dbName.empty())
        {
            std::cout << "Usage: use_db <dbName>\n";
            return;
        }

        currentDB = dbEngine->getDatabase(dbName);
        if (!currentDB) std::cout << "Database not found: " << dbName << "\n";
        else std::cout << "Using database: " << dbName << "\n";
    }

    void handleCreateTable(std::istringstream &iss)
    {
        if (!currentDB)
        {
            std::cout << "Select a database first.\n";
            return;
        }

        std::string schemaJson;
        std::getline(iss, schemaJson);

        if (schemaJson.empty())
        {
            std::cout << "Usage: create_table <tableName> <schemaJSON>\n";
            return;
        }

        const TableSchema schema = TableSchema::fromJson(json::parse(schemaJson));
        currentTable = currentDB->getOrCreateTable(schema);

        std::cout << "Table created: " << currentTable->getName() << "\n";
    }

    void handlePut(std::istringstream &iss) const
    {
        if (!currentTable)
        {
            std::cout << "Select a table first.\n";
            return;
        }

        std::string rowJson;
        std::getline(iss, rowJson);
        if (rowJson.empty())
        {
            std::cout << "Usage: put <rowJSON>\n";
            return;
        }

        const json row = json::parse(rowJson);
        const auto status = currentTable->put(row);
        assert(status == Status::OK);

        std::cout << "Row inserted: " << row.dump() << "\n";
    }

    void handleGet(std::istringstream &iss) const
    {
        if (!currentTable)
        {
            std::cout << "Select a table first.\n";
            return;
        }

        std::string keyJson;
        std::getline(iss, keyJson);
        if (keyJson.empty())
        {
            std::cout << "Usage: get <keyJSON>\n";
            return;
        }

        const json keyObj = json::parse(keyJson);
        auto statusOrRow = currentTable->get(keyObj);
        const json &row = statusOrRow.value();

        if (row.empty()) std::cout << "Row not found\n";
        else std::cout << row.dump(4) << "\n";
    }

    void handleDel(std::istringstream &iss) const
    {
        if (!currentTable)
        {
            std::cout << "Select a table first.\n";
            return;
        }

        std::string keyJson;
        std::getline(iss, keyJson);
        if (keyJson.empty())
        {
            std::cout << "Usage: del <keyJSON>\n";
            return;
        }

        const json keyObj = json::parse(keyJson);
        const auto statusOrRow = currentTable->get(keyObj);
        if (statusOrRow.status() == Status::KEY_NOT_FOUND)
        {
            std::cout << "Row not found\n";
        }
        else
        {
            assert(statusOrRow.ok());
            const auto status = currentTable->del(keyObj);
            assert(status == Status::OK);

            std::cout << "Row deleted: " << keyObj.dump() << "\n";
        }
    }

    void handleRange(std::istringstream &iss) const
    {
        if (!currentTable)
        {
            std::cout << "Select a table first.\n";
            return;
        }

        std::string startJson, endJson;
        iss >> startJson >> endJson;

        if (startJson.empty() || endJson.empty())
        {
            std::cout << "Usage: range <startKeyJSON> <endKeyJSON>\n";
            return;
        }

        const json startObj = json::parse(startJson);
        const json endObj = json::parse(endJson);

        const auto result = currentTable->rangeScan(startObj, endObj);
        if (result.empty()) std::cout << "No rows in range\n";
        else
        {
            json out = json::array();
            for (auto &r: result) out.push_back(r);
            std::cout << out.dump(4) << "\n";
        }
    }

private:
    std::shared_ptr<IDatabaseEngine> dbEngine;
    std::shared_ptr<IDatabase> currentDB;
    std::shared_ptr<ITable> currentTable;
};
