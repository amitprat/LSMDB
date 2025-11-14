#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "Header.h"
#include "database/DatabaseEngine.h"
#include "database/Table.h"

class StressTests : public ::testing::Test
{
protected:
    std::shared_ptr<IDatabaseEngine> engine;
    std::shared_ptr<IDatabase> db;
    std::shared_ptr<ITable> table;
    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";

    void SetUp() override
    {
        std::filesystem::remove_all(dataDir);
        std::filesystem::create_directories(dataDir);

        engine = std::make_shared<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});
        db = engine->getOrCreateDatabase("stressDB");

        json schema = {
            {"name", "users"},
            {
                "columns",
                {
                    {{"name", "id"}, {"primaryKey", true}},
                    {{"name", "region"}},
                    {{"name", "payload"}}
                }
            }
        };
        table = db->getOrCreateTable(TableSchema::fromJson(schema));
    }

    void TearDown() override
    {
        table.reset();
        db.reset();
        engine.reset();
        std::filesystem::remove_all(dataDir);
    }

    static string randomString(const size_t len)
    {
        static constexpr char alphanum[] =
                "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
        string s(len, ' ');
        for (size_t i = 0; i < len; ++i) s[i] = alphanum[rand() % (sizeof(alphanum) - 1)];
        return s;
    }

    // Utility functions
    static uint64_t nowNs()
    {
        using namespace std::chrono;
        return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    }

    static long double nsToMs(const uint64_t ns) { return static_cast<long double>(ns) / 1e6; }

    struct LatencyStats
    {
        vector<double> samples;
        void add(double v) { samples.push_back(v); }

        [[nodiscard]] double avg() const
        {
            if (samples.empty()) return 0.0;
            double sum = 0;
            for (const auto v: samples) sum += v;
            return sum / samples.size();
        }

        [[nodiscard]] double p99() const
        {
            if (samples.empty()) return 0.0;
            vector<double> sorted = samples;
            ranges::sort(sorted);
            auto idx = static_cast<size_t>(sorted.size() * 0.99);
            if (idx >= sorted.size()) idx = sorted.size() - 1;
            return sorted[idx];
        }
    };

    // Control flags to allow fast vs. long-running stress from config.
    static constexpr int DEFAULT_STRESS_RECORDS = 20'000;

    static int stressRecordCount()
    {
        try
        {
            return getConfig<int>("test.stress.numRecords", DEFAULT_STRESS_RECORDS);
        }
        catch (...)
        {
            return DEFAULT_STRESS_RECORDS;
        }
    }
};

// ------------------------------------------------------------------
// ⚙️ Stress and Performance Test
// ------------------------------------------------------------------
TEST_F(StressTests, StressAndPerformance)
{
    constexpr int NUM_RECORDS = 10000;
    constexpr int RANGE_SIZE = 100;

    LatencyStats putStats, getStats, delStats, rangeStats;

    vector<string> keys;
    keys.reserve(NUM_RECORDS);
    for (int i = 0; i < NUM_RECORDS; ++i) keys.push_back("user" + to_string(i));

    // 1️⃣ Insert Phase
    for (int i = 0; i < NUM_RECORDS; ++i)
    {
        constexpr size_t PAYLOAD_SIZE = 512;
        json record = {
            {"id", keys[i]},
            {"region", "us"},
            {"payload", randomString(PAYLOAD_SIZE)}
        };
        uint64_t t1 = nowNs();
        ASSERT_EQ(table->put(record), Status::OK);
        uint64_t t2 = nowNs();
        putStats.add(nsToMs(t2 - t1));
    }

    cout << "[Insert Phase] Avg: " << putStats.avg()
            << " ms, p99: " << putStats.p99()
            << " ms (" << NUM_RECORDS << " records)" << endl;

    // 2️⃣ Read Phase
    for (int i = 0; i < NUM_RECORDS; ++i)
    {
        uint64_t t1 = nowNs();
        auto res = table->get({{"id", keys[i]}, {"region", "us"}});
        uint64_t t2 = nowNs();
        getStats.add(nsToMs(t2 - t1));

        ASSERT_TRUE(res.ok());
        auto val = res.value();
        EXPECT_EQ(val["region"], "us");
    }

    cout << "[Get Phase] Avg: " << getStats.avg()
            << " ms, p99: " << getStats.p99() << " ms" << endl;

    // 3️⃣ Range Scan Phase
    for (int i = 0; i < NUM_RECORDS; i += RANGE_SIZE)
    {
        json start = {{"id", keys[i]}, {"region", "us"}};
        json end = {{"id", keys[min(i + RANGE_SIZE - 1, NUM_RECORDS - 1)]}, {"region", "us"}};

        uint64_t t1 = nowNs();
        auto res = table->rangeScan(start, end);
        uint64_t t2 = nowNs();
        rangeStats.add(nsToMs(t2 - t1));

        ASSERT_FALSE(res.empty());

        // ✅ Validate each key is lexicographically within [start, end]
        for (const auto &row: res)
        {
            const std::string &k = row["id"].get<std::string>();
            EXPECT_GE(k, start["id"].get<std::string>());
            EXPECT_LE(k, end["id"].get<std::string>());
        }
    }

    cout << "[Range Scan] Avg: " << rangeStats.avg()
            << " ms, p99: " << rangeStats.p99() << " ms" << endl;

    // 4️⃣ Delete Phase
    for (int i = 0; i < NUM_RECORDS; i += 3)
    {
        json key = {{"id", keys[i]}, {"region", "us"}};
        uint64_t t1 = nowNs();
        ASSERT_EQ(table->del(key), Status::OK);
        uint64_t t2 = nowNs();
        delStats.add(nsToMs(t2 - t1));
    }

    cout << "[Delete Phase] Avg: " << delStats.avg()
            << " ms, p99: " << delStats.p99() << " ms" << endl;

    // 5️⃣ Validate Deletions
    for (int i = 0; i < NUM_RECORDS; i += 3)
    {
        auto res = table->get({{"id", keys[i]}, {"region", "us"}});
        EXPECT_TRUE(res.status() == Status::KEY_NOT_FOUND);
    }

    cout << "✅ Stress and Performance Test Completed for " << NUM_RECORDS << " records.\n";
}

