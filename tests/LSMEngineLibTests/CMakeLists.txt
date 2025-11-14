include(FetchContent)
FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG main
)
FetchContent_MakeAvailable(googletest)
enable_testing()

add_executable(LSMEngineLibTests
        src/TestBase.cpp
        src/SortedRunTests.cpp
        src/SSTableManagerTests.cpp
        src/DatabaseEngineTest.cpp
        src/BloomFilterTests.cpp
        src/LSMEngineTests.cpp
        src/IntegrationTests.cpp
        src/WriteAheadLogTests.cpp
        src/StressTests.cpp
        src/FileManagerTests.cpp
        src/ConfigurationManagerTests.cpp
        src/FileSystemSerializerTests.cpp
        src/MetricsSmokeTests.cpp
)

find_package(nlohmann_json CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(benchmark CONFIG QUIET)

target_include_directories(LSMEngineLibTests PRIVATE
        ${googletest_SOURCE_DIR}/googletest/include
)
target_link_libraries(LSMEngineLibTests PRIVATE
        LSMEngineLib
        benchmark::benchmark  # from find_package
        pthread               # often needed on Unix
        nlohmann_json::nlohmann_json
        zstd::libzstd_static
        gtest gtest_main
)

if (benchmark_FOUND)
    add_executable(LSMEngineLibBenchmarks src/Benchmarks.cpp)
    target_link_libraries(LSMEngineLibBenchmarks PRIVATE LSMEngineLib benchmark::benchmark)
else ()
    message(STATUS "Google Benchmark not found; LSMEngineLibBenchmarks will not be built.")
endif ()
