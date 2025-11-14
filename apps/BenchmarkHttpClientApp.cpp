#include <Header.h>
#include <httplib.h>

struct BenchStats {
    size_t ops = 0;
    double totalMs = 0.0;

    void add(double ms, size_t n = 1) {
        totalMs += ms;
        ops += n;
    }

    void print(const std::string &label) const {
        if (ops == 0) {
            std::cout << label << ": no ops executed\n";
            return;
        }
        const double avg = totalMs / static_cast<double>(ops);
        const double qps = (ops * 1000.0) / totalMs;
        std::cout << label << ": ops=" << ops
                  << " totalMs=" << totalMs
                  << " avgMs=" << avg
                  << " opsPerSec=" << qps << "\n";
    }
};

static nlohmann::json parseJsonOrDie(const std::string &body) {
    try {
        return nlohmann::json::parse(body);
    } catch (const std::exception &e) {
        std::cerr << "Failed to parse JSON response: " << e.what() << " body='" << body << "'\n";
        std::exit(1);
    }
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    int port = 8080; // default HTTP server port

    if (argc >= 2) host = argv[1];
    if (argc >= 3) port = std::atoi(argv[2]);

    std::cout << "BenchmarkClientApp connecting to http://" << host << ":" << port << "\n";

    httplib::Client cli(host, port);
    cli.set_keep_alive(true);

    // Base prefix used by LSMHttpServer
    const std::string prefix = "/v1/lsmdb";

    // Basic sanity check: ping health endpoint if available
    if (auto res = cli.Get(prefix + "/health")) {
        std::cout << "Health: " << res->status << " " << res->body << "\n";
    } else {
        std::cerr << "Failed to contact HTTP server at " << prefix << "/health. Make sure LSMHttpServer is running." << std::endl;
    }

    // 1) Optional benchmark setup (no-op on server side but returns 200).
    {
        nlohmann::json body = {{"name", "benchdb"}};
        if (auto res = cli.Post("/bench/create_db", body.dump(), "application/json")) {
            std::cout << "Bench create_db status=" << res->status << "\n";
        } else {
            std::cout << "Bench create_db endpoint not reachable; continuing without explicit DB setup.\n";
        }
    }
    {
        nlohmann::json schema = {
            {"name", "bench"},
            {"columns", {{{"name", "key"}, {"primaryKey", true}}, {{"name", "value"}}}}
        };
        if (auto res = cli.Post("/bench/create_table", schema.dump(), "application/json")) {
            std::cout << "Bench create_table status=" << res->status << "\n";
        } else {
            std::cout << "Bench create_table endpoint not reachable; continuing without explicit table setup.\n";
        }
    }

    // Benchmark parameters
    const size_t numKeys = 500'00; // can be overridden later via args/env
    std::vector<std::string> keys;
    keys.reserve(numKeys);
    for (size_t i = 0; i < numKeys; ++i) keys.push_back(std::to_string(i));

    std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<size_t> dist(0, numKeys - 1);

    BenchStats putStats, getStats, delStats, scanStats;

    // 2) Bulk PUT
    std::cout << "Starting PUT benchmark for " << numKeys << " keys...\n";
    auto t0 = Clock::now();
    size_t putOk = 0;
    for (const auto &k : keys) {
        nlohmann::json row = {
            {"key", k},
            {"value", std::string(64, 'x')}
        };
        auto start = Clock::now();
        auto res = cli.Post(prefix + "/kv/put", row.dump(), "application/json");
        auto end = Clock::now();
        const double ms = std::chrono::duration<double, std::milli>(end - start).count();
        putStats.add(ms);
        if (!res || res->status != 200) {
            std::cerr << "PUT failed for key=" << k << " status=" << (res ? res->status : 0) << "\n";
            return 1;
        }
        ++putOk;
    }
    auto t1 = Clock::now();
    std::cout << "PUT done: ok=" << putOk
              << " totalMs=" << std::chrono::duration<double, std::milli>(t1 - t0).count() << "\n";

    // 3) Random GETs
    std::cout << "Starting GET benchmark...\n";
    const size_t numGets = numKeys * 2;
    size_t getOk = 0;
    for (size_t i = 0; i < numGets; ++i) {
        const auto &k = keys[dist(rng)];
        nlohmann::json req = {
            {"key", k}
        };
        auto start = Clock::now();
        auto res = cli.Post(prefix + "/kv/get", req.dump(), "application/json");
        auto end = Clock::now();
        const double ms = std::chrono::duration<double, std::milli>(end - start).count();
        getStats.add(ms);
        if (!res || res->status != 200) {
            std::cerr << "GET failed for key=" << k << " status=" << (res ? res->status : 0) << "\n";
            return 1;
        }
        auto json = parseJsonOrDie(res->body);
        if (!json.contains("value")) {
            std::cerr << "GET response missing 'value' field for key=" << k << "\n";
            return 1;
        }
        ++getOk;
    }

    // 4) Range scan on prefix subset
    std::cout << "Starting RANGE benchmark...\n";
    {
        nlohmann::json req = {
            {"startKey", keys.front()},
            {"endKey", keys.back()}
        };
        auto start = Clock::now();
        auto res = cli.Post(prefix + "/kv/range", req.dump(), "application/json");
        auto end = Clock::now();
        const double ms = std::chrono::duration<double, std::milli>(end - start).count();
        scanStats.add(ms, 1);
        if (!res || res->status != 200) {
            std::cerr << "RANGE failed status=" << (res ? res->status : 0) << "\n";
            return 1;
        }
        auto json = parseJsonOrDie(res->body);
        if (!json.is_array()) {
            std::cerr << "RANGE response not array" << std::endl;
            return 1;
        }
        if (json.size() == 0) {
            std::cerr << "RANGE response empty; expected at least one row" << std::endl;
            return 1;
        }
    }

    // 5) Delete half the keys
    std::cout << "Starting DEL benchmark...\n";
    size_t delOk = 0;
    for (size_t i = 0; i < numKeys; i += 2) {
        const auto &k = keys[i];
        nlohmann::json req = {
            {"key", k}
        };
        auto start = Clock::now();
        auto res = cli.Post(prefix + "/kv/del", req.dump(), "application/json");
        auto end = Clock::now();
        const double ms = std::chrono::duration<double, std::milli>(end - start).count();
        delStats.add(ms);
        if (!res || res->status != 200) {
            std::cerr << "DEL failed for key=" << k << " status=" << (res ? res->status : 0) << "\n";
            return 1;
        }
        ++delOk;
    }

    // 6) Validate deleted keys are gone and remaining keys still there
    std::cout << "Validating deletes...\n";
    for (size_t i = 0; i < numKeys; ++i) {
        const auto &k = keys[i];
        nlohmann::json req = {
            {"key", k}
        };
        auto res = cli.Post(prefix + "/kv/get", req.dump(), "application/json");
        if (!res) {
            std::cerr << "GET during validation failed for key=" << k << "\n";
            return 1;
        }
        if (i % 2 == 0) {
            // should be deleted; allow 404 or explicit not-found status (e.g., 404 or 204)
            if (res->status == 200) {
                auto json = parseJsonOrDie(res->body);
                if (json.contains("value")) {
                    std::cerr << "Validation failure: key=" << k << " should be deleted but value present\n";
                    return 1;
                }
            }
        } else {
            if (res->status != 200) {
                std::cerr << "Validation failure: key=" << k << " should exist but status=" << res->status << "\n";
                return 1;
            }
        }
    }

    std::cout << "\n=== Benchmark Summary ===\n";
    putStats.print("PUT");
    getStats.print("GET");
    delStats.print("DEL");
    scanStats.print("RANGE");

    std::cout << "BenchmarkClientApp completed successfully." << std::endl;
    return 0;
}

