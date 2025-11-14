# LSMEngineLib – Roadmap and Distributed Database Plan

This document pulls together the current feature roadmap for `LSMEngineLib` and outlines a concrete multi-phase plan to evolve it into a MongoDB-class distributed database built on top of the single-node, embedded LSM engine.

The focus is on:

1. Completing and hardening the **single-node LSM engine** to reach RocksDB-class quality.
2. Adding a **transactional/MVCC layer** for multi-operation consistency.
3. Building a **distributed system** (sharding, replication, consensus) using the LSM engine as the storage engine.

---

## 1. Current Single-Node LSM Engine Roadmap

This section mirrors and refines the checklist in `libs/LSMEngineLib/README.md`.

### 1.1. LSM Core & API

- [x] Basic key/value API (`put`, `get`, `del`, `rangeScan`, `scan`).
- [ ] **Iterator API**
  - [ ] Add a RocksDB-like iterator interface on `ILSMEngine`:
    - `class Iterator { bool Valid() const; void Seek(const Key&); void SeekToFirst(); void SeekToLast(); void Next(); void Prev(); Key key() const; ValueType value() const; };`
  - [ ] Expose `std::unique_ptr<Iterator> newIterator(const ReadOptions&)` on `ILSMEngine`.
  - [ ] Implement per-SSTable iterators in `SortedRun` (block-based, uses `BlockCache`, skips tombstones).
  - [ ] Implement memtable iterator(s) over `MemTableMap`.
  - [ ] Implement a merging iterator in `LSMEngine` over memtable, immutable memtable, and all SSTable levels.
  - [ ] Respect `ReadOptions` flags (e.g., `fillCache`).
- [ ] **Snapshots**
  - [ ] Introduce `struct Snapshot { LSN seq; };` and `Snapshot CreateSnapshot();`, `void ReleaseSnapshot(const Snapshot&)` on `ILSMEngine`.
  - [ ] Track active snapshots inside `LSMEngine` (e.g., `std::set<LSN>` / ref-counted list) to determine the oldest snapshot.
  - [ ] Extend `ReadOptions` to carry an optional snapshot pointer.
  - [ ] Ensure reads and iterators only surface versions with `seqNum <= snapshot->seq` when a snapshot is present.
  - [ ] Ensure compaction preserves versions needed by the oldest active snapshot.
- [ ] **Column Families / Namespaces**
  - [ ] Introduce CF-like abstraction or multiple named LSM engines per DB.
  - [ ] Share WAL and block cache across CFs.
- [ ] **Batch Writes / Transactions (single-node)**
  - [ ] Implement batched write API (multiple `put`/`del` calls in a single WAL group / write batch).
  - [ ] Provide atomic multi-key updates within a single shard/engine using WAL grouping.

### 1.2. WAL & Durability

- [x] Single-file WAL with replay and truncation.
- [x] Sharded WAL with global LSN assignment.
- [ ] **Group commit / WAL sync batching**
  - [ ] Implement a sync coordinator to batch fsync operations for concurrent writers.
  - [ ] Use `WriteOptions::sync` to control whether the caller waits for the group commit.
- [ ] **WAL segmentation**
  - [ ] Introduce WAL segments (`wal_000001.bin`, `wal_000002.bin`, ...).
  - [ ] Prune segments once `notifyFlush` has advanced beyond their LSN range.
- [ ] **Advanced crash safety**
  - [ ] Make manifest and level metadata updates crash-safe (write-ahead and atomic rename).
  - [ ] Add CRC/checksums to WAL records and validate on replay.

### 1.3. SSTable / Storage Engine

- [x] Multi-level SSTable manager with compaction.
- [x] Sorted runs with block-level Bloom filters and metadata.
- [x] JSON-based SSTable format with Zstd compression.
- [ ] **Binary / block-based SSTable format**
  - [ ] Implement `BinarySSTableIO` with a binary format: index block, data blocks, footer.
  - [ ] Support prefix compression, checksums, and filter blocks (Bloom/partition filters).
  - [ ] Select between JSON and binary via `features.enableBinarySSTableFormat`.
