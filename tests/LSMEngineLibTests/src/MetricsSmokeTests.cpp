#include <gtest/gtest.h>
#include "tools/Metrics.h"

using namespace lsm::metrics;

class MetricsSmokeTest : public ::testing::Test
{
protected:
    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";

    void SetUp() override
    {
        fs::remove_all(dataDir);
        fs::create_directories(dataDir);
    }

    void TearDown() override
    {
        fs::remove_all(dataDir);
    }
};

TEST_F(MetricsSmokeTest, CountersLogIsWritten)
{
    auto &reg = MetricsRegistry::instance();
    reg.setEnabled(true);
    reg.setFlushIntervalMs(50);
    reg.setLogPath("/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/counters.log");

    MetricTags tags{};
    if (auto *c = reg.counter(MetricId::LsmReadGetCount, tags)) c->add(5);

    // Trigger a manual flush
    reg.startBackgroundFlush();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    reg.shutdown();

    std::ifstream in("/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/counters.log");
    ASSERT_TRUE(in.is_open());
    std::string line;
    bool found = false;
    while (std::getline(in, line))
    {
        if (line.find("lsm.read.get.count") != std::string::npos)
        {
            found = true;
            break;
        }
    }
    ASSERT_TRUE(found);
}
