# LSMEngineLib: LSM-based Storage Engine

This library implements a Log-Structured Merge (LSM) tree–based storage engine with a focus on high write throughput, durability via WAL, and levelled SSTable compaction. It is designed as a building block for an embedded database similar in spirit to RocksDB.

This document summarizes the current design, implemented features, and a roadmap of missing or partially implemented capabilities. The roadmap is structured as checkbox-style tasks so you can track which items are done vs. to be implemented.

---

## High-Level Architecture

Core components under `libs/LSMEngineLib/src`:

- **API / Types**
  - `Types.h` – shared types (`Key`, `Value`, `ValueType`, `MemTableMap`, `LSN`, `StatusOr`, etc.).
  - `Constants.h` – default tuning constants (memtable size, Bloom filter defaults, block cache, etc.).
  - `Header.h` – common umbrella header used across the library.

- **LSM Core**
  - `lsm/MemTable.h` – in-memory sorted memtable with approximate size tracking and immutability flag.
  - `lsm/LSMEngine.h` – main LSM engine implementation: memtable + WAL + SSTables + background flush & compaction.

- **Write-Ahead Log (WAL)**
  - `wal/IWriteAheadLog.h` – abstract WAL interface (`appendPut`, `appendDel`, `getCurrentLSN`, `notifyFlush`, `replay` via concrete implementations).
  - `wal/WriteAheadLog.h` – single-file WAL implementation with in-memory index and durable WAL IO.
  - `wal/WriteAheadLogIO.h` – low-level WAL IO with optional async mode and Zstd compression.
  - `wal/ShardedWriteAheadLog.h` – experimental multi-WAL sharded implementation for higher concurrency.

- **SSTable / Storage**
  - `sstable/SortedRun.h` – immutable sorted run (segment) abstraction with block-level Bloom filters and block cache.
  - `sstable/SSTableIO.h` – JSON-based SSTable writer/reader with block compression.
  - `sstable/SSTableManager.h` – multi-level SSTable manager with manifest, level metadata, per-level Bloom filters, and compaction.
  - `sstable/SSTableAccessMgr.h` – front-end over `SSTableManager` with hot key cache.
  - `sstable/BlockCache.h` – generic LRU block cache for SSTable blocks.
  - `sstable/HotKeyCache.h` – LRU key-value cache for hot keys.

- **Config / Tuning**
  - `config/ConfigManager.h` – global JSON-based configuration loader `getConfig<T>("key", default)`.
  - `config/ConfigurationManager.h` – higher-level DB configuration/feature flags (used in examples).

- **Bloom Filter**
  - `bloom/BloomFilter.h` – generic, block-compressed Bloom filter with configurable item count and false-positive target.

- **FS / IO**
  - `fs/FileManager.h`, `fs/FileSystemSerializer.h`, `fs/Buffer.h`, `fs/SSTableMetadataWriter.h` – filesystem abstraction, buffered IO, and metadata helpers.

- **WAL / Log-based Recovery**
  - WAL operations (`WALEntry`) coupled to LSNs; `LSMEngine` replays WAL on startup to restore memtable and flush as needed.

- **Tools / Profiling**
  - `tools/PerfCounter.h`, `tools/ScopedAPITimer.h`, `tools/LatencyHistogram.h` – performance monitoring and timing utilities.

- **CLI / Examples**
  - `cli/DatabaseEngineCLI.h`, `cli/tests.json` – simple CLI and tests around the database engine.
  - `examples/StudentDB.h` – example database usage and basic workload.

---

## Implemented Features (High-Level)

### LSM Core

- [x] **Write-optimized LSM tree**
  - In-memory memtable with approximate size limit and immutability support.
  - Background flush and compaction threads.
- [x] **Sorted runs (SSTables)**
  - Multi-level `SSTableManager` with per-level runs and compaction.
  - Per-run metadata including key ranges and Bloom filters.
- [x] **Memtable flush**
  - Flush memtable to level 0 when full or on explicit `flush()`.
  - Immutable memtable snapshot while new memtable accepts writes.

### WAL / Durability

- [x] **Write-ahead logging with LSNs**
  - `WriteAheadLog` with append-only WAL file and `LSN` sequence numbers.
  - `WriteAheadLogIO` provides synchronous and async modes, with optional Zstd compression.
