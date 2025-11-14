#pragma once
#include <cstdint>
#include <iomanip>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>
#include "tools/Metrics.h"

// MemTable key/value types
using Key = std::string;
using Value = std::string;

using ReadLock = std::shared_lock<std::shared_mutex>;
using WriteLock = std::unique_lock<std::shared_mutex>;
using namespace lsm::metrics;

struct KeyValuePair
{
    Key key;
    Value value;
    bool tombstone = false;
    std::uint64_t seqNum = 0;

    [[nodiscard]] std::string toString() const
    {
        std::ostringstream oss;
        oss << "{key: " << std::quoted(key)
                << ", value: " << std::quoted(value)
                << ", tombstone: " << (tombstone ? "true" : "false")
                << ", seqNum: " << seqNum << "}";
        return oss.str();
    }

    // --- Serialize to binary string ---
    [[nodiscard]] std::string serialize() const
    {
        std::ostringstream oss(std::ios::binary);

        auto writeString = [&](const std::string &s) {
            const std::uint64_t len = s.size();
            oss.write(reinterpret_cast<const char *>(&len), sizeof(len));
            oss.write(s.data(), static_cast<std::streamsize>(len));
        };

        writeString(key);
        writeString(value);
        oss.write(reinterpret_cast<const char *>(&tombstone), sizeof(tombstone));
        oss.write(reinterpret_cast<const char *>(&seqNum), sizeof(seqNum));

        return oss.str();
    }

    // --- Deserialize from binary string ---
    static KeyValuePair deserialize(const std::string &data)
    {
        std::istringstream iss(data, std::ios::binary);
        KeyValuePair kv;

        auto readString = [&](std::string &out) {
            std::uint64_t len = 0;
            if (!iss.read(reinterpret_cast<char *>(&len), sizeof(len))) throw std::runtime_error("Deserialize error: cannot read string length");
            out.resize(len);
            if (!iss.read(out.data(), static_cast<std::streamsize>(len))) throw std::runtime_error("Deserialize error: cannot read string data");
        };

        readString(kv.key);
        readString(kv.value);

        if (!iss.read(reinterpret_cast<char *>(&kv.tombstone), sizeof(kv.tombstone))) throw std::runtime_error("Deserialize error: cannot read tombstone");
        if (!iss.read(reinterpret_cast<char *>(&kv.seqNum), sizeof(kv.seqNum))) throw std::runtime_error("Deserialize error: cannot read seqNum");

        return kv;
    }
};

struct ValueType
{
    Value value;
    bool tombstone = false;
    std::uint64_t seqNum = 0;

    [[nodiscard]] std::string toString() const
    {
        std::ostringstream oss;
        oss << "{value: " << std::quoted(value)
                << ", tombstone: " << (tombstone ? "true" : "false")
                << ", seqNum: " << seqNum << "}";
        return oss.str();
    }

    [[nodiscard]] std::size_t size() const
    {
        return value.size() + sizeof(tombstone) + sizeof(seqNum);
    }

    // --- Serialize to binary string ---
    [[nodiscard]] std::string serialize() const
    {
        std::ostringstream oss(std::ios::binary);

        const std::uint64_t len = value.size();
        oss.write(reinterpret_cast<const char *>(&len), sizeof(len));
        oss.write(value.data(), static_cast<std::streamsize>(len));
        oss.write(reinterpret_cast<const char *>(&tombstone), sizeof(tombstone));
        oss.write(reinterpret_cast<const char *>(&seqNum), sizeof(seqNum));

        return oss.str();
    }

    // --- Deserialize from binary string ---
    static ValueType deserialize(const std::string &data)
    {
        std::istringstream iss(data, std::ios::binary);
        ValueType v;
        std::uint64_t len = 0;

        if (!iss.read(reinterpret_cast<char *>(&len), sizeof(len))) throw std::runtime_error("Deserialize error: cannot read value length");

        v.value.resize(len);
        if (!iss.read(v.value.data(), static_cast<std::streamsize>(len))) throw std::runtime_error("Deserialize error: cannot read value");

        if (!iss.read(reinterpret_cast<char *>(&v.tombstone), sizeof(v.tombstone))) throw std::runtime_error("Deserialize error: cannot read tombstone");
        if (!iss.read(reinterpret_cast<char *>(&v.seqNum), sizeof(v.seqNum))) throw std::runtime_error("Deserialize error: cannot read seqNum");

        return v;
    }