- [ ] **Compaction policies**
  - [x] Simple compaction based on run count per level.
  - [ ] Byte-based compaction using `maxBytesForLevelBase` and `maxBytesForLevelMultiplier`.
  - [ ] Configurable leveled vs tiered compaction.
  - [ ] Throttling and scheduling to avoid compaction-induced latency spikes.
- [ ] **Space amplification control**
  - [ ] Aggressive tombstone GC in compaction when safe.
  - [ ] Per-level size tracking and soft/hard limits.

### 1.4. Caching & Bloom Filters

- [x] Shared block cache, capacity configurable.
- [x] Hot key cache in `SSTableAccessMgr`.
- [ ] **Block cache improvements**
  - [ ] Cache hit/miss metrics.
  - [ ] Optional LFU / 2Q / segmented LRU policies.
  - [ ] Dynamic resizing via config reload.
- [ ] **Bloom tuning**
  - [x] Configurable `bloomFilterItemCount` and `bloomFilterFalsePositiveRate`.
  - [ ] Auto-tune Bloom parameters based on key cardinality and memory budget.
  - [ ] Optional prefix/suffix Bloom filters for range-driven workloads.

### 1.5. Concurrency & Scaling (single-node)

- [x] Shared mutexes for read-heavy structures.
- [x] Background flush and compaction threads.
- [x] WAL sharding for write throughput.
- [ ] **Fine-grained locking**
  - [ ] Refine locking in `SSTableManager` and compaction logic.
  - [ ] Consider per-run/per-level locks or lock striping.
- [ ] **I/O parallelism**
  - [ ] Parallelize compaction reads/writes across multiple runs.
  - [ ] Consider async IO for heavy scans and compactions.

### 1.6. Configuration & Observability

- [x] JSON-based configuration with `getConfig<T>`.
- [x] Config-driven Bloom, block cache, and compaction thresholds.
- [ ] **Config reload / dynamic tuning**
  - [ ] Allow reloading selected options at runtime (e.g., cache size, log level).
- [ ] **Metrics & introspection**
  - [ ] Add a `MetricsRegistry` (counters, histograms) and integrate with `PerfMonitor`/`LatencyHistogram`.
  - [ ] Export engine stats (levels, compactions, cache stats, WAL stats) via a structured API.

### 1.7. API & Usability

- [x] RocksDB-like options (`DBOptions`, `ReadOptions`, `WriteOptions`).
- [ ] **Error handling & status codes**
  - [ ] Replace exceptions in hot paths with `Status`/`StatusOr`.
  - [ ] Document error semantics for all public APIs.
- [ ] **Backpressure / flow control**
  - [ ] Expose LSM health (memtable fullness, compaction backlog) to callers.
  - [ ] Apply write throttling or backpressure when compactions lag.

### 1.8. Testing & Reliability

- [ ] **Extended tests**
  - [ ] More WAL replay tests, including truncated/partial WALs.
  - [ ] SSTable correctness tests for the binary format.
  - [ ] Compaction tests covering deletions, overlapping runs, and Bloom filters.
- [ ] **Fault injection**
  - [ ] Simulate disk write failures / fsync failures / ENOSPC.
  - [ ] Validate behavior under partial writes and manifest corruption.

---

## 2. MVCC and Transaction Layer Plan (Single Node)

Goal: add multi-operation atomicity and isolation (MVCC) on top of the single-node LSM engine.

### 2.1. Phase A – MVCC Foundations

- [ ] **Snapshot semantics**
  - [ ] Implement full snapshot API as described in the LSM roadmap (Section 1.1).
  - [ ] Ensure all writes carry `seqNum` from WAL LSNs.
- [ ] **Version visibility rules**
  - [ ] Modify `get`, iterators, and range scans to select the **latest version ≤ snapshot.seq** when a snapshot is passed.
  - [ ] Without a snapshot, default to `max seqNum` (latest committed version).
- [ ] **Compaction + MVCC**
  - [ ] Track the minimum active snapshot sequence number.
  - [ ] Prevent compaction from dropping versions visible to that minimum snapshot.

### 2.2. Phase B – Transaction API

