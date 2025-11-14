#include "LSMHttpServer/LSMHttpServer.h"
#include "Header.h" // for Status, StatusOr, Key, Value, etc.
#include "database/Database.h"
#include "database/DatabaseEngine.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <thread>

namespace lsm
{
    using json = nlohmann::json;

    class LSMHttpServer::Impl
    {
    public:
        Impl(const int port, std::string bindAddress) : bindAddress_(std::move(bindAddress)), port_(port)
        {
            initEngine();
            registerRoutes();
        }

        Impl(std::shared_ptr<DatabaseEngine> engine, const int port, std::string bindAddress) : engine_(std::move(engine)), bindAddress_(std::move(bindAddress)), port_(port)
        {
            if (!engine_)
            {
                initEngine();
            }
            registerRoutes();
        }

        void setNumThreads(std::size_t numThreads)
        {
            server_.new_task_queue = [numThreads]() {
                return new httplib::ThreadPool(static_cast<int>(numThreads));
            };
        }

        void setBasePath(std::string basePath) { basePath_ = std::move(basePath); }

        void start()
        {
            running_.store(true);
            server_.listen(bindAddress_, port_);
        }

        void startAsync()
        {
            running_.store(true);
            serverThread_ = std::thread([this]() { server_.listen(bindAddress_, port_); });
        }

        void stop()
        {
            running_.store(false);
            server_.stop();
            if (serverThread_.joinable()) serverThread_.join();
        }

        int port() const { return port_; }

    private:
        void initEngine()
        {
            // Minimal default engine construction; can be extended to use ConfigManager later.
            DatabaseConfiguration cfg;
            cfg.dataDir = "data/http";
            engine_ = std::make_shared<DatabaseEngine>(cfg);
        }

        static TableSchema makeDefaultKvSchema()
        {
            TableSchema schema;
            schema.name = "default_kv";
            schema.columns.push_back({"key", "string", true});
            schema.columns.push_back({"value", "string", false});
            return schema;
        }

