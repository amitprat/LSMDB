#include "Server.h"

#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <thrift/concurrency/ThreadFactory.h>
#include <thrift/concurrency/ThreadManager.h>
#include <thrift/protocol/TBinaryProtocol.h>
#include <thrift/server/TThreadPoolServer.h>
#include <thrift/transport/TBufferTransports.h>
#include <thrift/transport/TServerSocket.h>

#include "LSMDBService.h"
#include "lsmdb_types.h"

#include <nlohmann/json.hpp>

#include "database/Database.h"
#include "database/DatabaseConfiguration.h"
#include "database/DatabaseEngine.h"
#include "database/Schema.h"
#include "database/Table.h"
#include "exception/Exceptions.h"
#include "query/parser/MiniQueryParser.h"

using namespace apache::thrift;
using namespace apache::thrift::server;
using namespace apache::thrift::protocol;
using namespace apache::thrift::transport;
using namespace apache::thrift::concurrency;

using json = nlohmann::json;

// Bring Thrift types into scope
using LSMDB::StatusCode;
using LSMDB::ErrorInfo;
using LSMDB::VoidResponse;
using LSMDB::JsonRowResponse;
using LSMDB::RowListResponse;
using LSMDB::ValueResponse;
using LSMDB::ValueListResponse;
using LSMDB::DatabaseResponse;
using LSMDB::DatabaseListResponse;
using LSMDB::TableResponse;
using LSMDB::TableListResponse;
using LSMDB::GetConfigResponse;
using LSMDB::UpdateConfigResponse;
using LSMDB::DatabaseName;
using LSMDB::TableName;
using LSMDB::RowRequest;
using LSMDB::RowKeyRequest;
using LSMDB::RangeScanJsonRequest;
using LSMDB::KeyRequest;
using LSMDB::KeyValueRequest;
using LSMDB::RangeScanKeyRequest;
using LSMDB::QueryRequest;
using LSMDB::TableOpRequest;
// IMPORTANT: do NOT alias LSMDB::TableSchema because it conflicts with engine: TableSchema
using LSMDB::TableInfo;
using LSMDB::DatabaseInfo;
using LSMDB::GetConfigRequest;
using LSMDB::UpdateConfigRequest;
using LSMDB::Value;

namespace
{
    // Map engine Status (from Header.h) to Thrift StatusCode::type
    inline StatusCode::type mapStatusToThrift(Status s)
    {
        switch (s)
        {
            case Status::OK: return StatusCode::OK;
            case Status::KEY_NOT_FOUND: return StatusCode::KEY_NOT_FOUND;
            default: return StatusCode::INTERNAL_ERROR;
        }
    }

    inline void fillError(ErrorInfo &err, StatusCode::type code, const std::string &message, const std::string &details = {})
    {
        err.code = code;
        err.message = message;
        if (!details.empty()) err.details = details;
    }

    inline VoidResponse makeVoidOk()
    {
        VoidResponse resp;
        resp.status = StatusCode::OK;
        return resp;
    }

    inline VoidResponse makeVoidError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        VoidResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline JsonRowResponse makeJsonRowError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        JsonRowResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline RowListResponse makeRowListError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        RowListResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline ValueResponse makeValueError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        ValueResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline ValueListResponse makeValueListError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        ValueListResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline DatabaseResponse makeDatabaseError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        DatabaseResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline DatabaseListResponse makeDatabaseListError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        DatabaseListResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline TableResponse makeTableError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        TableResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline TableListResponse makeTableListError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        TableListResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline GetConfigResponse makeGetConfigError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        GetConfigResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }

    inline UpdateConfigResponse makeUpdateConfigError(StatusCode::type code, const std::string &msg, const std::string &details = {})
    {
        UpdateConfigResponse resp;
        resp.status = code;
        ErrorInfo err;
        fillError(err, code, msg, details);
        resp.error = err;
        return resp;
    }
} // namespace

class LSMDBServiceHandler final : public LSMDB::LSMDBServiceIf
{
public:
    LSMDBServiceHandler() = default;

    // Legacy APIs
    void put_legacy(const std::string &key, const std::string &value) override
    {
        /* ... or delegate to default table ... */
    }

    void get_legacy(std::string &_return, const std::string &key) override
    {
        _return.clear(); /* ... */
    }

    void update_legacy(const std::string &key, const std::string &value) override
    {
        /* ... */
    }

    void remove_legacy(const std::string &key) override
    {
        /* ... */
    }

    void rangescan_legacy(std::map<std::string, std::string> &_return,
                          const std::string &start, const std::string &end) override
    {
        _return.clear();
        // ...delegate if desired...
    }

    void scan_legacy(std::map<std::string, std::string> &_return) override { _return.clear(); }

