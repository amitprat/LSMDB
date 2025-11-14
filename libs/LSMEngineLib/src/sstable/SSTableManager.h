#pragma once
#include <Header.h>

#include <ranges>
#include "ISSTableManager.h"
#include "bloom/BloomFilter.h"
#include "config/ConfigManager.h"
#include "database/DatabaseConfiguration.h"
#include "fs/FileManager.h"
#include "fs/FileSystemSerializer.h"
#include "sstable/SortedRun.h"

class SSTableManager final : public ISSTableManager
{
public:
    explicit SSTableManager(const std::string &dataDir,
                            const DatabaseConfiguration &cfg) : blockSize(cfg.blockSize),
                                                                maxLevels(cfg.maxLevels),
                                                                maxRunsPerLevel(cfg.maxRunsPerLevel)
    {
        LOG(LogLevel::Info, "SSTableManager Init.");

        ssTableDir_ = makePath(dataDir, SSTABLE_FOLDER);
        sortedRunDir_ = makePath(ssTableDir_, SORTEDRUN_FOLDER);

        filesystem::create_directories(ssTableDir_);
        filesystem::create_directories(sortedRunDir_);

        manifestFile_ = makePath(ssTableDir_, SSTABLE_MANIFEST_FILE);

        level0CompactionTrigger_ = getConfig<uint32_t>(ConfigNames::COMPACTION_LEVEL0_FILE_NUM_COMPACTION_TRIGGER,
                                                       static_cast<uint32_t>(cfg.maxRunsPerLevel));

        // Initialize IO and cache
        if (cfg.sstableFormat == SSTableFormat::BINARY) sstableIO_ = std::make_shared<BinarySSTableIO>();
        else sstableIO_ = std::make_shared<JSONSSTableIO>();
        sharedBlockCache_ = std::make_shared<BlockCache<SortedRun::DataBlock>>();

        // Allocate metadata storage
        runMetadata_.resize(maxLevels);
        runs_.resize(maxLevels);
        levelMetadataCache_.resize(maxLevels);

        // Load state
        if (!loadManifestNoLock())
        {
            LOG(LogLevel::Info, "Manifest not found, loading from files");
            loadExistingSSTablesNoLock();
            rebuildAllBloomsNoLock();
            (void) saveManifestNoLock();
        }
        else
        {
            LOG(LogLevel::Info, "Manifest loaded successfully");
            if (!verifyAllRuns())
            {
                LOG(LogLevel::Warn, "Some runs failed verification, rebuilding.");
                rebuildAllBloomsNoLock();
                (void) saveManifestNoLock();
            }
        }

        // Initialize level metadata cache
        refreshLevelMetadataCacheNoLock();
    }

    std::string addSortedRun(const MemTableMap &entries) override
    {
        LOG(LogLevel::Info, "Adding sorted run with {} entries", entries.size());

        // Create run outside lock
        const auto run = createSortedRun(entries, 0);
        if (!run) throw std::runtime_error("Failed to create sorted run");

        // Build bloom outside lock
        auto bloom = std::make_shared<BloomFilter<Key>>();
        for (const auto &key: entries | views::keys)
        {
            bloom->insert(key);
        }

        // Prepare metadata
        const auto ts = static_cast<uint64_t>(std::chrono::system_clock::now().time_since_epoch().count());
        const auto filePath = run->file();
        RunMetadata meta{
            .file = filePath,
            .minKey = run->minKey(),
            .maxKey = run->maxKey(),
            .level = 0,
            .bloomFile = filePath + ".bloom",
            .bloom = std::move(bloom),
            .fileSize = std::filesystem::file_size(filePath),
            .timestamp = ts
        };

        // Save bloom outside lock
        if (!meta.saveBloom(ssTableDir_))
        {
            LOG(LogLevel::Warn, "Failed to save bloom for {}", filePath);
        }

        bool needsCompaction = false; {
            WriteLock lock(metadataMutex_);
            runMetadata_[0].push_back(std::move(meta));
            runs_[0].push_back(run);

            // Invalidate cache for level 0
            levelMetadataCache_[0].reset();

            needsCompaction = runMetadata_[0].size() > level0CompactionTrigger_;
        }

        // Save manifest outside critical section
        (void) saveManifest();

        if (needsCompaction)
        {
            compact();
        }

        return filePath;
    }

