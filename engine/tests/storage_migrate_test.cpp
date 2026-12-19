#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <random>
#include <string>
#include <string_view>

#include "storage/db.hpp"

using namespace sutra::storage;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {
struct TempDir {
  fs::path path =
      fs::temp_directory_path() / ("sutra-mig-" + std::to_string(std::random_device{}()));
  TempDir() { fs::create_directories(path); }
  ~TempDir() { fs::remove_all(path); }
};

bool has_table(Connection& c, std::string_view name) {
  auto s = c.query("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?");
  s.bind(name);
  return s.step();
}

long long count(Connection& c, const char* sql) {
  auto s = c.query(sql);
  s.step();
  return s.int64(0);
}
}  // namespace

TEST_CASE("fresh database migrates to latest and re-running is a no-op") {
  TempDir dir;
  {
    Database db{dir.path, 2};
    auto& w = db.writer();
    CHECK(schema_version(w) == 14);
    CHECK(count(w, "PRAGMA auto_vacuum") == 2);  // INCREMENTAL
    for (auto t : {"workflows", "executions", "node_runs", "pinned_data", "credentials", "users",
                   "sessions", "tokens", "workflow_versions"})
      CHECK(has_table(w, t));
    migrate(w);
    CHECK(count(w, "SELECT count(*) FROM schema_migrations") == 14);

    // FK cascade + CHECK constraints are live.
    w.exec("INSERT INTO workflows(id, name, definition_json) VALUES ('w1', 'n', '{}')");
    w.exec(
        "INSERT INTO executions(id, workflow_id, mode, status) VALUES ('e1', 'w1', 'cron', "
        "'QUEUED')");
    CHECK_THROWS_AS(
        w.exec("INSERT INTO executions(id, workflow_id, mode) VALUES ('e2', 'w1', 'bogus')"),
        Error);
    for (auto m : {"subworkflow", "error"})  // v10
      w.exec("INSERT INTO executions(id, workflow_id, mode) VALUES ('" + std::string{m} +
             "', 'w1', '" + m + "')");
    auto ic = w.query("PRAGMA integrity_check");
    REQUIRE(ic.step());
    CHECK(ic.text(0) == "ok");
    w.exec("DELETE FROM workflows WHERE id = 'w1'");
    CHECK(count(w, "SELECT count(*) FROM executions") == 0);
  }
  Database again{dir.path, 2};  // reopen: nothing re-applied
  CHECK(count(again.writer(), "SELECT count(*) FROM schema_migrations") == 14);
}

TEST_CASE("a failing migration rolls back fully and names its number") {
  TempDir dir;
  Connection c{dir.path / "t.db", Connection::Mode::ReadWrite};
  constexpr std::string_view good[] = {"CREATE TABLE a(x)"};
  constexpr std::string_view bad[] = {"CREATE TABLE a(x)", "CREATE TABLE b(x); SELEC broken"};

  migrate(c, good);
  CHECK_THROWS_WITH(migrate(c, bad), ContainsSubstring("migration 2 failed"));
  CHECK(schema_version(c) == 1);
  CHECK(has_table(c, "a"));
  CHECK_FALSE(has_table(c, "b"));  // the half-applied statement was rolled back
}

TEST_CASE("refuses a database newer than the binary") {
  TempDir dir;
  Connection c{dir.path / "t.db", Connection::Mode::ReadWrite};
  constexpr std::string_view two[] = {"CREATE TABLE a(x)", "CREATE TABLE b(x)"};
  migrate(c, two);
  CHECK_THROWS_WITH(migrate(c, std::span(two).first(1)),
                    ContainsSubstring("newer than this binary"));
}
