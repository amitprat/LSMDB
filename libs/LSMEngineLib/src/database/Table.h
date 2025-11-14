#pragma once
#include <Header.h>
#include "Schema.h"
#include "lsm/LSMEngine.h"
#include "query/parser/MiniQueryParser.h"
#include "wal/WriteAheadLog.h"

class ITable
{
public:
    virtual ~ITable() = default;

    [[nodiscard]] virtual const TableSchema &getSchema() const = 0;

    [[nodiscard]] virtual const std::string &getName() const = 0;

    [[nodiscard]] virtual Status put(const nlohmann::json &row) const = 0;

    [[nodiscard]] virtual Status put(const Key &key, const Value &value) const = 0;

    [[nodiscard]] virtual Status del(const nlohmann::json &row) const = 0;

    [[nodiscard]] virtual Status del(const Key &key) const = 0;

    [[nodiscard]] virtual StatusOr<nlohmann::json> get(const nlohmann::json &keyObj) const = 0;

    [[nodiscard]] virtual StatusOr<Value> get(const Key &key) const = 0;

    [[nodiscard]] virtual std::vector<nlohmann::json> rangeScan(const nlohmann::json &startKeyObj,
                                                                const nlohmann::json &endKeyObj) const = 0;

    [[nodiscard]] virtual std::vector<Value> rangeScan(const Key &startKey, const Key &endKey) const = 0;

    [[nodiscard]] virtual MemTableMap scan() = 0;

    [[nodiscard]] virtual std::vector<nlohmann::json> query(const Query &q) = 0;

    virtual void flush() = 0;

    virtual void compact() = 0;
};

class Table final : public ITable
{
public:
    Table(const std::string &databaseDir,
          const std::string &name,
          const TableSchema &schema,
          const DatabaseConfiguration &databaseConfiguration) : tableDir(makePath(databaseDir, name)),
                                                                name(name),
                                                                schema(schema)
    {
        this->lsm = std::make_shared<LSMEngine>(tableDir, databaseConfiguration);
    }

    [[nodiscard]] const TableSchema &getSchema() const override { return schema; }
    [[nodiscard]] const std::string &getName() const override { return name; }

    [[nodiscard]] Status put(const nlohmann::json &row) const override
    {
        lsm->put(makePrimaryKey(row), row.dump());
        return Status::OK;
    }

    [[nodiscard]] Status put(const Key &key, const Value &value) const override
    {
        lsm->put(key, value);
        return Status::OK;
    }

    [[nodiscard]] Status del(const nlohmann::json &row) const override
    {
        const std::string key = makePrimaryKey(row);

        try
        {
            const auto keyValuePair = lsm->get(key);
        }
        catch (KeyNotFound &)
        {
            LOG(LogLevel::Info, "Key not found: {}", key);
            return Status::KEY_NOT_FOUND;
        }

        lsm->del(key);

        return Status::OK;
    }

    [[nodiscard]] Status del(const Key &key) const override
    {
        try
        {
            const auto keyValuePair = lsm->get(key);
        }
        catch (KeyNotFound &)
        {
            return Status::KEY_NOT_FOUND;
        }

        lsm->del(key);

        return Status::OK;
    }

    [[nodiscard]] StatusOr<nlohmann::json> get(const nlohmann::json &keyObj) const override
    {
        try
        {
            ValueType value = lsm->get(makePrimaryKey(keyObj));
            return json::parse(value.value);
        }
        catch (KeyNotFound &)
        {
            return Status::KEY_NOT_FOUND;
        }
        catch (KeyDeletedException &)
        {
            return Status::KEY_NOT_FOUND;
        }
    }

    [[nodiscard]] StatusOr<Value> get(const Key &key) const override
    {
        try
        {
            ValueType value = lsm->get(key);
            return value.value;
        }
        catch (KeyNotFound &)
        {
            return Status::KEY_NOT_FOUND;
        }
        catch (KeyDeletedException &)
        {
            return Status::KEY_NOT_FOUND;
        }
    }

    [[nodiscard]] std::vector<nlohmann::json> rangeScan(const nlohmann::json &startKeyObj,
                                                        const nlohmann::json &endKeyObj) const override
    {
        const std::string startKey = makePrimaryKey(startKeyObj);
        const std::string endKey = makePrimaryKey(endKeyObj);

        auto kvs = lsm->rangeScan(startKey, endKey);
        std::vector<nlohmann::json> result;
        for (const auto &valOpt: kvs | views::values)
        {
            if (!valOpt.tombstone)
            {
                result.push_back(nlohmann::json::parse(valOpt.value));
            }
        }

        return result;
    }

    [[nodiscard]] std::vector<Value> rangeScan(const Key &startKey, const Key &endKey) const override
    {
        auto kvs = lsm->rangeScan(startKey, endKey);

        std::vector<Value> result;
        for (const auto &valOpt: kvs | views::values)
        {
            if (!valOpt.tombstone)
            {
                result.push_back(valOpt.value);
            }
        }
        return result;
    }

    [[nodiscard]] MemTableMap scan() override
    {
        return lsm->scan();
    }

    [[nodiscard]] std::vector<json> query(const Query &q) override
    {
        auto kvs = lsm->scan();

        std::vector<nlohmann::json> result;
        for (const auto &valOpt: kvs | views::values)
        {
            auto obj = nlohmann::json::parse(valOpt.value);

            bool match = true;
            for (auto &cond: q.conditions)
            {
                if (!MiniQueryParser::evaluateCondition(obj, cond))
                {
                    match = false;
                    break;
                }
            }

            if (match)
            {
                json proj;
                if (q.columns.size() == 1 && q.columns[0] == "*")
                {
                    // SELECT *: project the entire object
                    proj = obj;
                }
                else
                {
                    for (auto &c: q.columns) proj[c] = obj[c];
                }
                result.push_back(proj);
            }
        }

        return result;
    }

    void flush() override
    {
        lsm->flush();
    }

    void compact() override
    {
        lsm->compact();
    }

private:
    [[nodiscard]] std::string makePrimaryKey(const nlohmann::json &row) const
    {
        const auto pks = schema.getPrimaryKeys();

        std::ostringstream key;
        for (size_t i = 0; i < pks.size(); ++i)
        {
            if (!row.contains(pks[i])) throw std::runtime_error("Missing primary key field: " + pks[i]);

            if (const auto &value = row[pks[i]]; value.is_string()) key << value.get<std::string>();
            else if (value.is_number_integer()) key << value.get<int64_t>();
            else if (value.is_number_unsigned()) key << value.get<uint64_t>();
            else if (value.is_number_float()) key << value.get<double>();
            else key << value.dump(); // fallback for other types

            if (i + 1 < pks.size()) key << "|";
        }

        return key.str();
    }

private:
    // input state
    std::string tableDir;
    std::string name;
    TableSchema schema;

    std::shared_ptr<ILSMEngine> lsm;
};