    void createDatabaseEngine()
    {
        DatabaseConfiguration engineCfg{};
        engineCfg.dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/data/prod";

        std::lock_guard<std::mutex> lock(mutex_);
        this->engine_ = std::make_shared<DatabaseEngine>(engineCfg);
    }

    // Database management
    void createDatabase(DatabaseResponse &_return, const LSMDB::CreateDatabaseRequest &req) override
    {
        const auto db = getOrCreateDatabase(req.name);

        _return.status = StatusCode::OK;
        _return.database = toThriftDatabaseInfo(*db);
    }

    void getDatabase(DatabaseResponse &_return, const DatabaseName &name) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        try
        {
            const auto db = this->engine_->getDatabase(name);
            _return.status = StatusCode::OK;
            _return.database = toThriftDatabaseInfo(*db);
        }
        catch (DatabaseNotFound &)
        {
            _return = makeDatabaseError(StatusCode::DB_NOT_FOUND, "Database not found: " + name);
            return;
        }
    }

    void listDatabases(DatabaseListResponse &_return) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        _return.status = StatusCode::OK;
        _return.databases.clear();
        for (auto &db: engine_->listDatabases())
        {
            DatabaseInfo info;
            info.name = db;
            _return.databases.push_back(info);
        }
    }

    // Table management
    void createTable(TableResponse &_return, const LSMDB::CreateTableRequest &req) override
    {
        auto db = getOrCreateDatabase(req.database);
        try
        {
            auto engineSchema = toEngineSchema(req.schema);
            auto tbl = db->createTable(engineSchema);
            _return.status = StatusCode::OK;
            _return.table = toThriftTableInfo(*tbl);
        }
        catch (TableAlreadyExists &e)
        {
            _return = makeTableError(StatusCode::TABLE_ALREADY_EXISTS, e.what());
        }
        catch (std::exception &e)
        {
            _return = makeTableError(StatusCode::INTERNAL_ERROR, e.what());
        }
    }

    void getOrCreateTable(TableResponse &_return, const LSMDB::CreateTableRequest &req) override
    {
        auto db = getOrCreateDatabase(req.database);
        try
        {
            auto engineSchema = toEngineSchema(req.schema);
            auto tbl = db->getOrCreateTable(engineSchema);
            _return.status = StatusCode::OK;
            _return.table = toThriftTableInfo(*std::static_pointer_cast<Table>(tbl));
        }
        catch (std::exception &e)
        {
            _return = makeTableError(StatusCode::INTERNAL_ERROR, e.what());
        }
    }

    void getTable(TableResponse &_return, const DatabaseName &database, const TableName &table) override
    {
        auto db = getOrCreateDatabase(database);
        try
        {
            auto tbl = db->getTable(table);
            _return.status = StatusCode::OK;
            _return.table = toThriftTableInfo(*tbl);
        }
        catch (TableNotFound &e)
        {
            _return = makeTableError(StatusCode::TABLE_NOT_FOUND, e.what());
        }
        catch (std::exception &e)
        {
            _return = makeTableError(StatusCode::INTERNAL_ERROR, e.what());
        }
    }

    void listTables(TableListResponse &_return, const LSMDB::TableListRequest &req) override
    {
        (void) req;
        _return.status = StatusCode::OK;
        _return.tables.clear();
        // TODO: expose table listing from Database and populate _return.tables
    }

    // Row-oriented CRUD
    void putRow(VoidResponse &_return, const RowRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, /*schemaIfCreate*/ std::nullopt);
        try
        {
            nlohmann::json row = nlohmann::json::parse(req.row);
            const auto st = tbl->put(row);
            _return.status = mapStatusToThrift(st);
        }
        catch (std::exception &e)
        {
            _return = makeVoidError(StatusCode::INVALID_ARGUMENT, e.what());
        }
    }

    void deleteRow(VoidResponse &_return, const RowRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        try
        {
            nlohmann::json row = nlohmann::json::parse(req.row);
            const auto st = tbl->del(row);
            _return.status = mapStatusToThrift(st);
        }
        catch (std::exception &e)
        {
            _return = makeVoidError(StatusCode::INVALID_ARGUMENT, e.what());
        }
    }

    void getRow(JsonRowResponse &_return, const RowKeyRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        try
        {
            nlohmann::json keyObj = nlohmann::json::parse(req.key);
            auto res = tbl->get(keyObj);
            if (res.ok())
            {
                _return.status = StatusCode::OK;
                _return.row = res.value().dump();
            }
            else
            {
                _return = makeJsonRowError(mapStatusToThrift(res.status()), "Key not found");
            }
        }
        catch (std::exception &e)
        {
            _return = makeJsonRowError(StatusCode::INVALID_ARGUMENT, e.what());
        }
    }

    void rangeScanRowsJson(RowListResponse &_return, const RangeScanJsonRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        try
        {
            nlohmann::json startKey = nlohmann::json::parse(req.startKey);
            nlohmann::json endKey = nlohmann::json::parse(req.endKey);
            auto rows = tbl->rangeScan(startKey, endKey);
            _return.status = StatusCode::OK;
            _return.rows.clear();
            for (auto &r: rows)
            {
                _return.rows.push_back(r.dump());
            }
        }
        catch (std::exception &e)
        {
            _return = makeRowListError(StatusCode::INVALID_ARGUMENT, e.what());
        }
    }

    // Key/value CRUD
    void put(VoidResponse &_return, const KeyValueRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        const auto st = tbl->put(req.key, req.value);
        _return.status = mapStatusToThrift(st);
    }

    void del(VoidResponse &_return, const KeyRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        Status st = tbl->del(req.key);
        _return.status = mapStatusToThrift(st);
    }

    void get(ValueResponse &_return, const KeyRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        auto res = tbl->get(req.key);
        if (res.ok())
        {
            _return.status = StatusCode::OK;
            _return.value = res.value();
        }
        else
        {
            _return = makeValueError(mapStatusToThrift(res.status()), "Key not found");
        }
    }

    void rangeScan(ValueListResponse &_return, const RangeScanKeyRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        auto vals = tbl->rangeScan(req.startKey, req.endKey);
        _return.status = StatusCode::OK;
        _return.values = vals;
    }

    // Query
    void queryTable(RowListResponse &_return, const QueryRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        try
        {
            // Construct a MiniQueryParser instance and use its public parse() method
            MiniQueryParser parser;
            Query q = parser.parse(req.query);
            auto rows = tbl->query(q);
            _return.status = StatusCode::OK;
            _return.rows.clear();
            for (auto &r: rows) _return.rows.push_back(r.dump());
        }
        catch (std::exception &e)
        {
            _return = makeRowListError(StatusCode::INVALID_ARGUMENT, e.what());
        }
    }

    // Maintenance
    void flushTable(VoidResponse &_return, const TableOpRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        tbl->flush();
        _return = makeVoidOk();
    }

    void compactTable(VoidResponse &_return, const TableOpRequest &req) override
    {
        auto tbl = getOrCreateTable(req.database, req.table, std::nullopt);
        tbl->compact();
        _return = makeVoidOk();
    }

    // Configuration
    void getDatabaseConfig(GetConfigResponse &_return, const GetConfigRequest &req) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        //auto it = databases_.find(req.database);
        //if (this->engine_->)
        //{
        //    _return = makeGetConfigError(StatusCode::DB_NOT_FOUND, "Database not found:" + req.database);
        //    return;
        // /}

        _return.status = StatusCode::OK;
        // Database does not currently expose its DatabaseConfiguration publicly.
        // For now, return a default/thin configuration placeholder.
        LSMDB::DatabaseConfiguration cfg{};
        cfg.dataDir = ""; // TODO: expose DatabaseConfiguration via a const accessor and populate properly
        _return.config = cfg;
    }

    void updateDatabaseConfig(UpdateConfigResponse &_return, const UpdateConfigRequest &req) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        //auto it = databases_.find(req.database);
        //if (it == databases_.end())
        //{
        //    _return = makeUpdateConfigError(StatusCode::DB_NOT_FOUND, "Database not found:" + req.database);
        //    return;
        //}

        // For now, treat configuration as immutable for an existing Database
        // and just echo back what we were asked to set.
        _return.status = StatusCode::OK;
        _return.config = req.config;
    }