- [x] **Crash recovery via WAL replay**
  - `LSMEngine::recover()` replays WAL on startup and re-populates memtable, flushing when memtable fills.
- [x] **WAL truncation on flush**
  - `notifyFlush(lsn)` and `rewrite()` compact/trim WAL after memtable contents are made durable in SSTables.
- [x] **Configurable durability**
  - Per-write `WriteOptions::sync` and DB-level `walSync` (from `DatabaseConfiguration`) to control syncing.

### SSTables & Access

- [x] **Block-based SSTables with Bloom filters**
  - Fixed-size (approx) JSON-compressed blocks with per-block `BlockMetadata` and Bloom filters.
  - Global and per-level Bloom filters to fast-fail negative lookups.
- [x] **Shared Block Cache**
  - `BlockCache<SortedRun::DataBlock>` shared across runs (capacity tunable via config).
- [x] **Hot key cache**
  - `HotKeyCache` in `SSTableAccessMgr` caches frequently accessed keys.
- [x] **Range scan and full scan**
  - `SortedRun::rangeScan()` and `scan()` with block cache integration.
  - `LSMEngine::rangeScan()` and `scan()` merge memtable, immutable memtable, and SSTables, removing tombstones.

### Configuration / Tuning

- [x] **Config-driven tuning via JSON**
  - `config/ConfigManager.h` loads `config/default.json` and exposes `getConfig<T>("key", default)`.
  - Tunable parameters:
    - `blockCacheCapacityBytes`
    - `bloomFilterItemCount`, `bloomFilterFalsePositiveRate`
    - `level0FileNumCompactionTrigger`, `maxBytesForLevelBase`, `maxBytesForLevelMultiplier`
    - Feature flags (`enableWalSharding`, `walShardCount`, `enableWalAsync`, `enableBinarySSTableFormat`, `enableSharedBlockCache`).
- [x] **Binary/BLOCK-based Bloom filter**
  - `BloomFilter` uses config defaults and supports serialization/compression.
- [x] **Per-feature flags**
  - Optional WAL sharding and async WAL via feature flags.

### WAL Sharding / Concurrency

- [x] **Sharded WAL abstraction**
  - `ShardedWriteAheadLog` wraps multiple `WriteAheadLog` instances and assigns global LSNs.
  - Hash-based sharding on `Key`, per-shard WAL files, and merged replay sorted by LSN.
- [x] **WAL factory in LSMEngine**
  - `LSMEngine` chooses between single `WriteAheadLog` and `ShardedWriteAheadLog` based on config.

### Concurrency & Threading

- [x] **Shared mutexes for read-heavy operations**
  - `MemTable`, `LSMEngine`, `SSTableManager` use `std::shared_mutex` with `ReadLock`/`WriteLock` aliases.
- [x] **Background flush thread**
  - Flushes memtable when full or on explicit `flush()` using condition variable.
- [x] **Background compaction thread**
  - Periodically compacts SSTable levels.

### Instrumentation & Tools

- [x] **Performance monitoring**
  - `PerfMonitor`, `LatencyHistogram`, `ScopedApiTimer` for per-API latency stats and percentile reporting.
- [x] **Logging**
  - `logger/BufferedAsyncLogger` with batched async flush, tunable batch size and file size.

### CLI / Examples / Tests

- [x] **Example DB usage**
  - `examples/StudentDB.h` shows realistic usage: table creation, CRUD, range scans, queries, and a bulk load.
- [x] **CLI harness**
  - `cli/DatabaseEngineCLI.h` and `cli/tests.json` provide a CLI and test scenarios.
- [ ] **Comprehensive unit/integration tests**
  - Some tests exist under `tests/LSMEngineLibTests`, but there is room for more coverage (see TODO checklist below).

---

## Missing / Partial Features & Improvements

The following sections break down a roadmap of production-grade features and improvements, expressed as checkbox tasks.

### 1. LSM Core & API

