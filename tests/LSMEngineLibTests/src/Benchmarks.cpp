#include <Header.h>
#include <benchmark/benchmark.h>
#include "database/DatabaseEngine.h"

static void BM_LSM_Put(benchmark::State &state)
{
    const std::string dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/trash/bench_lsm";
    std::filesystem::remove_all(dataDir);
    std::filesystem::create_directories(dataDir);

    DatabaseConfiguration cfg{.dataDir = dataDir};
    const auto engine = std::make_shared<DatabaseEngine>(cfg);
    const auto db = engine->getOrCreateDatabase("benchdb");

    nlohmann::json schema = {
        {"name", "bench"},
        {"columns", {{{"name", "id"}, {"primaryKey", true}}, {{"name", "value"}}}}
    };
    const auto table = db->getOrCreateTable(TableSchema::fromJson(schema));

    std::size_t counter = 0;
    for (auto _: state)
    {
        nlohmann::json row = {
            {"id", std::to_string(counter++)},
            {"value", std::string(64, 'x')}
        };
        auto st = table->put(row);
        if (st != Status::OK) state.SkipWithError("put failed");
    }
    cout << "Total puts: " << counter << endl;

    const auto kvs = table->scan();
    cout << "Total scan values: " << kvs.size() << endl;

    std::filesystem::remove_all(dataDir);
}

static void BM_LSM_Get(benchmark::State &state)
{
    const std::string dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/trash/bench_lsm_get";
    std::filesystem::remove_all(dataDir);
    std::filesystem::create_directories(dataDir);

    DatabaseConfiguration cfg{.dataDir = dataDir};
    const auto engine = std::make_shared<DatabaseEngine>(cfg);
    const auto db = engine->getOrCreateDatabase("benchdb");

    nlohmann::json schema = {
        {"name", "bench"},
        {"columns", {{{"name", "id"}, {"primaryKey", true}}, {{"name", "value"}}}}
    };
    const auto table = db->getOrCreateTable(TableSchema::fromJson(schema));

    constexpr int N = 10000;
    std::vector<std::string> keys;
    keys.reserve(N);
    for (int i = 0; i < N; ++i)
    {
        std::string k = std::to_string(i);
        keys.push_back(k);
        nlohmann::json row = {{"id", k}, {"value", std::string(64, 'x')}};
        auto st = table->put(row);
        if (st != Status::OK)
        {
            state.SkipWithError("preload put failed");
            return;
        }
    }

    std::size_t idx = 0;
    for (auto _: state)
    {
        const auto &k = keys[idx++ % keys.size()];
        auto res = table->get({{"id", k}});
        if (!res.ok())
        {
            state.SkipWithError("get failed");
            break;
        }
    }

    std::filesystem::remove_all(dataDir);
}

BENCHMARK(BM_LSM_Put)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_LSM_Get)->Unit(benchmark::kMicrosecond);

BENCHMARK_MAIN();