private:
    std::shared_ptr<Database> getOrCreateDatabase(const std::string &name)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto db = this->engine_->getOrCreateDatabase(name);
        return db;
    }

    std::shared_ptr<Table> getOrCreateTable(const std::string &dbName,
                                            const std::string &tableName,
                                            std::optional<::TableSchema> schemaIfCreate)
    {
        auto db = getOrCreateDatabase(dbName);
        try
        {
            return db->getTable(tableName);
        }
        catch (TableNotFound &)
        {
            if (!schemaIfCreate.has_value())
            {
                ::TableSchema engineSchema;
                engineSchema.name = tableName;
                ColumnDef keyCol{"key", "string", true};
                ColumnDef valCol{"value", "string", false};
                engineSchema.columns.push_back(keyCol);
                engineSchema.columns.push_back(valCol);
                return db->createTable(engineSchema);
            }
            return db->createTable(schemaIfCreate.value());
        }
    }

    std::shared_ptr<Table> getOrCreateDefaultTable()
    {
        LSMDB::CreateTableRequest req;
        req.database = "default";
        req.schema.name = "default";
        req.schema.columns.clear();
        LSMDB::ColumnDef keyCol;
        keyCol.name = "key";
        keyCol.type = "string";
        keyCol.primaryKey = true;
        LSMDB::ColumnDef valCol;
        valCol.name = "value";
        valCol.type = "string";
        valCol.primaryKey = false;
        req.schema.columns.push_back(keyCol);
        req.schema.columns.push_back(valCol);

        ::TableSchema engineSchema = toEngineSchema(req.schema);
        return getOrCreateTable(req.database, req.schema.name, engineSchema);
    }

    static ::DatabaseConfiguration toEngineConfig(const LSMDB::DatabaseConfiguration &cfg)
    {
        ::DatabaseConfiguration e{};
        e.dataDir = cfg.dataDir;
        e.maxLevels = static_cast<size_t>(cfg.maxLevels);
        e.maxRunsPerLevel = static_cast<size_t>(cfg.maxRunsPerLevel);
        e.blockSize = static_cast<size_t>(cfg.blockSize);
        e.memTableSizeLimit = static_cast<size_t>(cfg.memTableSizeLimit);
        e.bloomFilterItemCount = static_cast<size_t>(cfg.bloomFilterItemCount);
        e.bloomFilterFalsPositiveRate = cfg.bloomFilterFalsePositiveRate;
        e.bloomFilterMaxMemory = static_cast<size_t>(cfg.bloomFilterMaxMemory);
        e.hotCacheSize = static_cast<size_t>(cfg.hotCacheSize);
        return e;
    }

    static LSMDB::DatabaseConfiguration toThriftConfig(const ::DatabaseConfiguration &cfg)
    {
        LSMDB::DatabaseConfiguration t;
        t.dataDir = cfg.dataDir;
        t.maxLevels = static_cast<int64_t>(cfg.maxLevels);
        t.maxRunsPerLevel = static_cast<int64_t>(cfg.maxRunsPerLevel);
        t.blockSize = static_cast<int64_t>(cfg.blockSize);
        t.memTableSizeLimit = static_cast<int64_t>(cfg.memTableSizeLimit);
        t.bloomFilterItemCount = static_cast<int64_t>(cfg.bloomFilterItemCount);
        t.bloomFilterFalsePositiveRate = cfg.bloomFilterFalsPositiveRate;
        t.bloomFilterMaxMemory = static_cast<int64_t>(cfg.bloomFilterMaxMemory);
        t.hotCacheSize = static_cast<int64_t>(cfg.hotCacheSize);
        return t;
    }

    static ::TableSchema toEngineSchema(const LSMDB::TableSchema &schema)
    {
        ::TableSchema s;
        s.name = schema.name;
        for (const auto &c: schema.columns)
        {
            ColumnDef col;
            col.name = c.name;
            col.type = c.type;
            col.primaryKey = c.primaryKey;
            s.columns.push_back(col);
        }
        return s;
    }

    static TableInfo toThriftTableInfo(const ::Table &tbl)
    {
        TableInfo info;
        info.name = tbl.getName();
        auto engineSchema = tbl.getSchema();
        info.schema.name = engineSchema.name;
        info.schema.columns.clear();
        for (const auto &c: engineSchema.columns)
        {
            LSMDB::ColumnDef tc;
            tc.name = c.name;
            tc.type = c.type;
            tc.primaryKey = c.primaryKey;
            info.schema.columns.push_back(tc);
        }
        return info;
    }

    static LSMDB::DatabaseInfo toThriftDatabaseInfo(const ::Database &db)
    {
        DatabaseInfo info;
        info.name = db.getName();
        return info;
    }