    bool operator==(const ValueType &other) const
    {
        return value == other.value && tombstone == other.tombstone && seqNum == other.seqNum;
    }
};

using MemTableMap = std::map<Key, ValueType>;
using json = nlohmann::json;

using LSN = std::uint64_t;
using TxnId = std::uint64_t;

enum class LogType : std::uint8_t
{
    BEGIN = 1,
    UPDATE = 2,
    COMMIT = 3,
    ABORT = 4,
    CLR = 5,
    CHECKPOINT = 6
};

enum class Status
{
    OK,
    ERROR,
    KEY_NOT_FOUND,
    EXISTS,
    NOT_COMMITTED,
    NOT_ABORTED,
    NOT_CHECKPOINTED,
    NOT_EMPTY,
    NOT_EMPTY_DIR,
    NOT_EMPTY_FILE,
};

template<typename T> class StatusOr
{
    Status status_;
    std::optional<T> value_;

public:
    StatusOr(const Status status) : status_(status)
    {
    }

    StatusOr(T value) : status_(Status::OK), value_(std::move(value))
    {
    }

    [[nodiscard]] bool ok() const { return status_ == Status::OK; }
    [[nodiscard]] Status status() const { return status_; }
    const T &value() const { return *value_; }
    T &value() { return *value_; }
};

struct Blob
{
    std::vector<std::uint8_t> b;
};

template<typename... Parts> static std::string makePath(std::string_view base, Parts &&... parts)
{
    static_assert(sizeof...(parts) >= 1, "makePath requires at least one path component");

    std::string path{base};

    auto append = [&](std::string_view p) {
        if (!path.empty() && path.back() != '/') path.push_back('/');
        path.append(p);
    };

    (append(std::string_view{std::forward<Parts>(parts)}), ...);

    return path;
}

// Helper macro to create tags with a component
#define LSM_METRIC_TAGS(component_id) \
[]() { \
    MetricTags tags{}; \
    tags.uuid = UUID::generate().to_string();\
    tags.component = static_cast<uint8_t>(component_id); \
    return tags; \
}()

// Generic metric update macro
#define LSM_METRIC_UPDATE(metric_type, metric_id, tags, operation) \
do { \
    if (auto* m = MetricsRegistry::instance().metric_type(metric_id, tags)) {m->operation;} \
} while(0)

#define LSM_SCOPED_TIMER(metric_id, component_id) \
do {\
    MetricTags tags{}; \
    tags.uuid = ::UUID::generate().to_string(); \
    tags.component = static_cast<uint8_t>(component_id); \
    auto* timer = ::lsm::metrics::MetricsRegistry::instance().timer(metric_id, tags); \
    ScopedTimer scopedTimer(timer); \
} while (0)

// Convenience macros for specific metric types
#define LSM_COUNTER_ADD(metric_id, component_id) \
LSM_METRIC_UPDATE(counter, metric_id, LSM_METRIC_TAGS(component_id), add())

#define LSM_COUNTER_ADD_N(metric_id, component_id, value) \
LSM_METRIC_UPDATE(counter, metric_id, LSM_METRIC_TAGS(component_id), add(value))

#define LSM_GAUGE_SET(metric_id, component_id, value) \
LSM_METRIC_UPDATE(gauge, metric_id, LSM_METRIC_TAGS(component_id), set(value))

#define LSM_HISTOGRAM_OBSERVE(metric_id, component_id, value) \
LSM_METRIC_UPDATE(histogram, metric_id, LSM_METRIC_TAGS(component_id), observe(value))

// Versions with custom tags (if you need more flexibility)
#define LSM_COUNTER_ADD_TAGS(metric_id, tags) \
LSM_METRIC_UPDATE(counter, metric_id, tags, add())

#define LSM_GAUGE_SET_TAGS(metric_id, tags, value) \
LSM_METRIC_UPDATE(gauge, metric_id, tags, set(value))
