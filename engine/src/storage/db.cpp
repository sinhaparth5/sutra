#include "storage/db.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <thread>

namespace sutra::storage {
namespace {

// Applied to every connection. journal_mode is persistent in the file; on read-only connections
// it just reads back the mode the writer already set.
constexpr const char* kPragmas =
    "PRAGMA journal_mode=WAL;"
    "PRAGMA synchronous=NORMAL;"
    "PRAGMA busy_timeout=5000;"
    "PRAGMA foreign_keys=ON;"
    "PRAGMA cache_size=-32000;"
    "PRAGMA temp_store=MEMORY;";

[[noreturn]] void fail(sqlite3* db, int rc) {
  throw Error{rc, std::string{"sqlite: "} + (db ? sqlite3_errmsg(db) : sqlite3_errstr(rc))};
}

}  // namespace

// --- Stmt -----------------------------------------------------------------------------------

Stmt::~Stmt() {
  if (!s_) return;
  sqlite3_reset(s_);
  sqlite3_clear_bindings(s_);
}

bool Stmt::step() {
  const int rc = sqlite3_step(s_);
  if (rc == SQLITE_ROW) return true;
  if (rc == SQLITE_DONE) return false;
  fail(sqlite3_db_handle(s_), rc);
}

#define SUTRA_BIND(call)                        \
  if (const int rc = (call); rc != SQLITE_OK) { \
    fail(sqlite3_db_handle(s_), rc);            \
  }

void Stmt::bind_one(int i, std::int64_t v) { SUTRA_BIND(sqlite3_bind_int64(s_, i, v)) }
void Stmt::bind_one(int i, double v) { SUTRA_BIND(sqlite3_bind_double(s_, i, v)) }
void Stmt::bind_one(int i, std::nullptr_t) { SUTRA_BIND(sqlite3_bind_null(s_, i)) }
void Stmt::bind_one(int i, std::string_view v) {
  SUTRA_BIND(sqlite3_bind_text64(s_, i, v.data(), v.size(), SQLITE_TRANSIENT, SQLITE_UTF8))
}
void Stmt::bind_one(int i, std::span<const unsigned char> v){
    SUTRA_BIND(sqlite3_bind_blob64(s_, i, v.data(), v.size(), SQLITE_TRANSIENT))}
#undef SUTRA_BIND

std::int64_t Stmt::int64(int col) const {
  return sqlite3_column_int64(s_, col);
}
double Stmt::real(int col) const { return sqlite3_column_double(s_, col); }
bool Stmt::is_null(int col) const { return sqlite3_column_type(s_, col) == SQLITE_NULL; }

std::string_view Stmt::text(int col) const {
  const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(s_, col));
  return p ? std::string_view{p, static_cast<std::size_t>(sqlite3_column_bytes(s_, col))}
           : std::string_view{};
}

std::span<const unsigned char> Stmt::blob(int col) const {
  const auto* p = static_cast<const unsigned char*>(sqlite3_column_blob(s_, col));
  return {p, p ? static_cast<std::size_t>(sqlite3_column_bytes(s_, col)) : 0};
}

// --- Connection -----------------------------------------------------------------------------

void Connection::Finalize::operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); }