    ValueType get(const Key &key) const override
    {
        LOG(LogLevel::Info, "Getting key: {}", key);

        ReadLock lock(metadataMutex_);

        // Search level by level (newest first)
        for (size_t lvl = 0; lvl < runMetadata_.size(); ++lvl)
        {
            // Quick level range check
            const auto levelMeta = getLevelMetadataNoLock(lvl);
            if (key < levelMeta.minKey || key > levelMeta.maxKey) continue;

            // Check level bloom if available - CRITICAL FIX: ensure bloom is populated
            if (levelMeta.mergedBloom && !levelMeta.mergedBloom->possiblyContains(key))
            {
                LOG(LogLevel::Debug, "Level {} bloom filter rejected key {}", lvl, key);
                continue;
            }

            // Search runs in reverse (newest first)
            const auto &levelRuns = runMetadata_[lvl];
            for (const auto &meta: std::ranges::reverse_view(levelRuns))
            {
                // Range check
                if (key < meta.minKey || key > meta.maxKey) continue;

                // Bloom check - CRITICAL FIX: always check bloom if loaded
                if (meta.bloom)
                {
                    if (!meta.bloom->possiblyContains(key))
                    {
                        LOG(LogLevel::Debug, "Run bloom filter rejected key {} for {}", key, meta.file);
                        continue;
                    }
                }
                else
                {
                    // Try to load bloom on-demand
                    LOG(LogLevel::Debug, "Lazy loading bloom for {}", meta.file);
                    if (const_cast<RunMetadata &>(meta).loadBloom(ssTableDir_))
                    {
                        if (meta.bloom && !meta.bloom->possiblyContains(key))
                        {
                            LOG(LogLevel::Debug, "Lazy-loaded bloom rejected key {} for {}", key, meta.file);
                            continue;
                        }
                    }
                }

                // Find the actual run and query it
                const auto runIt = ranges::find_if(runs_[lvl], [&](const auto &r) { return r && r->file() == meta.file; });
                if (runIt != runs_[lvl].end())
                {
                    try
                    {
                        return (*runIt)->get(key);
                    }
                    catch (const KeyNotFound &)
                    {
                        // Continue to the next run
                    }
                }
            }
        }

        throw KeyNotFound(key);
    }

    bool contains(const Key &key) const override
    {
        try
        {
            (void) get(key);
            return true;
        }
        catch (const KeyNotFound &)
        {
            return false;
        }
    }

    MemTableMap rangeScan(const Key &startKey, const Key &endKey) const override
    {
        ReadLock lock(metadataMutex_);

        MemTableMap merged;
        for (size_t lvl = 0; lvl < runMetadata_.size(); ++lvl)
        {
            const auto levelMeta = getLevelMetadataNoLock(lvl);
            if (levelMeta.maxKey < startKey || levelMeta.minKey > endKey)
            {
                continue;
            }

            const auto &levelMetadata = runMetadata_[lvl];
            const auto &levelRuns = runs_[lvl];
            const size_t runCount = std::min(levelMetadata.size(), levelRuns.size());
            for (size_t i = 0; i < runCount; ++i)
            {
                const auto &meta = levelMetadata[i];
                if (meta.maxKey < startKey || meta.minKey > endKey) continue;

                if (levelRuns[i])
                {
                    auto memTable = levelRuns[i]->rangeScan(startKey, endKey);
                    for (auto &[k, v]: memTable)
                    {
                        merged.insert_or_assign(k, std::move(v));
                    }
                }
            }
        }
        return merged;
    }