TEST_F(StressTests, StressRandomInsertUpdateDeleteRangeScan)
{
    constexpr int NUM_KEYS = 10000;
    constexpr int MAX_UPDATES_PER_KEY = 50;
    constexpr int RANGE_SCAN_SIZE = 50;

    std::vector<std::string> keys;
    keys.reserve(NUM_KEYS);
    for (int i = 0; i < NUM_KEYS; ++i)
    {
        keys.push_back("user" + std::to_string(i));
    }

    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<int> keyDist(0, NUM_KEYS - 1);
    std::uniform_int_distribution<int> updateCountDist(1, MAX_UPDATES_PER_KEY);
    std::uniform_int_distribution<int> charDist(0, 25);

    struct Stats
    {
        double totalMs = 0;
        double maxMs = 0;
        double minMs = 1e9;
        int count = 0;

        void add(const double ms)
        {
            totalMs += ms;
            maxMs = std::max(maxMs, ms);
            minMs = std::min(minMs, ms);
            ++count;
        }

        [[nodiscard]] double avg() const { return totalMs / count; }
    };

    Stats putStats, getStats, rangeStats;

    unordered_set<string> keySetPresent;

    // 1️⃣ Random Insert Phase
    for (int i = 0; i < NUM_KEYS; ++i)
    {
        nlohmann::json row = {
            {"id", keys[i]},
            {"region", "us"},
            {"payload", std::string(128, 'A' + (i % 26))}
        };

        uint64_t t1 = nowNs();
        ASSERT_EQ(table->put(row), Status::OK);
        keySetPresent.insert(keys[i]);
        uint64_t t2 = nowNs();
        putStats.add(nsToMs(t2 - t1));
    }

    std::cout << "Random Insert: avg=" << putStats.avg() << "ms, min=" << putStats.minMs
            << "ms, max=" << putStats.maxMs << "ms" << endl;

    // 2️⃣ Heavy Updates Phase
    for (int i = 0; i < NUM_KEYS; ++i)
    {
        int updates = updateCountDist(rng);
        for (int u = 0; u < updates; ++u)
        {
            nlohmann::json row = {
                {"id", keys[i]},
                {"region", "us"},
                {"payload", std::string(128, 'A' + charDist(rng))}
            };
            uint64_t t1 = nowNs();
            ASSERT_EQ(table->put(row), Status::OK);
            keySetPresent.insert(keys[i]);
            uint64_t t2 = nowNs();
            putStats.add(nsToMs(t2 - t1));
        }
    }
    std::cout << "After Heavy Updates: avg put=" << putStats.avg() << "ms" << endl;

    // 3️⃣ Random Deletion Phase
    for (int i = 0; i < NUM_KEYS / 10; ++i)
    {
        int idx = keyDist(rng);
        if (!keySetPresent.contains(keys[idx])) continue; // handle duplicate deletes

        nlohmann::json key = {{"id", keys[idx]}, {"region", "us"}};
        uint64_t t1 = nowNs();
        ASSERT_EQ(table->del(key), Status::OK);
        keySetPresent.erase(keys[idx]);
        uint64_t t2 = nowNs();
        putStats.add(nsToMs(t2 - t1));
    }
    std::cout << "After Random Deletes: avg put=" << putStats.avg() << "ms" << endl;

    // 4️⃣ Out-of-Order Inserts/Updates
    for (int i = 0; i < NUM_KEYS / 5; ++i)
    {
        int idx = keyDist(rng);
        nlohmann::json row = {
            {"id", keys[idx]},
            {"region", "us"},
            {"payload", std::string(256, 'Z' - (i % 26))}
        };
        uint64_t t1 = nowNs();
        ASSERT_EQ(table->put(row), Status::OK);
        keySetPresent.insert(keys[idx]);
        uint64_t t2 = nowNs();
        putStats.add(nsToMs(t2 - t1));
    }

    std::cout << "After Out-of-Order Inserts/Updates: avg put=" << putStats.avg() << "ms" << endl;

    // 5️⃣ Random Get Phase
    for (int i = 0; i < NUM_KEYS; ++i)
    {
        int idx = keyDist(rng);
        if (!keySetPresent.contains(keys[idx])) continue; // handle deletes

        nlohmann::json key = {{"id", keys[idx]}, {"region", "us"}};
        uint64_t t1 = nowNs();
        auto res = table->get(key);
        uint64_t t2 = nowNs();
        getStats.add(nsToMs(t2 - t1));

        // Only check for keys that were not deleted
        // For simplicity, assume deleted keys are those in the first NUM_KEYS/10 deletes
        EXPECT_TRUE(res.ok());
    }
    std::cout << "Random Get: avg=" << getStats.avg() << "ms, p99~" << getStats.maxMs << "ms" << endl;

    // 6️⃣ Range Scan Phase
    for (int i = 0; i < NUM_KEYS; i += RANGE_SCAN_SIZE)
    {
        nlohmann::json start = {{"id", keys[i]}, {"region", "us"}};
        nlohmann::json end = {{"id", keys[std::min(i + RANGE_SCAN_SIZE - 1, NUM_KEYS - 1)]}, {"region", "us"}};

        uint64_t t1 = nowNs();
        auto res = table->rangeScan(start, end);
        uint64_t t2 = nowNs();
        rangeStats.add(nsToMs(t2 - t1));

        ASSERT_FALSE(res.empty());

        for (const auto &row: res)
        {
            const std::string &k = row["id"].get<std::string>();
            EXPECT_GE(k, start["id"].get<std::string>());
            EXPECT_LE(k, end["id"].get<std::string>());
        }
    }

    std::cout << "RangeScan: avg=" << rangeStats.avg() << "ms, p99~" << rangeStats.maxMs << "ms" << endl;

    SUCCEED();
}