Connection::Connection(const std::filesystem::path& file, Mode mode) : db_(nullptr) {
  const int flags =
      SQLITE_OPEN_NOMUTEX |
      (mode == Mode::ReadOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
  if (const int rc = sqlite3_open_v2(file.c_str(), &db_, flags, nullptr); rc != SQLITE_OK) {
    const Error err{rc, std::string{"sqlite: cannot open "} + file.string() + ": " +
                            (db_ ? sqlite3_errmsg(db_) : sqlite3_errstr(rc))};
    sqlite3_close(db_);
    throw err;
  }
  sqlite3_extended_result_codes(db_, 1);
  try {
    exec(kPragmas);
  } catch (...) {
    sqlite3_close(db_);
    throw;
  }
}

Connection::Connection(Connection&& o) noexcept
    : db_(std::exchange(o.db_, nullptr)), cache_(std::move(o.cache_)) {}

Connection::~Connection() {
  cache_.clear();  // statements must be finalized before close
  sqlite3_close(db_);
}

void Connection::exec(std::string_view sql) {
  const std::string s{sql};
  char* msg = nullptr;
  if (const int rc = sqlite3_exec(db_, s.c_str(), nullptr, nullptr, &msg); rc != SQLITE_OK) {
    const std::string what = std::string{"sqlite: "} + (msg ? msg : sqlite3_errstr(rc));
    sqlite3_free(msg);
    throw Error{rc, what};
  }
}

Stmt Connection::query(std::string_view sql) {
  auto [it, inserted] = cache_.try_emplace(std::string{sql});
  if (inserted) {
    sqlite3_stmt* s = nullptr;
    const int rc = sqlite3_prepare_v3(db_, sql.data(), static_cast<int>(sql.size()),
                                      SQLITE_PREPARE_PERSISTENT, &s, nullptr);
    if (rc != SQLITE_OK) {
      cache_.erase(it);
      fail(db_, rc);
    }
    it->second.reset(s);
  }
  return Stmt{it->second.get()};
}

// --- Migrations -----------------------------------------------------------------------------

namespace {
// Append only. Never edit a shipped entry: its index is its version.
constexpr std::string_view kMigrations[] = {
    // v1
    R"sql(
CREATE TABLE workflows(
  id              TEXT PRIMARY KEY,
  name            TEXT NOT NULL,
  active          INTEGER NOT NULL DEFAULT 0,
  definition_json TEXT NOT NULL,
  version         INTEGER NOT NULL DEFAULT 1,
  settings_json   TEXT,
  created_at      TEXT,
  updated_at      TEXT
);
CREATE TABLE executions(
  id               TEXT PRIMARY KEY,
  workflow_id      TEXT REFERENCES workflows(id) ON DELETE CASCADE,
  workflow_version INTEGER,
  mode             TEXT CHECK(mode IN ('manual','cron','webhook','test','cli')),
  status           TEXT CHECK(status IN ('QUEUED','RUNNING','SUCCESS','FAILED','CANCELED','INTERRUPTED')),
  started_at       TEXT,
  finished_at      TEXT,
  error            TEXT
);
CREATE INDEX executions_workflow_started ON executions(workflow_id, started_at DESC);
CREATE INDEX executions_status ON executions(status);
CREATE TABLE node_runs(
  id           INTEGER PRIMARY KEY,
  execution_id TEXT REFERENCES executions(id) ON DELETE CASCADE,
  node_id      TEXT,
  status       TEXT,
  started_at   TEXT,
  duration_ms  INTEGER,
  item_count   INTEGER,
  input_zst    BLOB,
  output_zst   BLOB,
  error        TEXT
);
CREATE INDEX node_runs_execution ON node_runs(execution_id);
CREATE TABLE pinned_data(
  workflow_id TEXT REFERENCES workflows(id) ON DELETE CASCADE,
  node_id     TEXT,
  data_zst    BLOB,
  PRIMARY KEY(workflow_id, node_id)
);
)sql",
    // v2: crash recovery (#39) re-enqueues from the stored start node and trigger items.
    R"sql(
ALTER TABLE executions ADD COLUMN retry_of TEXT;
ALTER TABLE executions ADD COLUMN start_node TEXT;
ALTER TABLE executions ADD COLUMN trigger_zst BLOB;
)sql",
    // v3: retention (#40) prunes by started_at.
    R"sql(
CREATE INDEX executions_started ON executions(started_at);
)sql",
    // v4: the inspector's output pane (#50) shows Code node console lines after the run.
    R"sql(
ALTER TABLE node_runs ADD COLUMN logs TEXT;
)sql",
    // v5: the executions list (#52) filters by status, mode or workflow and pages newest first by
    // id; (col, id) walks each filter in page order instead of sorting every match.
    R"sql(
DROP INDEX executions_status;
CREATE INDEX executions_status_id ON executions(status, id);
CREATE INDEX executions_mode_id ON executions(mode, id);
CREATE INDEX executions_workflow_id ON executions(workflow_id, id);
)sql",
    // v6: credential vault (#55/#56). key_id names the master key a row was encrypted under, so a
    // start with the wrong key fails before any decrypt.
    R"sql(
