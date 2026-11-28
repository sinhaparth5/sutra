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

// --- Database -------------------------------------------------------------------------------

namespace {
std::filesystem::path db_file(const std::filesystem::path& dir) {
  std::filesystem::create_directories(dir);
  return dir / "sutra.db";
}
}  // namespace

Database::Database(const std::filesystem::path& data_dir, std::size_t readers)
    : file_(db_file(data_dir)), writer_(file_, Connection::Mode::ReadWrite) {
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
