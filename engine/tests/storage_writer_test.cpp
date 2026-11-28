#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <future>
#include <latch>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "storage/db.hpp"
#include "storage/writer.hpp"

using namespace sutra::storage;
namespace fs = std::filesystem;

namespace {
struct TempDir {
  fs::path path =
      fs::temp_directory_path() / ("sutra-writer-" + std::to_string(std::random_device{}()));
  ~TempDir() { fs::remove_all(path); }
};

long long rows(Database& db) {
  auto r = db.read();
  auto s = r->query("SELECT count(*) FROM t");
  s.step();
  return s.int64(0);
}

void insert(Connection& c, int x) { c.query("INSERT INTO t VALUES (?)").bind(x).run(); }

// Holds the writer thread inside an op until release(), so the queue fills up behind it.
struct Gate {
  std::latch entered{1}, open{1};
  void hold(Writer& w) {
    w.post([this](Connection&) {
      entered.count_down();
      open.wait();
    });
    entered.wait();
  }
  void release() { open.count_down(); }
};
}  // namespace

TEST_CASE("100k inserts from 16 producers: no SQLITE_BUSY, > 30k rows/s") {
  TempDir dir;
  Database db{dir.path, 2};
  db.writer().exec("CREATE TABLE t(x INTEGER)");
  std::atomic<int> errors{0};
  constexpr int kThreads = 16, kPer = 100'000 / kThreads;

  const auto t0 = std::chrono::steady_clock::now();
  {
    Writer w{db.writer()};
    std::vector<std::jthread> producers;
    for (int p = 0; p < kThreads; ++p)
      producers.emplace_back([&, p] {
        std::future<void> last;
        for (int i = 0; i < kPer; ++i) {
          auto f = w.submit([x = p * kPer + i](Connection& c) { insert(c, x); });
          if (i == kPer - 1) last = std::move(f);
        }
        try {
          last.get();
        } catch (...) {
          ++errors;
        }
      });
    producers.clear();
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const double rate = 100'000 / secs;
  std::printf("writer: 100k rows in %.3fs = %.0f rows/s\n", secs, rate);

  CHECK(errors == 0);
  CHECK(rows(db) == 100'000);
  CHECK(rate > 30'000);
}

TEST_CASE("one failing op in a batch of 100: 99 commit, 1 error reaches its caller") {
  TempDir dir;
  Database db{dir.path, 2};
  db.writer().exec("CREATE TABLE t(x INTEGER)");
  std::vector<std::future<int>> results;
  {
    Gate gate;  // outlives w: the writer thread may still be inside open.wait()
    Writer w{db.writer()};
    gate.hold(w);  // all 100 ops land in the queue, then in one batch
    for (int i = 0; i < 100; ++i)
      results.push_back(w.submit([i](Connection& c) {
        insert(c, i);
        if (i == 42) throw std::runtime_error{"boom"};
        return i;
      }));
    REQUIRE(w.depth() == 100);
    gate.release();
  }

  int ok = 0, failed = 0;
  for (auto& f : results) {
    try {
      f.get();
      ++ok;
    } catch (const std::runtime_error&) {
      ++failed;
    }
  }
  CHECK(ok == 99);
  CHECK(failed == 1);
  CHECK(rows(db) == 99);
  auto r = db.read();
  auto s = r->query("SELECT count(*) FROM t WHERE x = 42");
  s.step();
  CHECK(s.int64(0) == 0);  // the bad op's own insert was rolled back too
}

TEST_CASE("shutdown with 5k queued ops persists all of them and truncates the WAL") {
  TempDir dir;
  Database db{dir.path, 2};
  db.writer().exec("CREATE TABLE t(x INTEGER)");
  {
    Gate gate;  // outlives w: the writer thread may still be inside open.wait()
    Writer w{db.writer()};
    gate.hold(w);
    for (int i = 0; i < 5000; ++i) w.post([i](Connection& c) { insert(c, i); });
    REQUIRE(w.depth() == 5000);
    gate.release();
  }  // ~Writer drains, then checkpoints
  CHECK(rows(db) == 5000);
  CHECK(fs::file_size(dir.path / "sutra.db-wal") == 0);
}

TEST_CASE("a full queue blocks, then throws Backpressure") {
  TempDir dir;
  Database db{dir.path, 2};
  Gate gate;  // outlives w: the writer thread may still be inside open.wait()
  Writer w{db.writer(), {.capacity = 1, .enqueue_timeout = std::chrono::milliseconds{50}}};
  gate.hold(w);
  w.post([](Connection&) {});  // fills the only slot
  CHECK_THROWS_AS(w.post([](Connection&) {}), Backpressure);
  CHECK(w.depth() == 1);
  gate.release();
}
