#pragma once
#include <Header.h>
#include "PerfCounter.h"

class ScopedApiTimer
{
    PerfMonitor &monitor;
    std::string apiName;
    uint64_t startNs;

public:
    ScopedApiTimer(PerfMonitor &c, std::string api) : monitor(c), apiName(std::move(api)), startNs(nowNs())
    {
    }

    ~ScopedApiTimer()
    {
        const uint64_t endNs = nowNs();
        monitor.record(apiName, startNs, endNs);
    }
};

#define PERF_API(counter, api) ScopedApiTimer timer_##__LINE__(counter, api)
