#pragma once
#include <Header.h>

enum class WALOpType : uint8_t
{
    NONE = 0,
    PUT = 1,
    DEL = 2
};

struct WALEntry
{
    LSN lsn = 0;
    WALOpType op = WALOpType::NONE;
    Key key;
    std::optional<Value> value; // has value for PUT only
};

class IWriteAheadLog
{
public:
    virtual ~IWriteAheadLog() = default;

    virtual LSN appendPut(const Key &key, const Value &val) = 0;

    virtual LSN appendDel(const Key &key) = 0;

    virtual void appendEntry(const WALEntry &entry) = 0;

    virtual void appendBatch(const std::vector<WALEntry> &entries) = 0;

    [[nodiscard]] virtual LSN getCurrentLSN() const = 0;

    virtual void undo(LSN nUndoUptoLSN) = 0;

    virtual void notifyFlush(LSN lsn) = 0;

    virtual void sync() = 0;

    // Non-template replay API: callback receives (WALOpType, Key, ValueType)
    using ReplayFn = std::function<void(const WALOpType &, const Key &, const ValueType &)>;

    virtual void replay(ReplayFn fn) const = 0;
};