TEST_F(StressTests, StressWithCompactionAndRecovery)
{
    constexpr int NUM_KEYS = 5000;

    std::vector<std::string> keys;
    keys.reserve(NUM_KEYS);
    for (int i = 0; i < NUM_KEYS; ++i) keys.push_back("user" + std::to_string(i)); {
        // Phase 1: heavily writes and periodic range scans
        for (int i = 0; i < NUM_KEYS; ++i)
        {
            nlohmann::json row = {
                {"id", keys[i]},
                {"region", "us"},
                {"payload", std::string(256, 'A' + (i % 26))}
            };
            ASSERT_EQ(table->put(row), Status::OK);

            if (i > 0 && i % 1000 == 0)
            {
                // Run a small range scan
                json start = {{"id", keys[i - 100]}, {"region", "us"}};
                json end = {{"id", keys[i - 1]}, {"region", "us"}};
                auto res = table->rangeScan(start, end);
                ASSERT_FALSE(res.empty());
            }
        }

        // Phase 2: optional manual compaction.
        // NOTE: DatabaseEngine does not yet expose a compactAll() API. Once it does,
        // this block can be re-enabled to stress compaction under load.
        // TODO: engine->compactAll();
    }

    // Phase 3: Simulate, restart and validate a subset of keys
    table.reset();
    db.reset();
    engine.reset();

    engine = std::make_shared<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});
    db = engine->getOrCreateDatabase("stressDB");
    table = db->getOrCreateTable(TableSchema::fromJson({
        {"name", "users"},
        {
            "columns", {
                {{"name", "id"}, {"primaryKey", true}},
                {{"name", "region"}},
                {{"name", "payload"}}
            }
        }
    }));

    for (int i = 0; i < NUM_KEYS; i += 257)
    {
        auto res = table->get({{"id", keys[i]}, {"region", "us"}});
        EXPECT_TRUE(res.ok());
        if (res.ok())
            EXPECT_EQ(res.value()["id"], keys[i]);
    }
}

