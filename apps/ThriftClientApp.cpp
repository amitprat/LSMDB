#include <Header.h>
#include <thrift/protocol/TBinaryProtocol.h>
#include <thrift/transport/TBufferTransports.h>
#include <thrift/transport/TSocket.h>

#include "LSMDBService.h"
#include "lsmdb_types.h"

using namespace apache::thrift;
using namespace apache::thrift::protocol;
using namespace apache::thrift::transport;

using LSMDB::StatusCode;

static void printUsage()
{
    std::cout
            << "Commands:\n"
            << "  create_db <name>\n"
            << "  list_dbs\n"
            << "  use_db <name>\n"
            << "  create_table <name> <schemaJson>\n"
            << "  list_tables\n"
            << "  use_table <name>\n"
            << "  put_kv <key> <value>\n"
            << "  get_kv <key>\n"
            << "  del_kv <key>\n"
            << "  range_kv <startKey> <endKey>\n"
            << "  exit\n";
}

static void printError(const LSMDB::VoidResponse &resp)
{
    std::cout << "ERROR: status=" << resp.status << " message=";
    if (resp.error.__isset.message) std::cout << resp.error.message;
    std::cout << "\n";
}

template<typename Resp> static void printErrorGeneric(const Resp &resp)
{
    std::cout << "ERROR: status=" << resp.status << " message=";
    if (resp.error.__isset.message) std::cout << resp.error.message;
    std::cout << "\n";
}