- [x] Basic key/value API (`put`, `get`, `del`, `rangeScan`, `scan`).
- [ ] **Iterator API**
  - **Design sketch:**
    - Introduce a RocksDB-like iterator interface on `ILSMEngine`:
      - `class Iterator { bool Valid() const; void Seek(const Key&); void SeekToFirst(); void SeekToLast(); void Next(); void Prev(); Key key() const; ValueType value() const; };`
      - Expose `std::unique_ptr<Iterator> newIterator(const ReadOptions&)` on `ILSMEngine`.
    - Implement a **per-SSTable iterator** in `SortedRun`:
      - Maintains current block index and index within that block.
      - Streams through blocks using `BlockCache` + `SSTableIO::readBlockRangeFromMeta`.
      - Skips tombstoned entries.
    - Implement a **memtable iterator** over `MemTableMap`:
      - Wraps `MemTableMap::const_iterator` with `Seek`, `Next`, `Prev` semantics.
    - Implement a **merging iterator** in `LSMEngine` that merges:
      - Active memtable iterator.
      - Immutable memtable iterator (if present).
      - One iterator per `SortedRun` across all levels.
      - Resolves duplicates by highest `seqNum` and ignores tombstones.
    - Respect `ReadOptions`:
      - `fillCache` controls whether SSTable reads populate `BlockCache`.
      - Later, `snapshot` (see below) will control the visible `seqNum` horizon.
  - [ ] Add `newIterator(ReadOptions)` on `ILSMEngine` returning a forward iterator over key/value pairs.
  - [ ] Implement merging iterator over memtable + immutable memtable + multiple SSTable levels.
  - [ ] Support `Seek`, `SeekToFirst`, `SeekToLast`, `Next`, `Prev` semantics.
- [ ] **Snapshots**
  - **Design sketch:**
    - Represent a snapshot as a simple struct with a read horizon:
      - `struct Snapshot { LSN seq; };`
      - `Snapshot CreateSnapshot();` returns a snapshot capturing the current `LSN` (from WAL or `LSMEngine`).
      - `void ReleaseSnapshot(const Snapshot&)` for resource management and future ref-counting.
    - Store snapshots in `LSMEngine` (e.g., a `std::set<LSN>` or ref-counted list) so the engine knows the **oldest active snapshot**.
      - Prevent compaction from dropping keys whose latest visible version is still needed by some snapshot.
    - Extend `ReadOptions` to carry an optional snapshot:
      - `struct ReadOptions { const Snapshot* snapshot = nullptr; bool fillCache = true; };`
      - If `snapshot` is set, point lookups and iterators only see versions with `seqNum <= snapshot->seq`.
    - Integrate with WAL / `ValueType::seqNum`:
      - All writes already carry `seqNum` from WAL LSNs.
      - Search logic (memtable, SSTable iterators, merging iterator) must select the **latest version ≤ snapshot.seq**.
    - Compaction and snapshot interaction:
      - Compaction can safely drop obsolete versions where **all** snapshots have `seq > obsoleteVersionSeq`.
      - The engine should track the minimum snapshot `seq` to determine safe GC bounds.
  - [ ] Add snapshot handle type and `CreateSnapshot` / `ReleaseSnapshot` APIs on `ILSMEngine`.
  - [ ] Extend `ValueType::seqNum` usage and read paths to respect snapshot horizons (visible `seqNum <= snapshot->seq`).
  - [ ] Integrate snapshots into iterators and point lookups.
  - [ ] Ensure compaction respects the oldest active snapshot when dropping obsolete versions.
- [ ] **Column Families / Namespaces**
  - [ ] Introduce column-family-like abstraction or per-table LSM engines sharing resources.
  - [ ] Manage separate LSM trees per CF but with shared WAL and block cache.
- [ ] **Batch Writes / Transactions**
  - [ ] Implement batched write API (multiple `put`/`del` operations in a single wal record / group).
  - [ ] Support simple atomic batches per shard.
  - [ ] (Optional) Multi-key transactional support with `TxnId` and `LogType` usage.

### 2. WAL & Durability

- [x] Single-file WAL with replay and truncation.
- [x] Sharded WAL with global LSN assignment.
- [ ] **Group commit / WAL sync batching**
  - [ ] Implement a WAL sync coordinator to batch fsyncs for concurrent writers.
  - [ ] Support `WriteOptions::sync` as a hint to wait for the batch rather than individual sync.
- [ ] **WAL segmentation**
  - [ ] Introduce WAL segment manager (e.g., `wal_000001.bin`, `wal_000002.bin`...).
  - [ ] Prune old segments once `notifyFlush` has advanced beyond their LSN range.