    MemTableMap scan() const override
    {
        ReadLock lock(metadataMutex_);

        MemTableMap merged;
        for (const auto &lvl: runs_)
        {
            for (const auto &run: lvl)
            {
                if (!run) continue;
                for (auto &[k, v]: run->scan())
                {
                    merged.insert_or_assign(k, std::move(v));
                }
            }
        }
        return merged;
    }

    void compact() override
    {
        for (size_t lvl = 0; lvl + 1 < maxLevels; ++lvl)
        {
            if (compactLevel(lvl))
            {
                break;
            }
        }
    }

    bool compactLevel(size_t level) override
    {
        // Phase 1: Determine what to compact (with read lock)
        std::vector<RunMetadata> toCompact;
        std::vector<size_t> overlapIndices;
        Key minKey = MAX_KEY, maxKey = MIN_KEY;
        MemTableMap merged; {
            ReadLock readLock(metadataMutex_);

            if (level + 1 >= runMetadata_.size() || runMetadata_[level].size() <= maxRunsPerLevel)
            {
                return false;
            }

            constexpr size_t kToCompact = 2;
            if (runMetadata_[level].size() < kToCompact) return false;

            // Copy metadata for runs to compact
            toCompact.assign(runMetadata_[level].begin(), runMetadata_[level].begin() + kToCompact);

            // Calculate key range
            for (const auto &meta: toCompact)
            {
                minKey = std::min(minKey, meta.minKey);
                maxKey = std::max(maxKey, meta.maxKey);
            }

            // Find overlapping runs in the next level
            for (size_t i = 0; i < runMetadata_[level + 1].size(); ++i)
            {
                const auto &meta = runMetadata_[level + 1][i];
                if (meta.maxKey >= minKey && meta.minKey <= maxKey)
                {
                    overlapIndices.push_back(i);
                }
            }
        }

        // Phase 2: Read and merge data (outside lock)
        {
            ReadLock readLock(metadataMutex_);

            // Merge current level runs
            for (const auto &meta: toCompact)
            {
                const auto runIt = ranges::find_if(runs_[level], [&](const auto &r) { return r && r->file() == meta.file; });
                if (runIt != runs_[level].end())
                {
                    auto memTable = (*runIt)->scan();
                    for (auto &[k, v]: memTable)
                    {
                        merged.insert_or_assign(k, std::move(v));
                    }
                }
            }

            // Merge overlapping runs from the next level
            for (size_t idx: overlapIndices)
            {
                if (idx >= runMetadata_[level + 1].size()) continue;

                const auto &meta = runMetadata_[level + 1][idx];
                const auto runIt = ranges::find_if(runs_[level + 1], [&](const auto &r) { return r && r->file() == meta.file; });
                if (runIt != runs_[level + 1].end())
                {
                    auto memTable = (*runIt)->scan();
                    for (auto &[k, v]: memTable)
                    {
                        merged.insert_or_assign(k, std::move(v));
                    }
                }
            }
        }

        // Phase 3: Create a new run (outside lock)
        auto newRun = createSortedRun(merged, level + 1);
        if (!newRun)
        {
            LOG(LogLevel::Error, "Failed to create compacted run");
            return false;
        }

        // Build bloom outside lock
        auto newBloom = std::make_shared<BloomFilter<Key>>();
        for (const auto &key: merged | views::keys)
        {
            newBloom->insert(key);
        }

        // Prepare new metadata
        RunMetadata newMeta{
            .file = newRun->file(),
            .minKey = newRun->minKey(),
            .maxKey = newRun->maxKey(),
            .level = level + 1,
            .bloomFile = newRun->file() + ".bloom",
            .bloom = std::move(newBloom),
            .fileSize = std::filesystem::file_size(newRun->file()),
            .timestamp = static_cast<uint64_t>(std::chrono::system_clock::now().time_since_epoch().count())
        };

        // Save bloom outside lock
        if (!newMeta.saveBloom(ssTableDir_))
        {
            LOG(LogLevel::Warn, "Failed to save bloom for compacted run");
        }

        // Phase 4: Update metadata atomically (with write lock)
        std::vector<std::string> filesToDelete;
        bool needsMoreCompaction = false; {
            WriteLock writeLock(metadataMutex_);

            // Collect files to delete
            for (const auto &meta: toCompact)
            {
                filesToDelete.push_back(meta.file);
                if (!meta.bloomFile.empty()) filesToDelete.push_back(meta.bloomFile);
            }
            for (size_t idx: overlapIndices)
            {
                if (idx < runMetadata_[level + 1].size())
                {
                    filesToDelete.push_back(runMetadata_[level + 1][idx].file);
                    if (!runMetadata_[level + 1][idx].bloomFile.empty())
                    {
                        filesToDelete.push_back(runMetadata_[level + 1][idx].bloomFile);
                    }
                }
            }

            // Update metadata structures
            runMetadata_[level].erase(runMetadata_[level].begin(), runMetadata_[level].begin() + toCompact.size());
            runs_[level].erase(runs_[level].begin(), runs_[level].begin() + toCompact.size());

            // Remove overlaps from the next level (in reverse to maintain indices)
            for (const auto idx: std::ranges::reverse_view(overlapIndices))
            {
                if (idx < runMetadata_[level + 1].size())
                {
                    runMetadata_[level + 1].erase(runMetadata_[level + 1].begin() + idx);
                }
                if (idx < runs_[level + 1].size())
                {
                    runs_[level + 1].erase(runs_[level + 1].begin() + idx);
                }
            }

            // Add a new run
            runMetadata_[level + 1].push_back(std::move(newMeta));
            runs_[level + 1].push_back(newRun);

            // Invalidate caches
            levelMetadataCache_[level].reset();
            levelMetadataCache_[level + 1].reset();

            needsMoreCompaction = runMetadata_[level].size() > maxRunsPerLevel;
        }

        // Phase 5: Persist and cleanup (outside lock)
        (void) saveManifest();

        for (const auto &file: filesToDelete)
        {
            try
            {
                if (std::filesystem::exists(file))
                {
                    std::filesystem::remove(file);
                }
            }
            catch (const std::exception &e)
            {
                LOG(LogLevel::Warn, "Failed to delete {}: {}", file, e.what());
            }
        }

        return needsMoreCompaction;
    }

