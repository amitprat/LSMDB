#pragma once
#include <Header.h>
#include "Types.h"
#include "wal/IWriteAheadLog.h"

class MockWAL final : public IWriteAheadLog
{
public:
    ~MockWAL() override = default;

    LSN appendPut(const Key &key, const Value &value) override
    {
        std::cout << "[WAL append] " << key << " " << value << "\n";
        return 0;
    }

    LSN appendDel(const std::string &key) override
    {
        std::cout << "[WAL append] " << key << "\n";
        return 0;
    }

    void appendEntry(const WALEntry &entry) override
    {
    }

    void appendBatch(const vector<WALEntry> &entries) override
    {
    }

    [[nodiscard]] LSN getCurrentLSN() const override
    {
        return 0;
    }

    void undo(LSN nUndoUptoLSN) override
    {
    }

    void notifyFlush(uint64_t lsn) override
    {
    }

    void sync() override
    {
    }

    void replay(ReplayFn fn) const override
    {
    }
};
