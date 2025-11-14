#pragma once
#include <Header.h>

// Lock-free ring buffer for latencies
struct LatencyBuffer
{
    static constexpr size_t CAP = 1 << 15; // 32K samples
    std::atomic<size_t> idx{0};
    std::array<uint64_t, CAP> slots{};

    void record(const uint64_t latencyNs)
    {
        const size_t index = idx.fetch_add(1, std::memory_order_relaxed) % CAP;
        slots[index] = latencyNs;
    }

    std::vector<uint64_t> snapshot() const
    {
        const size_t n = std::min(idx.load(std::memory_order_relaxed), CAP);
        std::vector<uint64_t> v;
        v.reserve(n);
        for (size_t i = 0; i < n; i++) v.push_back(slots[i]);
        return v;
    }
};

struct ApiStats
{
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> totalLatencyNs{0};
    LatencyBuffer latencies;

    void record(const uint64_t start, const uint64_t end)
    {
        const uint64_t lat = end - start;
        count.fetch_add(1, std::memory_order_relaxed);
        totalLatencyNs.fetch_add(lat, std::memory_order_relaxed);
        latencies.record(lat);
    }
};

// Snapshot structure
struct ApiSnapshot
{
    uint64_t count;
    double avgUs;
    long double p50Us;
    long double p95Us;
    long double p99Us;
    long double maxUs;
};

class PerfMonitor
{
    std::unordered_map<std::string, std::shared_ptr<ApiStats>> stats;
    mutable std::shared_mutex mtx;

    std::thread reporter;
    std::atomic<bool> running{false};
    std::chrono::milliseconds reportInterval;

public:
    explicit PerfMonitor(std::chrono::milliseconds interval = std::chrono::milliseconds(100)) : reportInterval(interval)
    {
        running.store(true, std::memory_order_release);
        reporter = std::thread(&PerfMonitor::backgroundReporter, this);
    }

    ~PerfMonitor()
    {
        running.store(false, std::memory_order_release);
        if (reporter.joinable()) reporter.join();
    }

    // Record API call
    void record(const std::string &api, uint64_t start, uint64_t end)
    {
        const auto ptr = getOrCreate(api);
        ptr->record(start, end);
    }

    // Print a one-time report of all API stats
    void printReport() const
    {
        auto all = allSnapshots();
        std::cout << "----- Perf Report -----\n";
        for (const auto &[api, snap]: all)
        {
            std::cout << api << ": count=" << snap.count
                    << " avg=" << snap.avgUs << "us"
                    << " p50=" << snap.p50Us << "us"
                    << " p95=" << snap.p95Us << "us"
                    << " p99=" << snap.p99Us << "us"
                    << " max=" << snap.maxUs << "us\n";
        }
        std::cout << "-----------------------\n";
    }

    // Query stats for a single API
    ApiSnapshot snapshot(const std::string &api)
    {
        const auto ptr = getOrCreate(api);
        return computeSnapshot(ptr);
    }

    // Query stats for all APIs
    std::unordered_map<std::string, ApiSnapshot> allSnapshots() const
    {
        std::unordered_map<std::string, ApiSnapshot> result;
        std::shared_lock lk(mtx);
        for (const auto &[api, ptr]: stats)
        {
            result[api] = computeSnapshot(ptr);
        }
        return result;
    }

private:
    std::shared_ptr<ApiStats> getOrCreate(const std::string &api)
    { {
            std::shared_lock lk(mtx);
            const auto it = stats.find(api);
            if (it != stats.end()) return it->second;
        }
        std::unique_lock lk(mtx);
        auto &ref = stats[api];
        if (!ref) ref = std::make_shared<ApiStats>();
        return ref;
    }

    static ApiSnapshot computeSnapshot(const std::shared_ptr<ApiStats> &ptr)
    {
        const uint64_t cnt = ptr->count.load(std::memory_order_relaxed);
        const uint64_t total = ptr->totalLatencyNs.load(std::memory_order_relaxed);
        const double avg = cnt ? (total * 1.0 / cnt) / 1000.0 : 0.0;

        auto samples = ptr->latencies.snapshot();
        ranges::sort(samples);
        long double p50 = 0, p95 = 0, p99 = 0, max = 0;
        if (!samples.empty())
        {
            auto pick = [&](double quantile) {
                size_t rank = static_cast<size_t>(std::ceil(quantile * samples.size())) - 1;
                if (rank >= samples.size()) rank = samples.size() - 1;
                return static_cast<double>(samples[rank]) / 1000.0; // ns → µs
            };
            p50 = pick(0.50);
            p95 = pick(0.95);
            p99 = pick(0.99);
            max = samples.back() / 1000.0;
        }

        return {cnt, avg, p50, p95, p99, max};
    }

    void backgroundReporter() const
    {
        while (running.load(std::memory_order_acquire))
        {
            auto all = allSnapshots();
            std::cout << "----- Perf Report -----\n";
            for (auto &[api, snap]: all)
            {
                std::cout << api << ": count=" << snap.count
                        << " avg=" << snap.avgUs << "us"
                        << " p50=" << snap.p50Us << "us"
                        << " p95=" << snap.p95Us << "us"
                        << " p99=" << snap.p99Us << "us"
                        << " max=" << snap.maxUs << "us\n";
            }
            std::cout << "-----------------------\n";
            std::this_thread::sleep_for(reportInterval);
        }
    }
};