- [ ] **Transaction handle and API**
  - [ ] Define `Transaction` interface with typical methods:
    - `Status Put(const Key&, const Value&)`;
    - `Status Del(const Key&)`;
    - `StatusOr<ValueType> Get(const Key&)`;
    - `Status Commit()`;
    - `Status Rollback()`.
  - [ ] Manage per-transaction write sets (in-memory maps keyed by `Key`).
- [ ] **Concurrency control model**
  - [ ] Start with **optimistic transactions**:
    - Record read set (keys + snapshot LSN).
    - On commit, check for write-write conflicts (keys changed since snapshot).
  - [ ] Implement basic isolation level (snapshot isolation or read-committed).
- [ ] **WAL and commit protocol**
  - [ ] Extend WAL entries with transaction markers using existing `LogType` enum.
  - [ ] Each transaction commit creates a WAL record (or grouped records) with a commit LSN.
  - [ ] Apply all writes atomically at that commit sequence or mark them committed in recovery.

### 2.3. Phase C – Recovery and Correctness

- [ ] **Recovery semantics**
  - [ ] Extend WAL replay to understand transaction markers:
    - Apply only committed transactions.
    - Ignore/roll back incomplete or aborted ones.
  - [ ] Guarantee that after crash, the engine is in a consistent state.
- [ ] **Testing**
  - [ ] Add transaction tests (single-key, multi-key, conflicts, aborts).
  - [ ] Add crash/restart tests with in-flight transactions.

---

## 3. Distributed Database Plan (MongoDB-Class)

Goal: evolve `LSMEngineLib` from a single-node embedded engine into the storage core of a distributed database similar in spirit to MongoDB / TiKV / YugabyteDB. This is a multi-stage effort.

### 3.1. Target Architecture Overview

High-level distributed architecture:

- A **storage node** process embeds `LSMEngineLib` and exposes a network API.
- Data is partitioned into **shards** (hash- or range-based), each backed by an instance of the LSM engine or a logical partition of it.
- Each shard is replicated via a **consensus protocol** (Raft or similar) across multiple nodes.
- A **router / coordinator** component routes client requests to the appropriate shard leader.
- Optional **distributed transactions** sit above shard-level MVCC and use 2PC or a similar protocol.

### 3.2. Phase 0 – Harden Single-Node Engine

- [ ] Complete key items in Section 1 (iterators, snapshots, binary SSTables, compaction policies, testing).
- [ ] Implement core MVCC and transaction API (Section 2) for single-node correctness.
- [ ] Finalize metrics and observability to monitor performance and correctness.

### 3.3. Phase 1 – Storage Node Service

- [ ] **Storage node process**
  - [ ] Wrap `LSMEngineLib` in a long-running server (e.g., gRPC or HTTP+JSON/RPC).
  - [ ] Define a network API for basic operations:
    - `Put`, `Get`, `Delete`, `RangeScan`, `Scan`.
    - Transactional variants if needed (`BeginTxn`, `Commit`, `Rollback`).
  - [ ] Expose `/metrics` endpoint for Prometheus (using internal metrics registry).
- [ ] **Configuration and deployment model**
  - [ ] Configure one or more local LSM instances per process (for shards / collections / CFs).
  - [ ] Define data directories and WAL paths per shard.

At this stage, you still have **single-node** setups, but now with a network service and observability in place.

### 3.4. Phase 2 – Leader-Follower Replication (no sharding)

- [ ] **Consensus / replication library**
  - [ ] Integrate a Raft implementation (internal or external C++ library).
  - [ ] Use Raft log entries to carry WAL records or logical operations.
- [ ] **Single-shard replication**
  - [ ] Treat each node as part of a Raft group hosting one shard (the whole key space).
  - [ ] Leader receives client writes, appends to Raft log, applies to local WAL + memtable.
  - [ ] Followers replicate log entries and apply them to their LSM instance.
- [ ] **Failover**
  - [ ] Implement leader election and address changes.
  - [ ] Ensure clients discover the current leader (via router, DNS, or a discovery service).
- [ ] **Read path**
  - [ ] Decide on read semantics:
    - Strongly consistent reads from leader only; or
    - Read from followers with lease-based or quorum-based validation.

This gives you a **replicated single-shard KV store** with HA.

### 3.5. Phase 3 – Sharding

