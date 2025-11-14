# HTTP server library for LSM engine
add_library(LSMHttpServerLib STATIC
        src/LSMHttpServer.cpp
)

find_package(nlohmann_json CONFIG REQUIRED)
find_package(httplib)

# Public include dirs: this library's include/ plus LSMEngineLib headers (provided by parent CMake)
target_include_directories(LSMHttpServerLib
        PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Link against engine + JSON; HTTP lib is header-only in this sketch
target_link_libraries(LSMHttpServerLib
        PUBLIC
        LSMEngineLib
        nlohmann_json::nlohmann_json
        httplib::httplib
)