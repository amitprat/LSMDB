add_library(LSMEngineLib STATIC
        # Header
        src/Header.h

        # Common
        src/Types.h
        src/Constants.h

        # CLI
        src/cli/Tests.h
        src/cli/Tests.cpp
        src/cli/DatabaseEngineCLI.h

        # Database
        src/database/DatabaseConfiguration.h
        src/database/DatabaseEngine.h
        src/database/Database.h
        src/database/Table.h
        src/database/Schema.h
        src/database/MockLSM.h
        src/database/MockWAL.h

        # LSM
        src/lsm/LSMEngine.h
        src/lsm/MemTable.h

        # WAL
        src/wal/WriteAheadLog.h

        # Logger
        src/logger/BufferedAsyncLogger.h
        src/logger/Logger.h

        # SSTable
        src/sstable/SSTableAccessMgr.h
        src/sstable/SortedRun.h
        src/sstable/SSTableManager.h
        src/sstable/SSTableIO.h
        src/sstable/HotKeyCache.h

        # Tools
        src/tools/ScopedAPITimer.h
        src/tools/LatencyHistogram.h
        src/tools/Metrics.cpp
        src/tools/Metrics.h

        # Bloom Filter
        src/bloom/BloomFilter.h

        # Exception
        src/exception/Exceptions.h

        # Query
        src/query/parser/MiniQueryParser.h

        # Example: StudentDB
        examples/StudentDB.h

        # File System
        src/fs/Buffer.h
        src/fs/FileSystemSerializer.h
        src/wal/IWriteAheadLog.h
        src/wal/WriteAheadLogIO.h
        src/config/ConfigurationConstants.h
        src/Guid.h
        src/sstable/ISSTableManager.h
        #src/fs/SSTableMetadataWriter.h
)

# --- Dependencies for LSMEngine ---
find_package(nlohmann_json CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)

# Link dependencies
target_link_libraries(LSMEngineLib PRIVATE
        nlohmann_json::nlohmann_json
        zstd::libzstd_static
)
# Precompiled header
target_precompile_headers(LSMEngineLib PRIVATE src/Header.h)

# Include directories
target_include_directories(LSMEngineLib PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/examples
)