    std::vector<std::vector<std::shared_ptr<SortedRun>>> getLevels() const override
    {
        ReadLock lock(metadataMutex_);
        return runs_;
    }

    std::vector<std::string> getSegmentFiles() const override
    {
        ReadLock lock(metadataMutex_);

        std::vector<std::string> out;
        out.reserve(runMetadata_.size() * 10); // Pre-allocate

        for (const auto &levelMeta: runMetadata_)
        {
            for (const auto &meta: levelMeta)
            {
                out.push_back(meta.file);
            }
        }
        return out;
    }

    uint32_t getMaxLevels() const override
    {
        return maxLevels.load(memory_order::relaxed);
    }

    void printLayout() const override
    {
        ReadLock lock(metadataMutex_);
        std::cout << "SSTable layout:\n";

        for (size_t i = 0; i < runMetadata_.size(); ++i)
        {
            const auto levelMeta = getLevelMetadataNoLock(i);
            std::cout << " Level " << i << ": " << runMetadata_[i].size()
                    << " runs [min=" << levelMeta.minKey
                    << ", max=" << levelMeta.maxKey
                    << ", total_size=" << levelMeta.totalSize << " bytes]\n";

            for (size_t j = 0; j < runMetadata_[i].size(); ++j)
            {
                const auto &meta = runMetadata_[i][j];
                std::cout << "  - " << fs::path(meta.file).filename().string()
                        << " [min=" << meta.minKey
                        << ", max=" << meta.maxKey
                        << ", size=" << meta.fileSize << " bytes";

                if (j < runs_[i].size() && runs_[i][j])
                {
                    std::cout << ", blocks=" << runs_[i][j]->blocks().size();
                }

                std::cout << ", bloom=" << (meta.bloom ? "loaded" : "unloaded")
                        << "]\n";
            }
        }
    }

