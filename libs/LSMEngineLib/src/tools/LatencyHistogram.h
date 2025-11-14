#pragma once
#include <Header.h>

struct LatencyHistogram
{
    static constexpr int MAX_BUCKETS = 10000; // up to 10ms if each bucket = 1us
    std::array<std::atomic<long long>, MAX_BUCKETS> buckets{};

    void record(const long long latencyUs)
    {
        const int idx = (latencyUs < MAX_BUCKETS) ? latencyUs : MAX_BUCKETS - 1;
        buckets[idx].fetch_add(1, std::memory_order_relaxed);
    }

    long long percentile(double p) const
    {
        long long total = 0;
        for (auto &b: buckets) total += b.load();

        const double threshold = total * p;
        double cumulative = 0;
        for (int i = 0; i < MAX_BUCKETS; i++)
        {
            cumulative += buckets[i].load();
            if (cumulative >= threshold) return i; // return microseconds
        }
        return MAX_BUCKETS - 1;
    }
};
