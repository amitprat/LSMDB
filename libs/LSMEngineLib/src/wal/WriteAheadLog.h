#pragma once
#include <Header.h>
#include "IWriteAheadLog.h"
#include "WriteAheadLogIO.h"

class WriteAheadLog final : public IWriteAheadLog
{
public:
    explicit WriteAheadLog(const std::string &dataDir)
    {
        const std::string walRoot = makePath(dataDir, WAL_FOLDER);
        std::filesystem::create_directories(walRoot);

        this->walFile = makePath(walRoot, WAL_FILE_NAME);
        this->fileManager = storage::FileManager(this->walFile, storage::FileOpenMode::CACHED, storage::FileType::WRITE_AHEAD_LOG);
        this->fileManager.openForReadWrite(/*append*/ true, /*create*/ true);
        this->walIO = std::make_unique<WriteAheadLogIO>(this->fileManager);

        recoverFromDisk();
    }

    [[nodiscard]] LSN appendPut(const Key &key, const Value &val) override
    {
        LSM_COUNTER_ADD(MetricId::WalAppendPutCount, MetricsComponentId::WalCore);
        LSM_SCOPED_TIMER(MetricId::WalAppendLatency, MetricsComponentId::WalCore);

        WriteLock writeLock(m_rw);

        // append entry
        const WALEntry e{nextLSN++, WALOpType::PUT, key, val};
        appendEntryLocked(e);

        // entry size
        const auto entrySize = sizeof(e) + key.size() + val.size();
        LSM_COUNTER_ADD_N(MetricId::WalAppendBytes, MetricsComponentId::WalCore, entrySize);

        return e.lsn;
    }

    [[nodiscard]] LSN appendDel(const Key &key) override
    {
        LSM_COUNTER_ADD(MetricId::WalAppendDelCount, MetricsComponentId::WalCore);
        LSM_COUNTER_ADD(MetricId::WalAppendLatency, MetricsComponentId::WalCore);

        WriteLock writeLock(m_rw);

        const WALEntry e{nextLSN++, WALOpType::DEL, key, std::nullopt};
        appendEntryLocked(e);

        // entry size counter
        const auto entrySize = sizeof(e) + key.size();
        LSM_COUNTER_ADD_N(MetricId::WalAppendBytes, MetricsComponentId::WalCore, entrySize);

        return e.lsn;
    }

    // Helper for sharded WAL: append a pre-built entry with externally assigned LSN.
    void appendEntry(const WALEntry &entry) override
    {
        WriteLock writeLock(m_rw);

        appendEntryLocked(entry);
        if (entry.lsn >= nextLSN) nextLSN = entry.lsn + 1;
    }

    void appendBatch(const std::vector<WALEntry> &entries) override
    {
        WriteLock writeLock(m_rw);
        m_entries.reserve(m_entries.size() + entries.size());
        for (const auto &e: entries)
        {
            m_entries.push_back(e);
            walIO->append(e);
            committedLSN = e.lsn;
        }
    }

    [[nodiscard]] LSN getCurrentLSN() const override
    {
        LOG(LogLevel::Debug, "WAL getCurrentLSN -> {}", committedLSN.load());
        return committedLSN;
    }

    void undo(const LSN nUndoUptoLSN) override
    {
        LOG(LogLevel::Debug, "WAL undo to nUndoUptoLSN={}", nUndoUptoLSN);
        WriteLock writeLock(m_rw);

        std::erase_if(m_entries, [nUndoUptoLSN](const auto &e) { return e.lsn > nUndoUptoLSN; });
        walIO->rewrite(lastFlushedLSN, m_entries);
    }

    void notifyFlush(LSN lsn) override
    {
        LSM_COUNTER_ADD(MetricId::WalTruncateCount, MetricsComponentId::WalCore);
        LSM_SCOPED_TIMER(MetricId::WalTruncateLatency, MetricsComponentId::WalCore);

        LOG(LogLevel::Debug, "WAL notifyFlush lsn={}", lsn);
        WriteLock writeLock(m_rw);

        lastFlushedLSN = lsn;
        std::erase_if(m_entries, [lsn](const auto &e) { return e.lsn <= lsn; });
        walIO->rewrite(lsn, m_entries);
    }