CREATE TABLE credentials(
  id         TEXT PRIMARY KEY,
  name       TEXT NOT NULL,
  type       TEXT NOT NULL,
  key_id     TEXT NOT NULL,
  ciphertext BLOB NOT NULL,
  iv         BLOB NOT NULL,
  tag        BLOB NOT NULL,
  created_at TEXT,
  updated_at TEXT
);
)sql",
    // v7: single-user auth (#69). Only hashes: argon2id for the password, SHA-256 for session ids
    // and API tokens.
    R"sql(
CREATE TABLE users(
  id            INTEGER PRIMARY KEY,
  name          TEXT NOT NULL UNIQUE,
  password_hash TEXT NOT NULL,
  created_at    TEXT
);
CREATE TABLE sessions(
  id           TEXT PRIMARY KEY,
  user_id      INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
  created_at   TEXT NOT NULL,
  expires_at   TEXT NOT NULL,
  last_seen_at TEXT NOT NULL
);
CREATE TABLE tokens(
  id         TEXT PRIMARY KEY,
  name       TEXT NOT NULL,
  hash       TEXT NOT NULL UNIQUE,
  created_at TEXT
);
)sql",
    // v8: first-run setup page (#70): the admin's email, for login and password reset.
    "ALTER TABLE users ADD COLUMN email TEXT;",
    // v9: password reset by email (#71). Only the SHA-256 of a reset token; settings holds the
    // email sender (a credential id, from-address and the link base URL).
    R"sql(
CREATE TABLE password_resets(
  hash       TEXT PRIMARY KEY,
  expires_at TEXT NOT NULL
);
CREATE TABLE settings(
  key   TEXT PRIMARY KEY,
  value TEXT NOT NULL
);
)sql",
    // v10: sub-workflow (executeWorkflow) and error-workflow runs (#72). SQLite cannot alter a
    // CHECK, so the stored table SQL is edited in place (sqlite.org/lang_altertable.html §7).
    R"sql(
PRAGMA writable_schema=ON;
UPDATE sqlite_schema
SET sql = replace(sql, '''test'',''cli'')', '''test'',''cli'',''subworkflow'',''error'')')
WHERE type = 'table' AND name = 'executions';
PRAGMA writable_schema=RESET;
)sql",
    // v11: Data Tables (#86), user tables for state across runs (core/data_tables). A row's
    // `key` is its unique column's value (JSON text), so upsert and lookups by it are one index
    // seek; row_count and bytes are kept by triggers for the size limits.
    R"sql(
CREATE TABLE data_tables(
  id           TEXT PRIMARY KEY,
  name         TEXT NOT NULL UNIQUE,
  columns_json TEXT NOT NULL,
  row_count    INTEGER NOT NULL DEFAULT 0,
  bytes        INTEGER NOT NULL DEFAULT 0,
  created_at   TEXT NOT NULL,
  updated_at   TEXT NOT NULL
);
CREATE TABLE data_table_rows(
  id          INTEGER PRIMARY KEY,
  table_id    TEXT NOT NULL REFERENCES data_tables(id) ON DELETE CASCADE,
  key         TEXT,
  values_json TEXT NOT NULL,
  created_at  TEXT NOT NULL,
  updated_at  TEXT NOT NULL
);
CREATE INDEX data_table_rows_table ON data_table_rows(table_id, id);
CREATE UNIQUE INDEX data_table_rows_key ON data_table_rows(table_id, key);
CREATE TRIGGER data_table_rows_ins AFTER INSERT ON data_table_rows BEGIN
  UPDATE data_tables SET row_count = row_count + 1, bytes = bytes + length(NEW.values_json)
  WHERE id = NEW.table_id;
END;
CREATE TRIGGER data_table_rows_upd AFTER UPDATE OF values_json ON data_table_rows BEGIN
  UPDATE data_tables SET bytes = bytes - length(OLD.values_json) + length(NEW.values_json)
  WHERE id = NEW.table_id;
END;
CREATE TRIGGER data_table_rows_del AFTER DELETE ON data_table_rows BEGIN
  UPDATE data_tables SET row_count = row_count - 1, bytes = bytes - length(OLD.values_json)
  WHERE id = OLD.table_id;
END;
)sql",
    // v12: workflow version history (#90). Each save keeps its definition (zstd, storage/codec);
    // api_workflows prunes all but the newest versions and any an execution ran.
    R"sql(