        void registerRoutes()
        {
            const std::string prefix = basePath_.empty() ? std::string{"/v1/lsmdb"} : basePath_;

            auto makeDefaultDbAndTable = [this]() {
                const auto db = engine_->getOrCreateDatabase("default");
                const auto tblAny = db->getOrCreateTable(makeDefaultKvSchema());
                return std::static_pointer_cast<Table>(tblAny);
            };

            auto registerKvRoutes = [&](const std::string &base) {
                // Health check
                server_.Get(base + "/health", [](const httplib::Request &, httplib::Response &res) {
                    json body;
                    body["status"] = "OK";
                    res.status = 200;
                    res.set_content(body.dump(), "application/json");
                });

                // Simple key-value PUT via JSON body {"key":..., "value":...}
                server_.Post(base + "/kv/put", [this, makeDefaultDbAndTable](const httplib::Request &req, httplib::Response &res) {
                    try
                    {
                        auto j = json::parse(req.body);
                        const auto key = j.at("key").get<std::string>();
                        const auto value = j.at("value").get<std::string>();

                        auto tbl = makeDefaultDbAndTable();
                        const auto putRaw = static_cast<Status(Table::*)(const Key &, const Value &) const>(&Table::put);
                        const Status st = (tbl.get()->*putRaw)(key, value);

                        json body;
                        body["status"] = (st == Status::OK) ? "OK" : "ERROR";
                        res.status = (st == Status::OK) ? 200 : 500;
                        res.set_content(body.dump(), "application/json");
                    }
                    catch (const std::exception &ex)
                    {
                        json body;
                        body["status"] = "ERROR";
                        body["error"] = ex.what();
                        res.status = 500;
                        res.set_content(body.dump(), "application/json");
                    }
                });

                // Key-value GET via JSON body {"key":...} or query param ?key=...
                server_.Post(base + "/kv/get", [this, makeDefaultDbAndTable](const httplib::Request &req, httplib::Response &res) {
                    try
                    {
                        std::string key;
                        if (!req.body.empty())
                        {
                            auto j = json::parse(req.body);
                            key = j.at("key").get<std::string>();
                        }
                        else
                        {
                            auto it = req.params.find("key");
                            if (it == req.params.end())
                            {
                                res.status = 400;
                                res.set_content(R"({"status":"ERROR","error":"missing key"})", "application/json");
                                return;
                            }
                            key = it->second;
                        }

                        auto tbl = makeDefaultDbAndTable();
                        const auto getRaw = static_cast<StatusOr<Value>(Table::*)(const Key &) const>(&Table::get);
                        StatusOr<Value> resOr = (tbl.get()->*getRaw)(key);

                        json body;
                        if (resOr.ok())
                        {
                            body["status"] = "OK";
                            body["value"] = resOr.value();
                            res.status = 200;
                        }
                        else
                        {
                            body["status"] = "ERROR";
                            body["error"] = "KEY_NOT_FOUND";
                            res.status = 404;
                        }
                        res.set_content(body.dump(), "application/json");
                    }
                    catch (const std::exception &ex)
                    {
                        json body;
                        body["status"] = "ERROR";
                        body["error"] = ex.what();
                        res.status = 500;
                        res.set_content(body.dump(), "application/json");
                    }
                });

                // Backwards-compatible GET /kv?key=...
                server_.Get(base + "/kv", [this, makeDefaultDbAndTable](const httplib::Request &req, httplib::Response &res) {
                    try
                    {
                        const auto it = req.params.find("key");
                        if (it == req.params.end())
                        {
                            res.status = 400;
                            res.set_content(R"({"status":"ERROR","error":"missing key param"})", "application/json");
                            return;
                        }
                        const auto &key = it->second;

                        auto tbl = makeDefaultDbAndTable();
                        const auto getRaw = static_cast<StatusOr<Value>(Table::*)(const Key &) const>(&Table::get);
                        StatusOr<Value> resOr = (tbl.get()->*getRaw)(key);

                        json body;
                        if (resOr.ok())
                        {
                            body["status"] = "OK";
                            body["value"] = resOr.value();
                            res.status = 200;
                        }
                        else
                        {
                            body["status"] = "ERROR";
                            body["error"] = "KEY_NOT_FOUND";
                            res.status = 404;
                        }
                        res.set_content(body.dump(), "application/json");
                    }
                    catch (const std::exception &ex)
                    {
                        json body;
                        body["status"] = "ERROR";
                        body["error"] = ex.what();
                        res.status = 500;
                        res.set_content(body.dump(), "application/json");
                    }
                });

                // Key delete via JSON body {"key":...}
                server_.Post(base + "/kv/del", [this, makeDefaultDbAndTable](const httplib::Request &req, httplib::Response &res) {
                    try
                    {
                        auto j = json::parse(req.body);
                        const auto key = j.at("key").get<std::string>();

                        auto tbl = makeDefaultDbAndTable();
                        const auto delRaw = static_cast<Status(Table::*)(const Key &) const>(&Table::del);
                        Status st = (tbl.get()->*delRaw)(key);

                        json body;
                        body["status"] = (st == Status::OK) ? "OK" : "ERROR";
                        res.status = (st == Status::OK) ? 200 : 500;
                        res.set_content(body.dump(), "application/json");
                    }
                    catch (const std::exception &ex)
                    {
                        json body;
                        body["status"] = "ERROR";
                        body["error"] = ex.what();
                        res.status = 500;
                        res.set_content(body.dump(), "application/json");
                    }
                });

                // Simple range scan: JSON {"startKey":..., "endKey":...}
                server_.Post(base + "/kv/range", [this, makeDefaultDbAndTable](const httplib::Request &req, httplib::Response &res) {
                    try
                    {
                        auto j = json::parse(req.body);
                        const auto startKey = j.at("startKey").get<std::string>();
                        const auto endKey = j.at("endKey").get<std::string>();

                        auto tbl = makeDefaultDbAndTable();
                        // Use the Table interface that returns a vector of Value
                        auto rangeRes = tbl->rangeScan(startKey, endKey);

                        json arr = json::array();
                        for (const auto &v : rangeRes)
                        {
                            json row;
                            // For the default KV schema, key is the first PK column "key".
                            // We only have raw value here, so expose it under "value".
                            row["value"] = v;
                            arr.push_back(row);
                        }
                        res.status = 200;
                        res.set_content(arr.dump(), "application/json");
                    }
                    catch (const std::exception &ex)
                    {
                        json body;
                        body["status"] = "ERROR";
                        body["error"] = ex.what();
                        res.status = 500;
                        res.set_content(body.dump(), "application/json");
                    }
                });
            };

            // Register under versioned prefix and bare root to simplify clients.
            registerKvRoutes("");
            registerKvRoutes(prefix);

            // Optional benchmark control endpoints: no-op for now, but return 200 so
            // BenchmarkClientApp can use them without 404s.
            server_.Post("/bench/create_db", [](const httplib::Request &, httplib::Response &res) {
                json body;
                body["status"] = "OK";
                res.status = 200;
                res.set_content(body.dump(), "application/json");
            });

            server_.Post("/bench/create_table", [](const httplib::Request &, httplib::Response &res) {
                json body;
                body["status"] = "OK";
                res.status = 200;
                res.set_content(body.dump(), "application/json");
            });
        }

        std::shared_ptr<DatabaseEngine> engine_;
        std::string bindAddress_;
        int port_{};
        std::string basePath_;

        httplib::Server server_;
        std::atomic<bool> running_{false};
        std::thread serverThread_;
    };

    LSMHttpServer::LSMHttpServer(int port, std::string bindAddress) : impl_(std::make_unique<Impl>(port, std::move(bindAddress)))
    {
    }

    LSMHttpServer::LSMHttpServer(std::shared_ptr<DatabaseEngine> engine,
                                 int port,
                                 std::string bindAddress) : impl_(std::make_unique<Impl>(std::move(engine), port, std::move(bindAddress)))
    {
    }

    LSMHttpServer::~LSMHttpServer() = default;

    LSMHttpServer::LSMHttpServer(LSMHttpServer &&) noexcept = default;

    LSMHttpServer &LSMHttpServer::operator=(LSMHttpServer &&) noexcept = default;

    void LSMHttpServer::setNumThreads(std::size_t n) const { impl_->setNumThreads(n); }

    auto LSMHttpServer::setBasePath(std::string basePath) const -> void { impl_->setBasePath(std::move(basePath)); }

    auto LSMHttpServer::start() const -> void { impl_->start(); }

    auto LSMHttpServer::startAsync() const -> void { impl_->startAsync(); }

    void LSMHttpServer::stop() const { impl_->stop(); }

    int LSMHttpServer::port() const { return impl_->port(); }
} // namespace lsm