    void sync() override
    {
        LSM_COUNTER_ADD(MetricId::WalFlushCount, MetricsComponentId::WalCore);
        LSM_SCOPED_TIMER(MetricId::WalFlushLatency, MetricsComponentId::WalCore);

        LOG(LogLevel::Debug, "WAL sync at committedLSN={}", committedLSN.load());
        WriteLock writeLock(m_rw);

        walIO->flush();
    }

    void replay(const ReplayFn fn) const override
    {
        LSM_COUNTER_ADD(MetricId::WalRecoveryCount, MetricsComponentId::WalCore);
        LSM_SCOPED_TIMER(MetricId::WalRecoveryLatency, MetricsComponentId::WalCore);

        LOG(LogLevel::Info, "WAL replay begin");
        std::vector<WALEntry> temp;
        LSN lastLSN = 0;
        walIO->load(lastLSN, temp);
        for (const auto &[lsn, op, key, value]: temp)
        {
            ValueType valueType{
                .value = value.value_or(std::string{}),
                .tombstone = !value.has_value(),
                .seqNum = lsn
            };
            LOG(LogLevel::Debug, "WAL replay lsn={} op={} key={} hasVal={}",
                lsn, static_cast<int>(op), key, value.has_value());

            fn(op, key, valueType);
        }
    }

    template<typename ApplyFunc> void replay(ApplyFunc &&fn) const
    {
        LOG(LogLevel::Info, "WAL replay begin");
        std::vector<WALEntry> temp;
        LSN lastLSN = 0;
        walIO->load(lastLSN, temp);
        for (const auto &[lsn, op, key, value]: temp)
        {
            ValueType valueType{
                .value = value.value_or(std::string{}),
                .tombstone = !(value.has_value()),
                .seqNum = lsn
            };
            LOG(LogLevel::Debug, "WAL replay lsn={} op={} key={} hasVal={}", lsn, static_cast<int>(op), key, value.has_value());

            fn(op, key, valueType);
        }
    }

    // Helper for ShardedWriteAheadLog: raw load entries from disk.
    void rawLoad(LSN &lastFlushed, std::vector<WALEntry> &out) const
    {
        LSM_COUNTER_ADD(MetricId::WalLoadCount, MetricsComponentId::WalCore);
        LSM_SCOPED_TIMER(MetricId::WalLoadLatency, MetricsComponentId::WalCore);

        walIO->load(lastFlushed, out);
    }

private:
    void recoverFromDisk()
    {
        LSM_COUNTER_ADD(MetricId::WalRecoveryCount, MetricsComponentId::WalCore);
        LSM_SCOPED_TIMER(MetricId::WalRecoveryLatency, MetricsComponentId::WalCore);

        LOG(LogLevel::Info, "WAL recoverFromDisk begin");
        ReadLock readLock(m_rw);

        LSN currentLastFlushedLSN = 0;
        walIO->load(currentLastFlushedLSN, m_entries);
        lastFlushedLSN = currentLastFlushedLSN;

        for (const auto &e: m_entries) if (e.lsn > committedLSN) committedLSN = e.lsn;
        nextLSN = committedLSN + 1;
    }

    void appendEntryLocked(const WALEntry &e)
    {
        m_entries.push_back(e);
        walIO->append(e);
        committedLSN = e.lsn;
    }

private: // input state
    std::string walFile;
    storage::FileManager fileManager;
    std::unique_ptr<WriteAheadLogIO> walIO;

private: // mutable state
    std::vector<WALEntry> m_entries;
    mutable std::shared_mutex m_rw;

    std::atomic<LSN> nextLSN = 1;
    std::atomic<LSN> committedLSN = 0;
    std::atomic<LSN> lastFlushedLSN = 0;
};
