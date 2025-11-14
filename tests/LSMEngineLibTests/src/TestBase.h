#pragma once
#include <gtest/gtest.h>
#include "Header.h"

class LSMEngineLibTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        filesystem::remove_all(dataDir);
        filesystem::create_directories(dataDir);
    }

    void TearDown() override
    {
        filesystem::remove_all(dataDir);
    }

    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";
};
