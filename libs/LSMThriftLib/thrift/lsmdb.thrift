namespace cpp LSMDB
namespace py lsmdb

// Core typedefs for DB/Table/Key abstractions
typedef string DatabaseName
typedef string TableName
typedef string Key
typedef string Value
typedef string JsonRow      // JSON-encoded row or key object
typedef string QueryString  // MiniQuery / SQL-lite style query string

enum StatusCode {
  OK = 0,
  KEY_NOT_FOUND = 1,
  TABLE_NOT_FOUND = 2,
  TABLE_ALREADY_EXISTS = 3,
  DB_NOT_FOUND = 4,
  INVALID_ARGUMENT = 5,
  INTERNAL_ERROR = 6,
  SCHEMA_ERROR = 7,
  CONFIG_ERROR = 8
}

struct ErrorInfo {
  1: StatusCode code,
  2: optional string message,
  3: optional string details
}

// Generic responses
struct VoidResponse {
  1: StatusCode status,
  2: optional ErrorInfo error
}

struct StringResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional string value
}

struct ValueResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional Value value
}

struct ValueListResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional list<Value> values
}

struct JsonRowResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional JsonRow row
}

struct RowListResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional list<JsonRow> rows
}

// Schema definitions
struct ColumnDef {
  1: string name,
  2: string type,
  3: bool primaryKey
}

struct TableSchema {
  1: string name,
  2: list<ColumnDef> columns
}

enum SSTableFormat {
  JSON = 0,
  BINARY = 1
}

struct DatabaseConfiguration {
  1: optional string dataDir,
  2: optional i64 maxLevels,
  3: optional i64 maxRunsPerLevel,
  4: optional i64 blockSize,
  5: optional SSTableFormat sstableFormat,
  6: optional i64 memTableSizeLimit,
  7: optional i64 bloomFilterItemCount,
  8: optional double bloomFilterFalsePositiveRate,
  9: optional i64 bloomFilterMaxMemory,
  10: optional i64 hotCacheSize
}

struct TableInfo {
  1: TableName name,
  2: TableSchema schema
}

struct DatabaseInfo {
  1: DatabaseName name,
  2: list<TableInfo> tables
}

// Requests for row / key based operations
struct RowRequest {
  1: DatabaseName database,
  2: TableName table,
  3: JsonRow row
}

struct RowKeyRequest {
  1: DatabaseName database,
  2: TableName table,
  3: JsonRow key
}

struct RangeScanJsonRequest {
  1: DatabaseName database,
  2: TableName table,
  3: JsonRow startKey,
  4: JsonRow endKey
}

struct KeyRequest {
  1: DatabaseName database,
  2: TableName table,
  3: Key key
}

struct KeyValueRequest {
  1: DatabaseName database,
  2: TableName table,
  3: Key key,
  4: Value value
}

struct RangeScanKeyRequest {
  1: DatabaseName database,
  2: TableName table,
  3: Key startKey,
  4: Key endKey
}

struct QueryRequest {
  1: DatabaseName database,
  2: TableName table,
  3: QueryString query
}

struct TableOpRequest {
  1: DatabaseName database,
  2: TableName table
}

// Database and table management
struct CreateDatabaseRequest {
  1: DatabaseName name,
  2: optional DatabaseConfiguration config
}

struct DatabaseResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional DatabaseInfo database
}

struct DatabaseListResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional list<DatabaseInfo> databases
}

struct CreateTableRequest {
  1: DatabaseName database,
  2: TableSchema schema
}

struct TableResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional TableInfo table
}

struct TableListRequest {
  1: DatabaseName database
}

struct TableListResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional list<TableInfo> tables
}

struct GetConfigRequest {
  1: DatabaseName database
}

struct GetConfigResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional DatabaseConfiguration config
}

struct UpdateConfigRequest {
  1: DatabaseName database,
  2: DatabaseConfiguration config
}

struct UpdateConfigResponse {
  1: StatusCode status,
  2: optional ErrorInfo error,
  3: optional DatabaseConfiguration config
}

service LSMDBService {
  // Legacy simple KV APIs (for backward compatibility)
  void put_legacy(1: string key, 2: string val),
  string get_legacy(1: string key),
  void update_legacy(1: string key, 2: string val),
  void remove_legacy(1: string key),
  map<string,string> rangescan_legacy(1: string startKey, 2: string endKey),
  map<string,string> scan_legacy(),

  // --- Database management ---
  DatabaseResponse createDatabase(1: CreateDatabaseRequest req),
  DatabaseResponse getDatabase(1: DatabaseName name),
  DatabaseListResponse listDatabases(),

  // --- Table management ---
  TableResponse createTable(1: CreateTableRequest req),
  TableResponse getOrCreateTable(1: CreateTableRequest req),
  TableResponse getTable(1: DatabaseName database, 2: TableName table),
  TableListResponse listTables(1: TableListRequest req),

  // --- Row-oriented CRUD ---
  VoidResponse putRow(1: RowRequest req),
  VoidResponse deleteRow(1: RowRequest req),
  JsonRowResponse getRow(1: RowKeyRequest req),
  RowListResponse rangeScanRowsJson(1: RangeScanJsonRequest req),

  // --- Key/value CRUD ---
  VoidResponse put(1: KeyValueRequest req),
  VoidResponse del(1: KeyRequest req),
  ValueResponse get(1: KeyRequest req),
  ValueListResponse rangeScan(1: RangeScanKeyRequest req),

  // --- Query ---
  RowListResponse queryTable(1: QueryRequest req),

  // --- Maintenance ---
  VoidResponse flushTable(1: TableOpRequest req),
  VoidResponse compactTable(1: TableOpRequest req),

  // --- Configuration ---
  GetConfigResponse getDatabaseConfig(1: GetConfigRequest req),
  UpdateConfigResponse updateDatabaseConfig(1: UpdateConfigRequest req)
}