// ------------------------------------------------------------------
// NEW: Mixed read/write workload with background compactions
// ------------------------------------------------------------------
TEST_F(StressTests, MixedReadWriteWithBackgroundFlush)
{
    const int NUM_KEYS = stressRecordCount();
    constexpr int NUM_WRITER_THREADS = 4;
    constexpr int NUM_READER_THREADS = 4;

    vector<string> keys;
    keys.reserve(NUM_KEYS);
    for (int i = 0; i < NUM_KEYS; ++i) keys.push_back("user" + to_string(i));

    std::atomic<bool> stop{false};
    std::atomic<int> written{0};

    // Writer threads: random upserts
    vector<std::thread> writers;
    for (int t = 0; t < NUM_WRITER_THREADS; ++t)
    {
        writers.emplace_back([&]() {
            std::mt19937 rng(std::random_device{}());
            std::uniform_int_distribution<int> keyDist(0, NUM_KEYS - 1);

            while (!stop)
            {
                const int idx = keyDist(rng);
                json row = {
                    {"id", keys[idx]},
                    {"region", "us"},
                    {"payload", randomString(256)}
                };
                ASSERT_EQ(table->put(row), Status::OK);
                ++written;

                if (written.load() % 10'000 == 0) table->flush();
            }
        });
    }

    // Reader threads: mix of point gets and range scans
    vector<std::thread> readers;
    for (int t = 0; t < NUM_READER_THREADS; ++t)
    {
        readers.emplace_back([&]() {
            std::mt19937 rng(std::random_device{}());
            std::uniform_int_distribution<int> keyDist(0, NUM_KEYS - 1);

            while (!stop)
            {
                // Point get
                int idx = keyDist(rng);
                auto res = table->get({{"id", keys[idx]}, {"region", "us"}});
                if (res.ok())
                {
                    const auto &doc = res.value();
                    ASSERT_TRUE(doc.contains("id"));
                    ASSERT_TRUE(doc.contains("region"));
                }

                // Occasionally perform a short-range scan
                if (keyDist(rng) % 10 == 0)
                {
                    int begin = keyDist(rng);
                    int end = std::min(begin + 20, NUM_KEYS - 1);
                    json start = {{"id", keys[begin]}, {"region", "us"}};
                    json finish = {{"id", keys[end]}, {"region", "us"}};
                    auto resRange = table->rangeScan(start, finish);
                    for (const auto &row: resRange)
                    {
                        const auto &k = row["id"].get<string>();
                        ASSERT_GE(k, keys[begin]);
                        ASSERT_LE(k, keys[end]);
                    }
                }
            }
        });
    }

    // Let the workload run for a bounded time
    std::this_thread::sleep_for(std::chrono::seconds(5));
    stop = true;

    for (auto &t: writers) t.join();
    for (auto &t: readers) t.join();

    SUCCEED();
}

// ------------------------------------------------------------------
// NEW: WAL recovery under heavy write load (no deletes)
// ------------------------------------------------------------------
TEST_F(StressTests, WalRecoveryUnderHeavyWriteLoad)
{
    const int NUM_KEYS = stressRecordCount() / 2;

    // Phase 1: write a lot of data
    vector<string> keys;
    keys.reserve(NUM_KEYS);
    for (int i = 0; i < NUM_KEYS; ++i)
    {
        keys.push_back("user" + to_string(i));
        json row = {{"id", keys.back()}, {"region", "us"}, {"payload", randomString(128)}};
        ASSERT_EQ(table->put(row), Status::OK);
        if (i % 500 == 0) table->flush();
    }

    // Phase 2: simulate crash/restart by rebuilding engine
    table.reset();
    db.reset();
    engine.reset();

    engine = std::make_shared<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});
    db = engine->getOrCreateDatabase("stressDB");
    json schema = {
        {"name", "users"},
        {
            "columns",
            {
                {{"name", "id"}, {"primaryKey", true}},
                {{"name", "region"}},
                {{"name", "payload"}}
            }
        }
    };
    table = db->getOrCreateTable(TableSchema::fromJson(schema));

    // Phase 3: verify random subset of keys
    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<int> dist(0, NUM_KEYS - 1);

    for (int i = 0; i < 100; ++i)
    {
        int idx = dist(rng);
        auto res = table->get({{"id", keys[idx]}, {"region", "us"}});
        ASSERT_TRUE(res.ok()) << "Missing key after WAL recovery: " << keys[idx];
    }
}

