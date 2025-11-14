#pragma once
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <nlohmann/json.hpp>

// Global configuration accessor for the engine.
//
// Now implemented as a generic recursive flattener: any JSON object/array
// field in config/default.json is flattened into key paths separated by '.'
// so callers can simply use getConfig<T>("wal.async", false) without
// needing explicit registration here.
//
// Flattening rules:
//   object: parent.child
//   array: parent.0, parent.1, ... (each element flattened further)
//   leaf: stored directly
//   Additionally, whole arrays/objects can be retrieved via getJson(path).
//
// Example JSON:
//   { "wal": { "async": true, "segmentSizeBytes": 1048576 },
//     "features": { "enableWalSharding": true, "walShardCount": 4 },
//     "bloom": { "itemCount": 100000, "falsePositiveRate": 0.01 } }
//
// Flattened keys produced:
//   wal.async
//   wal.segmentSizeBytes
//   features.enableWalSharding
//   features.walShardCount
//   bloom.itemCount
//   bloom.falsePositiveRate
//
class ConfigManager
{
public:
    static ConfigManager &instance()
    {
        static ConfigManager inst;
        return inst;
    }

    // Generic typed accessor. Returns defaultValue if a key is missing or type mismatch.
    template<typename T> T get(const std::string &name, T defaultValue) const
    {
        std::scoped_lock lk(mutex_);
        const auto it = values_.find(name);
        if (it == values_.end()) return defaultValue;
        try
        {
            return it->second.get<T>();
        }
        catch (...)
        {
            return defaultValue;
        }
    }

    // Retrieve a raw JSON node if needed (arrays / objects). Returns nullptr if absent.
    std::shared_ptr<const nlohmann::json> getJson(const std::string &name) const
    {
        std::scoped_lock lk(mutex_);
        const auto it = values_.find(name);
        if (it == values_.end()) return {};

        return std::shared_ptr<const nlohmann::json>(&it->second, [](const nlohmann::json *) {
            /* non-owning */
        });
    }

    bool exists(const std::string &name) const
    {
        std::scoped_lock lk(mutex_);
        return values_.contains(name);
    }

    // Reload the configuration file (thread-safe). Useful for live tuning.
    void reload(const std::string &file = std::string{DEFAULT_CONFIG_PATH})
    {
        std::scoped_lock lk(mutex_);
        loadUnlocked(file);
    }

private:
    ConfigManager() { loadUnlocked(std::string{DEFAULT_CONFIG_PATH}); }

    void loadUnlocked(const std::string &file)
    {
        values_.clear();
        root_ = nlohmann::json();
        try
        {
            std::ifstream in(file);
            if (!in.is_open())
            {
                return; // file absent -> empty config
            }
            in >> root_;
            flattenJson(root_, "");
        }
        catch (const std::exception &ex)
        {
            std::cerr << "ConfigManager: failed to load " << file << ": " << ex.what() << '\n';
        }
    }

    void flattenJson(const nlohmann::json &node, const std::string &prefix)
    {
        if (node.is_object())
        {
            // store the object itself for optional retrieval
            if (!prefix.empty()) values_[prefix] = node;
            for (auto it = node.begin(); it != node.end(); ++it)
            {
                const std::string childKey = prefix.empty() ? it.key() : prefix + "." + it.key();
                flattenJson(it.value(), childKey);
            }
        }
        else if (node.is_array())
        {
            // store the entire array
            if (!prefix.empty()) values_[prefix] = node;
            for (size_t i = 0; i < node.size(); ++i)
            {
                const std::string childKey = prefix.empty() ? std::to_string(i) : prefix + "." + std::to_string(i);
                flattenJson(node[i], childKey);
            }
        }
        else
        {
            // primitive leaf
            if (!prefix.empty()) values_[prefix] = node;
        }
    }

    mutable std::mutex mutex_;
    nlohmann::json root_;
    std::unordered_map<std::string, nlohmann::json> values_; // flattened leaves & container nodes
};

// Convenience helper used throughout the codebase
template<typename T> inline T getConfig(const std::string &name, T defaultValue)
{
    return ConfigManager::instance().get<T>(name, defaultValue);
}