CREATE TABLE workflow_versions(
  workflow_id    TEXT NOT NULL REFERENCES workflows(id) ON DELETE CASCADE,
  version        INTEGER NOT NULL,
  definition_zst BLOB NOT NULL,
  saved_at       TEXT NOT NULL,
  note           TEXT,
  PRIMARY KEY(workflow_id, version)
) WITHOUT ROWID;
)sql",
    // v13: dashboard stats (#93) count runs per day and read 24 h durations by started_at; with
    // status and finished_at in the index that is an index-only scan. Retention's started_at
    // range still uses it.
    R"sql(
DROP INDEX executions_started;
CREATE INDEX executions_started_status ON executions(started_at, status, finished_at);
)sql",
    // v14: MCP server (#96). A token works for /api/v1 (scope 'api', `sutra token`) or for /mcp
    // ('mcp', made in Settings), never both, so an AI client's token cannot edit workflows.
    "ALTER TABLE tokens ADD COLUMN scope TEXT NOT NULL DEFAULT 'api';",
};
}  // namespace

int schema_version(Connection& c) {
  c.exec(
      "CREATE TABLE IF NOT EXISTS schema_migrations(version INTEGER PRIMARY KEY, applied_at TEXT)");
  auto s = c.query("SELECT coalesce(max(version), 0) FROM schema_migrations");
  s.step();
  return static_cast<int>(s.int64(0));
}

void migrate(Connection& c, std::span<const std::string_view> migrations) {
  const int known = static_cast<int>(migrations.size());
  const int current = schema_version(c);
  if (current > known)
    throw Error{SQLITE_ERROR, "database schema v" + std::to_string(current) +
                                  " is newer than this binary (v" + std::to_string(known) +
                                  "); refusing to start"};
  for (int v = current + 1; v <= known; ++v) {
    c.exec("BEGIN IMMEDIATE");
    try {
      c.exec(migrations[static_cast<std::size_t>(v - 1)]);
      c.query("INSERT INTO schema_migrations VALUES (?, strftime('%Y-%m-%dT%H:%M:%fZ', 'now'))")
          .bind(v)
          .run();
      c.exec("COMMIT");
    } catch (const Error& e) {
      c.exec("ROLLBACK");
      throw Error{e.code, "migration " + std::to_string(v) + " failed: " + e.what()};
    }
  }
}

void migrate(Connection& c) {
  // Pruning frees pages with PRAGMA incremental_vacuum. Switching auto_vacuum on an existing file
  // takes a VACUUM, which cannot run inside a migration's transaction: done once, here.
  const bool incremental = [&] {
    auto s = c.query("PRAGMA auto_vacuum");
    s.step();
    return s.int64(0) == 2;
  }();  // the statement must be reset before VACUUM
  if (!incremental) c.exec("PRAGMA auto_vacuum = INCREMENTAL; VACUUM");
  migrate(c, kMigrations);
}

// --- Database -------------------------------------------------------------------------------

namespace {
std::filesystem::path db_file(const std::filesystem::path& dir) {
  std::filesystem::create_directories(dir);
  return dir / "sutra.db";
}
}  // namespace

Database::Database(const std::filesystem::path& data_dir, std::size_t readers)
    : file_(db_file(data_dir)), writer_(file_, Connection::Mode::ReadWrite) {
  migrate(writer_);
  if (readers == 0) readers = std::max(2u, std::thread::hardware_concurrency());
  readers_.reserve(readers);  // free_ points into it; must never reallocate
  for (std::size_t i = 0; i < readers; ++i) {
    readers_.emplace_back(file_, Connection::Mode::ReadOnly);
    free_.push_back(&readers_.back());
  }
}

Database::Lease Database::read() {
  std::unique_lock lock{mu_};
  cv_.wait(lock, [&] { return !free_.empty(); });
  Connection* c = free_.back();
  free_.pop_back();
  return Lease{this, c};
}

Database::Lease::~Lease() {
  if (!db_) return;
  {
    const std::lock_guard lock{db_->mu_};
    db_->free_.push_back(c_);
  }
  db_->cv_.notify_one();
}

}  // namespace sutra::storage