// ------------------------------------------------------------------
// NEW: Many small SSTables and compactions triggered via flush
// ------------------------------------------------------------------
TEST_F(StressTests, ManySmallFlushesAndCompaction)
{
    constexpr int NUM_BATCHES = 100;
    constexpr int BATCH_SIZE = 200;

    for (int b = 0; b < NUM_BATCHES; ++b)
    {
        for (int i = 0; i < BATCH_SIZE; ++i)
        {
            const string key = "b" + to_string(b) + ":" + to_string(i);
            json row = {{"id", key}, {"region", "us"}, {"payload", randomString(64)}};
            ASSERT_EQ(table->put(row), Status::OK);
        }
        table->flush();
    }

    // After many flushes, run a few random range scans to ensure correctness
    for (int b = 0; b < NUM_BATCHES; b += 10)
    {
        const string kStart = "b" + to_string(b) + ":0";
        const string kEnd = "b" + to_string(b - 1) + ":" + to_string(BATCH_SIZE - 1);
        auto res = table->rangeScan({{"id", kStart}, {"region", "us"}}, {{"id", kEnd}, {"region", "us"}});
        ASSERT_FALSE(res.empty());
        for (const auto &row: res)
        {
            const string id = row["id"].get<string>();
            ASSERT_GE(id, kStart);
            ASSERT_LE(id, kEnd);
        }
    }
}