- [ ] **Advanced crash safety**
  - [ ] Ensure manifest and level metadata updates are crash-safe (write-ahead of metadata changes).
  - [ ] Add CRC/checksum to WAL records and validate on replay.

### 3. SSTable / Storage Engine

- [x] Multi-level SSTable manager with compaction.
- [x] Sorted runs with block-level Bloom filters and metadata.
- [x] JSON-based SSTable format with Zstd compression.
- [ ] **Binary / block-based SSTable format**
  - [ ] Implement a binary SSTable format (e.g., index block + data blocks + footer) in `BinarySSTableIO`.
  - [ ] Support variable-sized blocks with data alignment and prefix compression.
  - [ ] Wire in via configuration (`features.enableBinarySSTableFormat`).
- [ ] **Compaction policies**
  - [x] Simple compaction based on run count per level.
  - [ ] Byte-based compaction using `maxBytesForLevelBase` and `maxBytesForLevelMultiplier`.
  - [ ] Levelled vs tiered compaction strategies configurable in JSON.
  - [ ] Throttling/background scheduling to avoid compaction spikes.
- [ ] **Space amplification control**
  - [ ] Implement deletion/tombstone GC in compaction (drop fully deleted keys early).
  - [ ] Track per-level sizes and enforce soft/hard limits.

### 4. Caching & Bloom Filters

- [x] Shared block cache, capacity configurable.
- [x] Hot key cache in `SSTableAccessMgr`.
- [ ] **Block cache improvements**
  - [ ] Add metrics for cache hit/miss rate.
  - [ ] Consider LFU or 2Q policies for highly skewed workloads.
  - [ ] Make cache sizing adjustable at runtime via config reload.
- [ ] **Bloom filter tuning**
  - [x] Global config for `bloomFilterItemCount` and `bloomFilterFalsePositiveRate`.
  - [ ] Auto-tune Bloom filter parameters based on observed cardinality and memory targets.
  - [ ] Optional prefix/suffix Bloom filters for range-heavy workloads.

### 5. Concurrency & Scaling

- [x] Shared mutexes for read-mostly structures.
- [x] Background flush and compaction threads.
- [x] WAL sharding for write throughput.
- [ ] **Fine-grained locking**
  - [ ] Reduce coarse-grained locks in `SSTableManager` for high-core counts.
  - [ ] Add per-run / per-level locks where beneficial.
- [ ] **I/O parallelism**
  - [ ] Parallelize compaction reads and writes across multiple runs.
  - [ ] Use asynchronous file IO for large scans and compactions.

### 6. Configuration & Observability

- [x] JSON-based configuration with `getConfig<T>`.
- [x] Config-driven Bloom, block cache, and compaction thresholds.
- [ ] **Config reload / dynamic tuning**
  - [ ] Allow reloading `config/default.json` without restart for certain parameters (e.g., log levels, cache size).
- [ ] **Metrics & introspection**
  - [ ] Export engine stats (per-level sizes, compaction counts, cache stats) via a structured API.
  - [ ] Integrate with existing `PerfMonitor` for end-to-end latency dashboards.

### 7. API & Usability

- [x] RocksDB-like options structs (`DBOptions`, `ReadOptions`, `WriteOptions`).
- [ ] **Error handling & status codes**
  - [ ] Replace exceptions in hot paths with `Status`/`StatusOr` for predictable control flow.
  - [ ] Clearly document error semantics for all public APIs.
- [ ] **Backpressure / flow control**
  - [ ] Expose memtable fullness and compaction backlog to the caller.
  - [ ] Optionally slow down writers when LSM is under heavy compaction pressure.

### 8. Testing & Reliability

- [ ] **Extended unit tests**
  - [ ] Stress tests for WAL replay under partial/invalid logs.
  - [ ] SSTable correctness tests for binary format once implemented.
  - [ ] Compaction tests covering range deletions, overlapping runs, and Bloom filter correctness.
- [ ] **Fault injection**
  - [ ] Simulate disk failures / partial writes in WAL and SSTable IO.
  - [ ] Verify engine behavior under fsync failures and disk full conditions.

---

## Next Steps

Use this checklist to drive the evolution of `LSMEngineLib` toward a fully production-grade, RocksDB-like embedded engine. As you implement features or refine the design, mark the corresponding checkboxes in this README and add new subtasks as needed.