- [ ] **Shard key and partitioning**
  - [ ] Decide on hash-based or range-based partitioning for collections / tables.
  - [ ] Define shard metadata: `shard_id`, key range or hash range, Raft group ID.
- [ ] **Multiple Raft groups**
  - [ ] Run multiple Raft groups (one per shard) per cluster.
  - [ ] Possibly multiple shards per node.
- [ ] **Router / coordinator service**
  - [ ] Implement a router that maps client requests to the correct shard leader.
  - [ ] Maintain shard placement metadata (in a config store or dedicated metadata Raft group).
- [ ] **Resharding / rebalancing (basic)**
  - [ ] Support manual shard splits and moves:
    - Split a shard’s key range into two and create a new Raft group.
    - Migrate data using incremental snapshot + log catch-up.

At this stage you have a **sharded, replicated key-value store** with LSM-based storage, somewhat analogous to the core of MongoDB’s sharding layer or TiKV.

### 3.6. Phase 4 – Distributed Transactions (Optional)

- [ ] **Cross-shard transactions**
  - [ ] Use existing single-shard MVCC and transactions as building blocks.
  - [ ] Implement a 2PC (two-phase commit) coordinator:
    - `Prepare` on each involved shard (lock resources, validate read sets).
    - `Commit` or `Abort` across all participants.
  - [ ] Ensure idempotency, timeouts, and recovery of in-flight distributed transactions.
- [ ] **Global ordering and read semantics**
  - [ ] Decide on isolation level (e.g., snapshot isolation across shards).
  - [ ] Coordinate commit sequence numbers or use hybrid logical clocks / timestamps.

This is a major effort and may be deferred unless you need cross-shard ACID.

### 3.7. Phase 5 – Kubernetes Deployment and Ops

- [ ] **Containerization**
  - [ ] Dockerfile for the storage node and router services.
- [ ] **K8s manifests / Helm charts**
  - [ ] StatefulSets for storage nodes.
  - [ ] Deployments for router/gateway services.
  - [ ] ConfigMaps/Secrets for configuration and credentials.
- [ ] **Monitoring & alerting**
  - [ ] Prometheus scrape configuration for all nodes.
  - [ ] Grafana dashboards for:
    - Throughput (put/get/delete, compactions).
    - Latency percentiles.
    - WAL, cache, and Bloom stats.
    - Raft metrics (election, log lag, commit latency).
- [ ] **Backup/restore**
  - [ ] Periodic LSM/sstable snapshots to remote storage (S3/GCS).
  - [ ] Restore workflows for failure recovery and cluster cloning.

---

## 4. Rough Effort Estimates (Order-of-Magnitude)

These estimates assume a small but experienced team, and are intended only as directional guidance:

- **Single-node engine to RocksDB-class**
  - Iterators, snapshots, binary SSTables, compaction policies, tests, metrics: **~6–9 months**.
- **MVCC and single-node transactions**
  - MVCC integration, transaction API, WAL + recovery: **~4–8 months**.
- **Distributed system (replication + sharding)**
  - Leader-follower replication (single shard): **~3–5 months**.
  - Sharding and routing: **~3–5 months**.
- **Distributed transactions (optional)**
  - Cross-shard 2PC, recovery, correctness: **~4–8+ months**.
- **Operational hardening (K8s, monitoring, backup/restore)**
  - Docker/K8s, Grafana/Prometheus, tooling: **~3–6 months**.

These phases overlap and can be parallelized, but they highlight the complexity difference between:

- A production-grade single-node LSM engine.
- Adding transactional semantics.
- Evolving into a fully distributed database similar in ambition to MongoDB or TiKV.

---

## 5. How to Use This Document

- Use Section 1 as a **detailed TODO list** for the embedded LSM engine layer.
- Use Section 2 as the **plan for MVCC/transaction support** on a single node.
- Use Section 3 as a **strategic roadmap** for turning the engine into a distributed database.

As features are implemented, mark the corresponding checkboxes and refine this plan with more granular tasks specific to your codebase (e.g., concrete changes in `LSMEngine.h`, `WriteAheadLog.h`, `SSTableManager.h`, or new network/cluster components).

