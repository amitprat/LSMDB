# Thrift-generated sources
file(GLOB THRIFT_SRCS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/gen-cpp/*.cpp"
)

# Define the static library for Thrift bindings and server helper
add_library(LSMThriftLib STATIC
        ${THRIFT_SRCS}
        src/Server.cpp
)

# Thrift dependency
find_package(thrift REQUIRED CONFIG)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)

include_directories(gen-cpp)

# Include directories for generated Thrift headers + LSMEngineLib headers
target_include_directories(LSMThriftLib
        PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/gen-cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Link Thrift and engine dependencies into the library
target_link_libraries(LSMThriftLib
        PUBLIC
        LSMEngineLib
        thrift::thrift
        nlohmann_json::nlohmann_json
        zstd::libzstd_static
)