    [[nodiscard]] std::vector<LevelDebugInfo> debugLayout(const bool includeBlocks = true) const override
    {
        ReadLock lock(metadataMutex_);
        std::vector<LevelDebugInfo> out;
        out.reserve(runMetadata_.size());

        for (size_t lvl = 0; lvl < runMetadata_.size(); ++lvl)
        {
            LevelDebugInfo info;
            info.level = lvl;

            const auto levelMeta = getLevelMetadataNoLock(lvl);
            info.levelMinKey = levelMeta.minKey;
            info.levelMaxKey = levelMeta.maxKey;

            const auto &levelRuns = runs_[lvl];
            info.runs.reserve(levelRuns.size());

            for (const auto &run: levelRuns)
            {
                if (!run) continue;
                info.runs.push_back(run->debugInfo(includeBlocks));
            }

            out.push_back(std::move(info));
        }
        return out;
    }

private:
    // Compute level metadata on-demand with caching
    LevelMetadata getLevelMetadataNoLock(const size_t lvl) const
    {
        // Check cache first
        if (lvl < levelMetadataCache_.size() && levelMetadataCache_[lvl])
        {
            return *levelMetadataCache_[lvl];
        }

        // Compute from run metadata
        LevelMetadata meta;
        if (lvl >= runMetadata_.size()) return meta;

        for (const auto &runMeta: runMetadata_[lvl])
        {
            meta.minKey = std::min(meta.minKey, runMeta.minKey);
            meta.maxKey = std::max(meta.maxKey, runMeta.maxKey);
            meta.totalSize += runMeta.fileSize;
            meta.runCount++;

            // BUILD MERGED BLOOM - CRITICAL FIX
            if (runMeta.bloom)
            {
                if (!meta.mergedBloom)
                {
                    meta.mergedBloom = std::make_shared<BloomFilter<Key>>();
                }
                meta.mergedBloom->merge(*runMeta.bloom);
            }
        }

        if (meta.minKey == MAX_KEY) meta.minKey = MIN_KEY;
        if (meta.maxKey == MIN_KEY) meta.maxKey = MAX_KEY;

        // Cache it
        if (lvl < levelMetadataCache_.size())
        {
            levelMetadataCache_[lvl] = std::make_shared<LevelMetadata>(meta);
        }

        return meta;
    }

    void refreshLevelMetadataCacheNoLock() const
    {
        for (size_t i = 0; i < runMetadata_.size(); ++i)
        {
            if (!runMetadata_[i].empty())
            {
                (void) getLevelMetadataNoLock(i); // Populate cache
            }
        }
    }

    void rebuildAllBloomsNoLock()
    {
        for (size_t lvl = 0; lvl < runMetadata_.size(); ++lvl)
        {
            for (auto &meta: runMetadata_[lvl])
            {
                // Try to load from the disk first
                if (meta.loadBloom(ssTableDir_))
                {
                    LOG(LogLevel::Debug, "Loaded bloom from disk for {}", meta.file);
                    continue;
                }

                // Rebuild from run data if a load failed
                LOG(LogLevel::Info, "Rebuilding bloom for {}", meta.file);
                const auto runIt = ranges::find_if(runs_[lvl], [&](const auto &r) { return r && r->file() == meta.file; });

                if (runIt != runs_[lvl].end())
                {
                    meta.bloom = std::make_shared<BloomFilter<Key>>();
                    try
                    {
                        auto data = (*runIt)->scan();
                        for (const auto &key: data | views::keys)
                        {
                            meta.bloom->insert(key);
                        }

                        if (!meta.saveBloom(ssTableDir_))
                        {
                            LOG(LogLevel::Error, "Failed to save rebuilt bloom for {}", meta.file);
                        }
                    }
                    catch (const std::exception &e)
                    {
                        LOG(LogLevel::Error, "Failed to rebuild bloom for {}: {}", meta.file, e.what());
                    }
                }
            }
        }
    }

    bool saveManifest() const
    {
        ReadLock lock(metadataMutex_);
        return saveManifestNoLock();
    }

