#pragma once

#include <concepts>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace sutra::storage {

struct Error : std::runtime_error {
  Error(int code, const std::string& what) : std::runtime_error(what), code(code) {}
  int code;  // SQLite extended result code
};

// Handle to a cached prepared statement. Resets itself (and clears bindings) when it goes out of
// scope, so a finished read never pins a WAL snapshot. One live Stmt per SQL string per connection.
class Stmt {
 public:
  Stmt(Stmt&& o) noexcept : s_(std::exchange(o.s_, nullptr)) {}
  Stmt(const Stmt&) = delete;
  Stmt& operator=(const Stmt&) = delete;
  Stmt& operator=(Stmt&&) = delete;
  ~Stmt();

  // Binds every argument positionally, starting at ?1.
  template <class... A>
  Stmt& bind(const A&... args) {
    int i = 0;
    (bind_one(++i, args), ...);
    return *this;
  }
  // Binds one argument at ?i (from 1): for a value whose type differs by row, such as NULL.
  template <class A>
  Stmt& bind_at(int i, const A& arg) {
    bind_one(i, arg);
    return *this;
  }

  bool step();  // true while a row is available
  void run() {
    while (step()) {
    }
  }

  std::int64_t int64(int col) const;
  double real(int col) const;
  std::string_view text(int col) const;  // valid until the next step()
  std::span<const unsigned char> blob(int col) const;
  bool is_null(int col) const;

 private:
  friend class Connection;
  explicit Stmt(sqlite3_stmt* s) : s_(s) {}

  template <std::integral T>
  void bind_one(int i, T v) {
    bind_one(i, static_cast<std::int64_t>(v));
  }
  void bind_one(int i, std::int64_t v);
  void bind_one(int i, double v);
  void bind_one(int i, std::string_view v);
  void bind_one(int i, std::span<const unsigned char> v);
  void bind_one(int i, std::nullptr_t);

  sqlite3_stmt* s_;
};

// RAII sqlite3* with the standard pragmas applied and a prepared-statement cache.
// Not thread-safe: use from one thread at a time (opened with SQLITE_OPEN_NOMUTEX).
class Connection {
 public:
  enum class Mode { ReadWrite, ReadOnly };
  Connection(const std::filesystem::path& file, Mode mode);
  Connection(Connection&&) noexcept;
  Connection& operator=(Connection&&) = delete;
  ~Connection();

  void exec(std::string_view sql);  // one or more statements, results discarded
  Stmt query(std::string_view sql);

 private:
  struct Finalize {
    void operator()(sqlite3_stmt* s) const;
  };
  sqlite3* db_;
  std::unordered_map<std::string, std::unique_ptr<sqlite3_stmt, Finalize>> cache_;
};

// Forward-only migrations: migrations[i] is schema version i+1, each applied in its own
// BEGIN IMMEDIATE transaction. Throws Error ("migration N failed: ...") after rolling back, or if
// the DB is newer than the list (downgrade protection). Already-applied versions are skipped.
void migrate(Connection& c, std::span<const std::string_view> migrations);
void migrate(Connection& c);  // the built-in schema
int schema_version(Connection& c);

// <data_dir>/sutra.db, migrated to the latest schema: one read-write connection plus a pool of
// read-only ones.
// Writes go through a storage::Writer built on writer(); readers lease a connection here.
class Database {
 public:
  class Lease {
   public:
    Lease(Lease&& o) noexcept : db_(std::exchange(o.db_, nullptr)), c_(o.c_) {}
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    Lease& operator=(Lease&&) = delete;
    ~Lease();
    Connection& operator*() const { return *c_; }
    Connection* operator->() const { return c_; }

   private:
    friend class Database;
    Lease(Database* db, Connection* c) : db_(db), c_(c) {}
    Database* db_;
    Connection* c_;
  };

  // readers == 0 picks hardware threads (min 2). Creates data_dir if missing.
  explicit Database(const std::filesystem::path& data_dir, std::size_t readers = 0);

  Connection& writer() { return writer_; }
  Lease read();  // blocks until a reader is free
  const std::filesystem::path& file() const { return file_; }

 private:
  std::filesystem::path file_;
  Connection writer_;  // opened first: it creates the file and switches it to WAL
  std::vector<Connection> readers_;
  std::vector<Connection*> free_;
  std::mutex mu_;
  std::condition_variable cv_;
};

}  // namespace sutra::storage
