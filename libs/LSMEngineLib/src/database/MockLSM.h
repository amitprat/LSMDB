#pragma once
#include <Header.h>
#include "lsm/LSMEngine.h"

class MockLSM final : public ILSMEngine
{
    std::unordered_map<Key, ValueType> store;

public:
    void put(const Key &key, const Value &value) override
    {
        store[key] = {.value = value, .tombstone = false, .seqNum = 0};
    }

    void del(const Key &key) override
    {
        store.erase(key);
    }

    ValueType get(const Key &key) override
    {
        if (store.contains(key)) return store.at(key);
        throw KeyNotFound(key);
    }

    MemTableMap rangeScan(const Key &start, const Key &end) override
    {
        return {};
    }

    MemTableMap scan() override
    {
        return {};
    }

    bool flush() override
    {
        return true;
    }

    bool compact() override
    {
        return true;
    }
};