private:
    std::mutex mutex_;
    std::shared_ptr<DatabaseEngine> engine_;
};

int Server::run()
{
    try
    {
        auto handler = std::make_shared<LSMDBServiceHandler>();
        handler->createDatabaseEngine();

        auto processor = std::make_shared<LSMDB::LSMDBServiceProcessor>(handler);

        const auto serverTransport = std::make_shared<TServerSocket>(9090);
        const auto transportFactory = std::make_shared<TBufferedTransportFactory>();
        const auto protocolFactory = std::make_shared<TBinaryProtocolFactory>();

        const int workerThreads = std::max(50, static_cast<int>(std::thread::hardware_concurrency()) * 2);
        const auto threadManager = ThreadManager::newSimpleThreadManager(workerThreads);
        const auto threadFactory = std::make_shared<ThreadFactory>();
        threadManager->threadFactory(threadFactory);
        threadManager->start();

        TThreadPoolServer server(
            processor,
            serverTransport,
            transportFactory,
            protocolFactory,
            threadManager
        );

        std::cout << "========================================" << std::endl;
        std::cout << "LSMDB Thrift Server" << std::endl;
        std::cout << "Port: 9090" << std::endl;
        std::cout << "Worker Threads: " << workerThreads << std::endl;
        std::cout << "========================================" << std::endl;

        server.serve();
    }
    catch (const std::exception &e)
    {
        std::cerr << "[ERROR] Server exception: " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