// ------------------------------------------------------------------
// NEW: End-to-End API Performance and Correctness
// ------------------------------------------------------------------
TEST_F(StressTests, EndToEndApiPerformanceAndCorrectness)
{
    using std::cout;
    using std::endl;

    constexpr int N = 10'000;

    // Simple helpers for latency statistics
    auto makeStats = [] {
        struct S
        {
            std::vector<double> samples;
            void add(double v) { samples.push_back(v); }

            [[nodiscard]] double avg() const
            {
                if (samples.empty()) return 0.0;
                double sum = 0;
                for (const double v: samples) sum += v;
                return sum / samples.size();
            }

            [[nodiscard]] double p99() const
            {
                if (samples.empty()) return 0.0;
                auto sorted = samples;
                std::ranges::sort(sorted);
                size_t idx = static_cast<size_t>(sorted.size() * 0.99);
                if (idx >= sorted.size()) idx = sorted.size() - 1;
                return sorted[idx];
            }
        };
        return S{};
    };

    auto putStats = makeStats();
    auto getStats = makeStats();
    auto delStats = makeStats();
    auto fullScanStats = makeStats();
    auto rangeScanStats = makeStats();
    auto queryStats = makeStats();

    // Pre-generate keys and payloads
    std::vector<std::string> keys;
    keys.reserve(N);
    for (int i = 0; i < N; ++i) keys.push_back("user" + std::to_string(i));

    // Track some very rough process level stats via getrusage (best-effort)
    auto sampleRUsage = [] {
        struct rusage ru
        {
        };
        if (getrusage(RUSAGE_SELF, &ru) != 0)
        {
            return std::optional<rusage>{};
        }
        return std::optional<rusage>{ru};
    };

    auto printRUsageDelta = [&](const char *label, const std::optional<rusage> &before,
                                const std::optional<rusage> &after) {
        if (!before || !after) return;
        auto utimeMs = (after->ru_utime.tv_sec - before->ru_utime.tv_sec) * 1e3L +
                       (after->ru_utime.tv_usec - before->ru_utime.tv_usec) / 1e3L;
        auto stimeMs = (after->ru_stime.tv_sec - before->ru_stime.tv_sec) * 1e3L +
                       (after->ru_stime.tv_usec - before->ru_stime.tv_usec) / 1e3L;

#if defined(__APPLE__)
        // ru_maxrss is in bytes on macOS
        long memDeltaKb = static_cast<long>((after->ru_maxrss - before->ru_maxrss) / 1024);
#else
        // ru_maxrss is in kilobytes on Linux
        long memDeltaKb = static_cast<long>(after->ru_maxrss - before->ru_maxrss);
#endif

        cout << "[" << label << "] CPU user=" << utimeMs << " ms, sys=" << stimeMs
                << " ms, rssΔ=" << memDeltaKb << " KiB" << endl;
    };

    // ---------------------------
    // Phase 1: PUT(string,string)
    // ---------------------------
    auto ruBeforePut = sampleRUsage();
    for (int i = 0; i < N; ++i)
    {
        const std::string &k = keys[i];
        const std::string v = "value-" + std::to_string(i);
        json row = {{"id", k}, {"region", "us"}, {"payload", v}};

        const auto t1 = nowNs();
        ASSERT_EQ(table->put(row), Status::OK);
        const auto t2 = nowNs();
        putStats.add(nsToMs(t2 - t1));
    }
    auto ruAfterPut = sampleRUsage();

    cout << "\n=== End-to-End API Benchmark (N=" << N << ") ===" << endl;
    cout << "PUT   : avg=" << putStats.avg() << " ms, p99=" << putStats.p99() << " ms" << endl;
    printRUsageDelta("PUT", ruBeforePut, ruAfterPut);

    // ---------------------------
    // Phase 2: GET(string)
    // ---------------------------
    auto ruBeforeGet = sampleRUsage();
    for (int i = 0; i < N; ++i)
    {
        const std::string &k = keys[i];
        const auto t1 = nowNs();
        auto res = table->get({{"id", k}, {"region", "us"}});
        const auto t2 = nowNs();
        getStats.add(nsToMs(t2 - t1));

        ASSERT_TRUE(res.ok());
        const auto doc = res.value();
        ASSERT_EQ(doc.at("id"), k);
        ASSERT_EQ(doc.at("region"), "us");
    }
    auto ruAfterGet = sampleRUsage();

    cout << "GET   : avg=" << getStats.avg() << " ms, p99=" << getStats.p99() << " ms" << endl;
    printRUsageDelta("GET", ruBeforeGet, ruAfterGet);

    // ---------------------------
    // Phase 3: full scan()
    // ---------------------------
    auto ruBeforeScan = sampleRUsage(); {
        const auto t1 = nowNs();
        auto rows = table->scan();
        const auto t2 = nowNs();
        fullScanStats.add(nsToMs(t2 - t1));

        ASSERT_GE(rows.size(), static_cast<size_t>(N));

        // Basic correctness: ensure first and last keys are in the expected range
        std::set<std::string> seen;
        for (const auto &key: rows | views::keys)
        {
            seen.insert(key);
        }
        for (int i = 0; i < N; ++i)
        {
            ASSERT_TRUE(seen.contains(keys[i]));
        }
    }
    auto ruAfterScan = sampleRUsage();

    cout << "SCAN  : avg=" << fullScanStats.avg() << " ms, p99=" << fullScanStats.p99() << " ms" << endl;
    printRUsageDelta("SCAN", ruBeforeScan, ruAfterScan);

    // ---------------------------
    // Phase 4: rangeScan(startKey,endKey)
    // ---------------------------
    auto ruBeforeRange = sampleRUsage(); {
        constexpr int step = 100;
        for (int i = 0; i < N; i += step)
        {
            const int j = std::min(i + step - 1, N - 1);
            json start = {{"id", keys[i]}, {"region", "us"}};
            json end = {{"id", keys[j]}, {"region", "us"}};

            const auto t1 = nowNs();
            auto rows = table->rangeScan(start, end);
            const auto t2 = nowNs();
            rangeScanStats.add(nsToMs(t2 - t1));

            ASSERT_FALSE(rows.empty());
            for (const auto &r: rows)
            {
                const auto k = r["id"].get<std::string>();
                ASSERT_GE(k, keys[i]);
                ASSERT_LE(k, keys[j]);
            }
        }
    }
    auto ruAfterRange = sampleRUsage();

    cout << "RANGE : avg=" << rangeScanStats.avg() << " ms, p99=" << rangeScanStats.p99() << " ms" << endl;
    printRUsageDelta("RANGE", ruBeforeRange, ruAfterRange);

    // ---------------------------
    // Phase 5: query(q)
    // ---------------------------
    // Very simple query: select all users with region = 'us'.
    // The exact mini SQL dialect is implementation-defined; adapt if needed.
    auto ruBeforeQuery = sampleRUsage();
    try
    {
        const std::string q = "SELECT * FROM users WHERE region = 'us'";
        Query queryObj = Query::fromString(q);
        const auto t1 = nowNs();
        auto rows = table->query(queryObj);
        const auto t2 = nowNs();
        queryStats.add(nsToMs(t2 - t1));

        ASSERT_FALSE(rows.empty());
        for (const auto &r: rows)
        {
            ASSERT_TRUE(r.contains("region"));
            ASSERT_EQ(r.at("region"), "us");
        }
    }
    catch (const std::exception &ex)
    {
        FAIL() << "Query API threw: " << ex.what();
    }
    auto ruAfterQuery = sampleRUsage();

    cout << "QUERY : avg=" << queryStats.avg() << " ms, p99=" << queryStats.p99() << " ms" << endl;
    printRUsageDelta("QUERY", ruBeforeQuery, ruAfterQuery);

    // ---------------------------
    // Phase 6: DEL(string)
    // ---------------------------
    auto ruBeforeDel = sampleRUsage();
    for (int i = 0; i < N / 2; ++i)
    {
        const std::string &k = keys[i];
        json key = {{"id", k}, {"region", "us"}};

        const auto t1 = nowNs();
        ASSERT_EQ(table->del(key), Status::OK);
        const auto t2 = nowNs();
        delStats.add(nsToMs(t2 - t1));
    }
    auto ruAfterDel = sampleRUsage();

    cout << "DEL   : avg=" << delStats.avg() << " ms, p99=" << delStats.p99() << " ms" << endl;
    printRUsageDelta("DEL", ruBeforeDel, ruAfterDel);

    // Validate deletions and remaining keys
    for (int i = 0; i < N; ++i)
    {
        const std::string &k = keys[i];
        auto res = table->get({{"id", k}, {"region", "us"}});
        if (i < N / 2)
        {
            EXPECT_EQ(res.status(), Status::KEY_NOT_FOUND);
        }
        else
        {
            ASSERT_TRUE(res.ok());
            ASSERT_EQ(res.value().at("id"), k);
        }
    }

    // ---------------------------
    // Phase 7: churn on hot keys
    // ---------------------------
    // Repeated put/get/del on a small set of hot keys to mimic real-world update churn
    cout << "\n--- Starting churn on hot keys ---" << endl;
    constexpr int hotKeyCount = std::min(N, 100);
    std::vector<std::string> hotKeys(keys.begin(), keys.begin() + hotKeyCount);

    // Overwrite hot keys multiple times
    for (int round = 0; round < 5; ++round)
    {
        for (int i = 0; i < hotKeyCount; ++i)
        {
            const std::string &k = hotKeys[i];
            const std::string v = "hot-value-" + std::to_string(round) + "-" + std::to_string(i);
            json row = {{"id", k}, {"region", "us"}, {"payload", v}};
            ASSERT_EQ(table->put(row), Status::OK);

            auto res = table->get({{"id", k}, {"region", "us"}});
            ASSERT_TRUE(res.ok());
            ASSERT_EQ(res.value().at("id"), k);
            ASSERT_EQ(res.value().at("region"), "us");
            ASSERT_EQ(res.value().at("payload"), v);
        }
    }

    // Delete a subset of hot keys and verify
    for (int i = 0; i < hotKeyCount; i += 2)
    {
        const std::string &k = hotKeys[i];
        json key = {{"id", k}, {"region", "us"}};
        ASSERT_EQ(table->del(key), Status::OK);

        auto res = table->get(key);
        EXPECT_EQ(res.status(), Status::KEY_NOT_FOUND);
    }

    // Remaining hot keys (odd indices) must still be present with the last written payload
    for (int i = 1; i < hotKeyCount; i += 2)
    {
        const std::string &k = hotKeys[i];
        auto res = table->get({{"id", k}, {"region", "us"}});
        ASSERT_TRUE(res.ok());
        ASSERT_EQ(res.value().at("id"), k);
        ASSERT_EQ(res.value().at("region"), "us");

        // the payload should start with "hot-value-"; the exact round isn't important here
        const auto &payload = res.value().at("payload").get_ref<const std::string &>();
        ASSERT_FALSE(payload.empty());
        ASSERT_EQ(payload.rfind("hot-value-", 0), 0u); // prefix match
    }

    // ---------------------------
    // Phase 8: scans and queries under churn
    // ---------------------------
    // After churn, validate that scan() and query() reflect latest visible state
    cout << "Scan and Query after churn..." << endl; {
        auto all = table->scan();
        // All remaining keys (non-deleted) should appear in the scan
        std::set<std::string> scanKeys;
        for (const auto &key: all | views::keys)
        {
            scanKeys.insert(key);
        }

        // All odd hot keys should still be present
        for (int i = 1; i < hotKeyCount; i += 2)
        {
            ASSERT_TRUE(scanKeys.contains(hotKeys[i]));
        }
    }

    // Query all users in region 'us' again; ensure any returned row has region == 'us'
    try
    {
        const std::string q2 = "SELECT * FROM users WHERE region = 'us'";
        Query queryObj2 = Query::fromString(q2);
        auto rows2 = table->query(queryObj2);

        for (const auto &r: rows2)
        {
            ASSERT_TRUE(r.contains("region"));
            ASSERT_EQ(r.at("region"), "us");
        }
    }
    catch (const std::exception &ex)
    {
        FAIL() << "Query API after churn threw: " << ex.what();
    }

    // ---------------------------
    // Phase 9: Simulated restart/crash and recovery
    // ---------------------------
    cout << "--- Simulating engine restart for recovery validation ---" << endl;
    // Persist a small marker set of keys we expect to survive
    std::vector<std::string> survivingKeys;
    for (int i = N / 2; i < N; i += N / 10)
    {
        survivingKeys.push_back(keys[i]);
    }

    // Flush to push current memtable/WAL to disk as much as possible
    table->flush();

    // Tear down in-memory objects (simulated crash)
    table.reset();
    db.reset();
    engine.reset();

    // Recreate engine and reopen the same database/table
    engine = std::make_shared<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});
    db = engine->getOrCreateDatabase("stressDB");
    json schema = {
        {"name", "users"},
        {"columns", {{{"name", "id"}, {"primaryKey", true}}, {{"name", "region"}}, {{"name", "payload"}}}}
    };
    table = db->getOrCreateTable(TableSchema::fromJson(schema));

    // Validate that survivingKeys can still be read
    for (const auto &k: survivingKeys)
    {
        auto res = table->get({{"id", k}, {"region", "us"}});
        ASSERT_TRUE(res.ok()) << "Missing key after restart: " << k;
        ASSERT_EQ(res.value().at("id"), k);
        ASSERT_EQ(res.value().at("region"), "us");
    }

    // Validate a scan sees at least the survivingKeys
    {
        auto all = table->scan();
        std::set<std::string> scanKeys;
        for (const auto &key: all | views::keys)
        {
            scanKeys.insert(key);
        }
        for (const auto &k: survivingKeys)
        {
            ASSERT_TRUE(scanKeys.contains(k)) << "Scan missing key after restart: " << k;
        }
    }

    // Validate a simple query after restart
    try
    {
        const std::string q3 = "SELECT * FROM users WHERE region = 'us'";
        Query queryObj3 = Query::fromString(q3);
        auto rows3 = table->query(queryObj3);
        for (const auto &r: rows3)
        {
            ASSERT_TRUE(r.contains("region"));
            ASSERT_EQ(r.at("region"), "us");
        }
    }
    catch (const std::exception &ex)
    {
        FAIL() << "Query API after restart threw: " << ex.what();
    }

    // ---------------------------
    // Phase 10: post-recovery insert/delete cycles
    // ---------------------------
    cout << "--- Post-recovery insert/delete cycles on hot keys ---" << endl;
    constexpr int postCycles = 3;
    for (int cycle = 0; cycle < postCycles; ++cycle)
    {
        // Re-insert all hot keys with a new payload
        for (int i = 0; i < hotKeyCount; ++i)
        {
            const std::string &k = hotKeys[i];
            const std::string v = "post-cycle-" + std::to_string(cycle) + "-" + std::to_string(i);
            json row = {{"id", k}, {"region", "us"}, {"payload", v}};
            ASSERT_EQ(table->put(row), Status::OK);

            auto res = table->get({{"id", k}, {"region", "us"}});
            ASSERT_TRUE(res.ok());
            ASSERT_EQ(res.value().at("id"), k);
            ASSERT_EQ(res.value().at("region"), "us");
            ASSERT_EQ(res.value().at("payload"), v);
        }

        // Delete every third hot key and ensure it disappears
        for (int i = 0; i < hotKeyCount; i += 3)
        {
            const std::string &k = hotKeys[i];
            json key = {{"id", k}, {"region", "us"}};
            ASSERT_EQ(table->del(key), Status::OK);
            auto res = table->get(key);
            EXPECT_EQ(res.status(), Status::KEY_NOT_FOUND);
        }

        // Scan again and ensure non-deleted hot keys are present
        auto allAfter = table->scan();
        std::set<std::string> scanKeysAfter;
        for (const auto &key: allAfter | views::keys)
        {
            scanKeysAfter.insert(key);
        }
        for (int i = 0; i < hotKeyCount; ++i)
        {
            const std::string &k = hotKeys[i];
            if (i % 3 == 0)
            {
                ASSERT_FALSE(scanKeysAfter.contains(k));
            }
            else
            {
                ASSERT_TRUE(scanKeysAfter.contains(k));
            }
        }
    }

    cout << "=== End-to-End API Benchmark completed successfully ===" << endl;
}