int main(int argc, char **argv)
{
    const std::string host = "127.0.0.1";

    try
    {
        constexpr int port = 9090;
        auto socket = std::make_shared<TSocket>(host, port);
        auto transport = std::make_shared<TBufferedTransport>(socket);
        auto protocol = std::make_shared<TBinaryProtocol>(transport);

        LSMDB::LSMDBServiceClient client(protocol);

        transport->open();
        std::cout << "Connected to LSMEngine Thrift server at " << host << ":" << port << "\n";
        printUsage();

        std::string currentDb;
        std::string currentTable;

        std::string line;
        while (true)
        {
            std::cout << "CLIENT[" << (currentDb.empty() ? "-" : currentDb)
                    << "/" << (currentTable.empty() ? "-" : currentTable)
                    << "]> " << std::flush;

            if (!std::getline(std::cin, line)) break;
            if (line.empty()) continue;

            std::istringstream iss(line);
            std::string cmd;
            iss >> cmd;

            if (cmd == "exit" || cmd == "quit")
            {
                break;
            }
            else if (cmd == "create_db")
            {
                std::string name;
                iss >> name;
                if (name.empty())
                {
                    std::cout << "Usage: create_db <name>\n";
                    continue;
                }

                LSMDB::CreateDatabaseRequest req;
                req.name = name;
                // Use the default configuration for now
                LSMDB::DatabaseConfiguration cfg;
                cfg.dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/data/prod"; // TODO: pull from ConfigurationManager
                req.config = cfg;

                LSMDB::DatabaseResponse resp;
                client.createDatabase(resp, req);
                if (resp.status == StatusCode::OK)
                {
                    std::cout << "Database created: " << name << "\n";
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else if (cmd == "list_dbs")
            {
                LSMDB::DatabaseListResponse resp;
                client.listDatabases(resp);
                if (resp.status == StatusCode::OK)
                {
                    if (resp.databases.empty())
                    {
                        std::cout << "<no databases>\n";
                    }
                    else
                    {
                        for (const auto &dbInfo: resp.databases)
                        {
                            std::cout << "- " << dbInfo.name << "\n";
                        }
                    }
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else if (cmd == "use_db")
            {
                std::string name;
                iss >> name;
                if (name.empty())
                {
                    std::cout << "Usage: use_db <name>\n";
                    continue;
                }

                LSMDB::DatabaseResponse resp;
                client.getDatabase(resp, name);
                if (resp.status == StatusCode::OK)
                {
                    currentDb = name;
                    currentTable.clear();
                    std::cout << "Using database: " << name << "\n";
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else if (cmd == "create_table")
            {
                if (currentDb.empty())
                {
                    std::cout << "Select a database first (use_db).\n";
                    continue;
                }

                std::string tableName;
                iss >> tableName;
                std::string schemaJson;
                std::getline(iss, schemaJson);
                if (tableName.empty() || schemaJson.empty())
                {
                    std::cout << "Usage: create_table <name> <schemaJson>\n";
                    continue;
                }
                if (!schemaJson.empty() && schemaJson[0] == ' ') schemaJson.erase(0, 1);

                LSMDB::CreateTableRequest req;
                req.database = currentDb;
                req.schema.name = tableName;
                // For now, assume a client passes a simple JSON schema:
                // you can deserialize and populate columns if needed.
                // Here we just store the name; full schema handling can be added later.

                LSMDB::TableResponse resp;
                client.createTable(resp, req);
                if (resp.status == StatusCode::OK)
                {
                    currentTable = tableName;
                    std::cout << "Table created: " << tableName << "\n";
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else if (cmd == "list_tables")
            {
                if (currentDb.empty())
                {
                    std::cout << "Select a database first (use_db).\n";
                    continue;
                }

                LSMDB::TableListRequest req;
                req.database = currentDb;

                LSMDB::TableListResponse resp;
                client.listTables(resp, req);
                if (resp.status == StatusCode::OK)
                {
                    if (resp.tables.empty())
                    {
                        std::cout << "<no tables>\n";
                    }
                    else
                    {
                        for (const auto &tbl: resp.tables)
                        {
                            std::cout << "- " << tbl.name << "\n";
                        }
                    }
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else if (cmd == "use_table")
            {
                if (currentDb.empty())
                {
                    std::cout << "Select a database first (use_db).\n";
                    continue;
                }

                std::string tableName;
                iss >> tableName;
                if (tableName.empty())
                {
                    std::cout << "Usage: use_table <name>\n";
                    continue;
                }

                LSMDB::TableResponse resp;
                client.getTable(resp, currentDb, tableName);
                if (resp.status == StatusCode::OK)
                {
                    currentTable = tableName;
                    std::cout << "Using table: " << tableName << "\n";
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else if (cmd == "put_kv")
            {
                if (currentDb.empty() || currentTable.empty())
                {
                    std::cout << "Select database and table first (use_db, use_table).\n";
                    continue;
                }

                std::string key, value;
                iss >> key;
                std::getline(iss, value);
                if (key.empty() || value.empty())
                {
                    std::cout << "Usage: put_kv <key> <value>\n";
                    continue;
                }
                if (!value.empty() && value[0] == ' ') value.erase(0, 1);

                LSMDB::KeyValueRequest req;
                req.database = currentDb;
                req.table = currentTable;
                req.key = key;
                req.value = value;

                LSMDB::VoidResponse resp;
                client.put(resp, req);
                if (resp.status == StatusCode::OK)
                {
                    std::cout << "OK\n";
                }
                else
                {
                    printError(resp);
                }
            }
            else if (cmd == "get_kv")
            {
                if (currentDb.empty() || currentTable.empty())
                {
                    std::cout << "Select database and table first (use_db, use_table).\n";
                    continue;
                }

                std::string key;
                iss >> key;
                if (key.empty())
                {
                    std::cout << "Usage: get_kv <key>\n";
                    continue;
                }

                LSMDB::KeyRequest req;
                req.database = currentDb;
                req.table = currentTable;
                req.key = key;

                LSMDB::ValueResponse resp;
                client.get(resp, req);
                if (resp.status == StatusCode::OK)
                {
                    std::cout << resp.value << "\n";
                }
                else if (resp.status == StatusCode::KEY_NOT_FOUND)
                {
                    std::cout << "<KEY NOT FOUND>\n";
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else if (cmd == "del_kv")
            {
                if (currentDb.empty() || currentTable.empty())
                {
                    std::cout << "Select database and table first (use_db, use_table).\n";
                    continue;
                }

                std::string key;
                iss >> key;
                if (key.empty())
                {
                    std::cout << "Usage: del_kv <key>\n";
                    continue;
                }

                LSMDB::KeyRequest req;
                req.database = currentDb;
                req.table = currentTable;
                req.key = key;

                LSMDB::VoidResponse resp;
                client.del(resp, req);
                if (resp.status == StatusCode::OK)
                {
                    std::cout << "OK\n";
                }
                else
                {
                    printError(resp);
                }
            }
            else if (cmd == "range_kv")
            {
                if (currentDb.empty() || currentTable.empty())
                {
                    std::cout << "Select database and table first (use_db, use_table).\n";
                    continue;
                }

                std::string startKey, endKey;
                iss >> startKey >> endKey;
                if (startKey.empty() || endKey.empty())
                {
                    std::cout << "Usage: range_kv <startKey> <endKey>\n";
                    continue;
                }

                LSMDB::RangeScanKeyRequest req;
                req.database = currentDb;
                req.table = currentTable;
                req.startKey = startKey;
                req.endKey = endKey;

                LSMDB::ValueListResponse resp;
                client.rangeScan(resp, req);
                if (resp.status == StatusCode::OK)
                {
                    std::cout << "[";
                    for (std::size_t i = 0; i < resp.values.size(); ++i)
                    {
                        if (i > 0) std::cout << ", ";
                        std::cout << resp.values[i];
                    }
                    std::cout << "]\n";
                }
                else
                {
                    printErrorGeneric(resp);
                }
            }
            else
            {
                std::cout << "Unknown command: " << cmd << "\n";
                printUsage();
            }
        }

        transport->close();
    }
    catch (const std::exception &e)
    {
        std::cerr << "Client error: " << e.what() << "\n";
        return 1;
    }

    return 0;
}
