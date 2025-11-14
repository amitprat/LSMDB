cmake_minimum_required(VERSION 4.0)
project(LSMEngineApp)

set(CMAKE_CXX_STANDARD 26)

# Add the static library directory
add_subdirectory(libs/LSMEngineLib)
add_subdirectory(libs/LSMThriftLib)
add_subdirectory(libs/LSMHttpServerLib)
add_subdirectory(tests/LSMEngineLibTests)

find_package(nlohmann_json CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)

# 1) Database CLI executable
add_executable(DatabaseCLIApp
        apps/DatabaseCLIApp.cpp
)

target_link_libraries(DatabaseCLIApp PRIVATE
        LSMEngineLib
        nlohmann_json::nlohmann_json
        zstd::libzstd_static
)

# 2) Example application (StudentDB demo)
add_executable(ExampleApp
        apps/ExampleApp.cpp
)

target_link_libraries(ExampleApp PRIVATE
        LSMEngineLib
        nlohmann_json::nlohmann_json
        zstd::libzstd_static
)

# 3) Thrift server executable
add_executable(ThriftServerApp
        apps/ThriftServerApp.cpp
)

target_link_libraries(ThriftServerApp PRIVATE
        LSMEngineLib
        LSMThriftLib
        nlohmann_json::nlohmann_json
        zstd::libzstd_static
)

# 4) Thrift client executable
add_executable(ThriftClientApp
        apps/ThriftClientApp.cpp
)

target_link_libraries(ThriftClientApp PRIVATE
        LSMThriftLib
        nlohmann_json::nlohmann_json
)


# 5) Main executable
add_executable(Main
        apps/Main.cpp
)

# 6) HTTP server executable
add_executable(HttpServerApp
        apps/HttpServerApp.cpp
)

target_link_libraries(HttpServerApp PRIVATE
        LSMHttpServerLib
        LSMEngineLib
        nlohmann_json::nlohmann_json
)

# 7) HTTP benchmark client executable
add_executable(BenchmarkHttpClientApp
        apps/BenchmarkHttpClientApp.cpp
)

target_link_libraries(BenchmarkHttpClientApp PRIVATE
        LSMHttpServerLib
        LSMEngineLib
        nlohmann_json::nlohmann_json
)

# Copy config file
set(CONFIG_SRC ${CMAKE_SOURCE_DIR}/config/default.json)
set(CONFIG_DST ${CMAKE_BINARY_DIR}/config/settings.config)

file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/config)

configure_file(
    ${CONFIG_SRC}
    ${CONFIG_DST}
    COPYONLY
)
