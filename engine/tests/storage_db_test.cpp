#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "storage/db.hpp"

using namespace sutra::storage;
namespace fs = std::filesystem;

namespace {
struct TempDir {
  fs::path path =
      fs::temp_directory_path() / ("sutra-test-" + std::to_string(std::random_device{}()));
  ~TempDir() { fs::remove_all(path); }
};

void check_pragmas(Connection& c) {
  auto text = [&](const char* p) {
    auto s = c.query(p);
    REQUIRE(s.step());
    return std::string{s.text(0)};
  };
  auto num = [&](const char* p) {
    auto s = c.query(p);
    REQUIRE(s.step());
    return s.int64(0);
  };
  CHECK(text("PRAGMA journal_mode") == "wal");
  CHECK(num("PRAGMA synchronous") == 1);  // NORMAL
  CHECK(num("PRAGMA busy_timeout") == 5000);
  CHECK(num("PRAGMA foreign_keys") == 1);
  CHECK(num("PRAGMA cache_size") == -32000);
  CHECK(num("PRAGMA temp_store") == 2);  // MEMORY
}
}  // namespace

TEST_CASE("pragmas are applied on writer and reader connections") {
  TempDir dir;
  Database db{dir.path / "nested", 2};
  REQUIRE(fs::exists(dir.path / "nested" / "sutra.db"));
  check_pragmas(db.writer());
  auto r = db.read();
  check_pragmas(*r);
  CHECK_THROWS_AS(r->exec("CREATE TABLE nope(x)"), Error);
}

TEST_CASE("typed bind and column round-trip") {
  TempDir dir;
  Database db{dir.path, 2};
  auto& w = db.writer();
  w.exec("CREATE TABLE t(i INTEGER, r REAL, s TEXT, b BLOB, n)");
  const std::vector<unsigned char> bytes{0, 1, 255};
  w.query("INSERT INTO t VALUES (?, ?, ?, ?, ?)").bind(42, 1.5, "hi", bytes, nullptr).run();

  auto r = db.read();
  auto s = r->query("SELECT i, r, s, b, n FROM t");
  REQUIRE(s.step());
  CHECK(s.int64(0) == 42);
  CHECK(s.real(1) == 1.5);
  CHECK(s.text(2) == "hi");
  CHECK(std::vector(s.blob(3).begin(), s.blob(3).end()) == bytes);
  CHECK(s.is_null(4));
  CHECK_FALSE(s.step());
  CHECK_THROWS_AS(w.query("SELEC nope"), Error);
}

TEST_CASE("100 concurrent readers alongside a writer never see SQLITE_BUSY") {
  TempDir dir;
  Database db{dir.path};
  db.writer().exec("CREATE TABLE t(x INTEGER)");

  std::atomic<bool> done{false};
  std::atomic<int> errors{0};
  std::atomic<long> reads{0};
  std::vector<std::jthread> readers;
  for (int i = 0; i < 100; ++i) {
    readers.emplace_back([&] {
      while (!done) {
        try {
          auto c = db.read();
          auto s = c->query("SELECT count(*) FROM t");
          if (s.step()) ++reads;  // Catch2 assertions aren't thread-safe
        } catch (const Error&) {
          ++errors;
        }
      }
    });
  }

  auto& w = db.writer();
  for (int i = 0; i < 2000; ++i) w.query("INSERT INTO t VALUES (?)").bind(i).run();
  done = true;
  readers.clear();

  CHECK(errors == 0);
  CHECK(reads > 0);
  auto r = db.read();
  auto s = r->query("SELECT count(*) FROM t");
  REQUIRE(s.step());
  CHECK(s.int64(0) == 2000);
}