    bool saveManifestNoLock() const
    {
        try
        {
            nlohmann::json root;
            root["version"] = 2;

            nlohmann::json levelsJson = nlohmann::json::array();
            for (const auto &levelMeta: runMetadata_)
            {
                nlohmann::json levelArray = nlohmann::json::array();
                for (const auto &meta: levelMeta)
                {
                    nlohmann::json j;
                    j["file"] = fs::path(meta.file).filename().string();
                    j["minKey"] = meta.minKey;
                    j["maxKey"] = meta.maxKey;
                    j["bloomFile"] = fs::path(meta.bloomFile).filename().string();
                    j["fileSize"] = meta.fileSize;
                    j["timestamp"] = meta.timestamp;
                    levelArray.push_back(j);
                }
                levelsJson.push_back(levelArray);
            }
            root["levels"] = levelsJson;

            const std::string data = root.dump();
            return atomicWriteFile(manifestFile_, data);
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "saveManifest failed: {}", e.what());
            return false;
        }
    }

    bool loadManifestNoLock()
    {
        try
        {
            if (!std::filesystem::exists(manifestFile_))
            {
                LOG(LogLevel::Info, "Manifest file does not exist");
                return false;
            }

            storage::FileManager fm(manifestFile_, storage::FileOpenMode::CACHED, storage::FileType::INDEX_FILE);
            fm.openForRead();

            const auto sz = fm.size();
            if (sz == 0)
            {
                LOG(LogLevel::Warn, "Manifest file is empty");
                return false;
            }

            const fsser::FileReader reader(fm);
            std::vector<char> buf(sz);
            reader.readAt(buf.data(), sz, 0);

            auto root = nlohmann::json::parse(std::string(buf.data(), sz));
            if (!root.contains("levels"))
            {
                LOG(LogLevel::Error, "Manifest missing 'levels' field");
                return false;
            }

            const auto &levelsJson = root["levels"];

            for (size_t lvl = 0; lvl < levelsJson.size() && lvl < maxLevels; ++lvl)
            {
                for (const auto &j: levelsJson[lvl])
                {
                    const std::string fname = j["file"].get<std::string>();
                    const std::string fullPath = (std::filesystem::path(sortedRunDir_) / fname).string();

                    // Verify file exists
                    if (!std::filesystem::exists(fullPath))
                    {
                        LOG(LogLevel::Error, "Missing SSTable file: {}", fullPath);
                        return false;
                    }

                    RunMetadata meta;
                    meta.file = fullPath;
                    meta.minKey = j["minKey"].get<Key>();
                    meta.maxKey = j["maxKey"].get<Key>();
                    meta.level = lvl;

                    if (j.contains("bloomFile"))
                    {
                        const std::string bloomFname = j["bloomFile"].get<std::string>();
                        meta.bloomFile = (std::filesystem::path(ssTableDir_) / bloomFname).string();
                    }
                    else
                    {
                        meta.bloomFile = fullPath + ".bloom";
                    }

                    if (j.contains("fileSize")) meta.fileSize = j["fileSize"];
                    if (j.contains("timestamp")) meta.timestamp = j["timestamp"];

                    // Load run
                    auto run = std::make_shared<SortedRun>(sortedRunDir_, fname, lvl, blockSize, sstableIO_, sharedBlockCache_);
                    run->loadExistingSegment();

                    // Eagerly load bloom - CRITICAL FIX
                    if (!meta.loadBloom(ssTableDir_))
                    {
                        LOG(LogLevel::Warn, "Failed to load bloom for {}, will rebuild", fullPath);
                    }
                    else
                    {
                        LOG(LogLevel::Debug, "Successfully loaded bloom for {}", fullPath);
                    }

                    runMetadata_[lvl].push_back(std::move(meta));
                    runs_[lvl].push_back(run);
                }
            }

            LOG(LogLevel::Info, "Loaded manifest with {} levels", runMetadata_.size());
            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "loadManifest failed: {}", e.what());
            return false;
        }
    }

    void loadExistingSSTablesNoLock()
    {
        namespace fs = std::filesystem;
        const std::regex pattern(R"(sortedrun_level(\d+)_(\d+)_(\d+)\.sst)");

        std::vector<std::tuple<size_t, std::string, std::shared_ptr<SortedRun>>> foundRuns;
        for (const auto &e: fs::directory_iterator(sortedRunDir_))
        {
            if (!e.is_regular_file()) continue;

            const auto fname = e.path().filename().string();
            std::smatch match;

            if (std::regex_match(fname, match, pattern))
            {
                const size_t lvl = std::stoul(match[1]);

                try
                {
                    auto run = std::make_shared<SortedRun>(sortedRunDir_, fname, lvl, blockSize, sstableIO_, sharedBlockCache_);
                    run->loadExistingSegment();

                    foundRuns.emplace_back(lvl, e.path().string(), run);
                }
                catch (const std::exception &ex)
                {
                    LOG(LogLevel::Warn, "Failed to load {}: {}", fname, ex.what());
                }
            }
        }

        for (auto &[lvl, path, run]: foundRuns)
        {
            RunMetadata meta{
                .file = path,
                .minKey = run->minKey(),
                .maxKey = run->maxKey(),
                .level = lvl,
                .bloomFile = path + ".bloom"
            };

            if (std::filesystem::exists(path))
            {
                meta.fileSize = std::filesystem::file_size(path);
            }

            runMetadata_[lvl].push_back(std::move(meta));
            runs_[lvl].push_back(run);
        }
    }

    bool verifyAllRuns() const
    {
        for (const auto &lvl: runMetadata_)
        {
            for (const auto &meta: lvl)
            {
                if (!std::filesystem::exists(meta.file))
                {
                    LOG(LogLevel::Error, "Missing file: {}", meta.file);
                    return false;
                }

                if (meta.minKey > meta.maxKey)
                {
                    LOG(LogLevel::Error, "Invalid key range in {}", meta.file);
                    return false;
                }
            }
        }
        return true;
    }

    std::shared_ptr<SortedRun> createSortedRun(const MemTableMap &entries, size_t level) const
    {
        try
        {
            auto run = std::make_shared<SortedRun>(sortedRunDir_, level, blockSize, sstableIO_, sharedBlockCache_);
            run->write(entries);
            return run;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "createSortedRun failed: {}", e.what());
            return nullptr;
        }
    }

    static bool atomicWriteFile(const std::string &path, const std::string &data)
    {
        try
        {
            const auto tmp = path + ".tmp";
            storage::FileManager fm(tmp, storage::FileOpenMode::CACHED, storage::FileType::TEMP_FILE);
            fm.openForWrite(false, true);

            fsser::FileWriter writer(fm);
            if (!data.empty()) writer.appendRaw(data.data(), data.size());
            writer.flush();

            std::filesystem::rename(tmp, path);

            return true;
        }
        catch (const std::exception &e)
        {
            LOG(LogLevel::Error, "atomicWriteFile failed: {}", e.what());
            return false;
        }
    }

private:
    std::string ssTableDir_;
    std::string sortedRunDir_;
    std::string manifestFile_;

    atomic<size_t> blockSize;
    atomic<size_t> maxLevels;
    atomic<size_t> maxRunsPerLevel;
    atomic<uint32_t> level0CompactionTrigger_;

    std::shared_ptr<ISSTableIO> sstableIO_;
    std::shared_ptr<BlockCache<SortedRun::DataBlock>> sharedBlockCache_;

    // Core data structures
    mutable std::shared_mutex metadataMutex_;
    std::vector<std::vector<RunMetadata>> runMetadata_; // Single source of truth
    std::vector<std::vector<std::shared_ptr<SortedRun>>> runs_; // Parallel structure for actual runs

    // Cached computed metadata (mutable for lazy computation in const methods)
    mutable std::vector<std::shared_ptr<LevelMetadata>> levelMetadataCache_;
};
