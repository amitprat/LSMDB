#pragma once
#include <Header.h>
#include "Types.h"
#include "exception/Exceptions.h"

class IMemTable
{
public:
    virtual ~IMemTable() = default;

    virtual void put(const Key &key, const ValueType &value) = 0;

    virtual void del(const Key &key, const ValueType &value) = 0;

    [[nodiscard]] virtual ValueType get(const Key &key) const = 0;

    [[nodiscard]] virtual bool isFull() const = 0;

    [[nodiscard]] virtual bool isEmpty() const = 0;

    [[nodiscard]] virtual size_t approxSizeBytes() const = 0;

    virtual void markImmutable() = 0;
};

class MemTable final : public IMemTable
{
public:
    explicit MemTable(const size_t maxSize) : maxSize(maxSize)
    {
    }

    void put(const Key &key, const ValueType &value) override
    {
        if (immutable) throw std::runtime_error("Cannot write to immutable MemTable");

        WriteLock lock(m_rw);

        // adjust approximate size accounting
        const auto it = table.find(key);
        if (it != table.end()) approxBytes_ -= approximateEntrySize(it->first, it->second);
        approxBytes_ += approximateEntrySize(key, value);

        table[key] = value;
    }

    void del(const Key &key, const ValueType &value) override
    {
        if (immutable) throw std::runtime_error("Cannot delete from immutable MemTable");

        WriteLock lock(m_rw);

        const auto it = table.find(key);
        if (it != table.end()) approxBytes_ -= approximateEntrySize(it->first, it->second);
        approxBytes_ += approximateEntrySize(key, value);

        table[key] = value;
    }

    ValueType get(const Key &key) const override
    {
        ReadLock lock(m_rw);

        const auto it = table.find(key);

        if (it == table.end()) throw KeyNotFound(key);
        if (it->second.tombstone) throw KeyDeletedException(key);

        return it->second;
    }

    bool isFull() const override
    {
        return approxBytes_.load(std::memory_order_relaxed) >= maxSize;
    }

    bool isEmpty() const override
    {
        ReadLock lock(m_rw);
        return table.empty();
    }

    void markImmutable() override
    {
        immutable = true;
    }

    [[nodiscard]] const MemTableMap &data() const
    {
        ReadLock lock(m_rw);
        return table;
    }

    void clear()
    {
        WriteLock lock(m_rw);

        table.clear();
        approxBytes_.store(0, std::memory_order_relaxed);
        immutable = false;
    }

    size_t approxSizeBytes() const override
    {
        return approxBytes_.load(std::memory_order_relaxed);
    }

private:
    static size_t approximateEntrySize(const Key &key, const ValueType &value)
    {
        // Rough heuristic: key bytes + value.bytes + overhead
        return sizeof(Key) + key.size() + sizeof(ValueType) + value.size();
    }

private:
    MemTableMap table;
    mutable std::shared_mutex m_rw;
    const size_t maxSize; // byte limit
    std::atomic<size_t> approxBytes_{0};
    std::atomic<bool> immutable = false;
};
