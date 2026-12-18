#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <sstream>
#include <string>

#include "core/nodes.hpp"

using namespace sutra;
using json = nlohmann::json;

namespace {

// SUTRA_TEST_POSTGRES="host=... port=... dbname=... user=... password=..." (CI's service
// container; locally e.g. `docker run -e POSTGRES_PASSWORD=sutra -p 5432:5432 postgres:17-alpine`).
json credential() {
  const char* env = std::getenv("SUTRA_TEST_POSTGRES");
  if (!env) return nullptr;
  json d = json::object();
  std::istringstream in{env};
  for (std::string kv; in >> kv;) {
    const auto eq = kv.find('=');
    const auto k = kv.substr(0, eq);
    d[k == "dbname" ? "database" : k] = kv.substr(eq + 1);
  }
  return {{"id", "pg"}, {"name", "pg"}, {"type", "postgres"}, {"data", d}};
}

Items run(const json& cred, json params,
          Items in = {{.json = json::object(), .binary = {}, .paired = {}}}) {
  params["credential"] = "pg";
  Node node;
  NodeContext ctx{.node = node,
                  .inputs = {std::move(in)},
                  .parameters = params,
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = [&](const std::string&, std::string_view) { return cred; },
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  return postgres_node(ctx, {}).at("main");
}

Items sql(const json& cred, const std::string& q, json args = json::array()) {
  return run(cred, {{"query", q}, {"queryParams", std::move(args)}});
}

}  // namespace

TEST_CASE("postgres: parameters are bound, rows map to JSON, insert and update return rows",
          "[postgres]") {
  const auto cred = credential();
  if (cred.is_null()) SKIP("SUTRA_TEST_POSTGRES is not set");

  sql(cred, "DROP TABLE IF EXISTS sutra_pg_test");
  CHECK(sql(cred,
            "CREATE TABLE sutra_pg_test (id int PRIMARY KEY, name text, ok bool, price numeric, "
            "tags jsonb, at timestamptz, note text)")[0]
            .json == json{{"rowCount", 0}});

  // insert: one row per item, values from each item through expressions.
  Items in;
  for (int i = 1; i <= 2; ++i)
    in.push_back(
        {.json = {{"id", i}, {"name", "n" + std::to_string(i)}}, .binary = {}, .paired = {}});
  const auto ins = run(cred,
                       {{"operation", "insert"},
                        {"table", "sutra_pg_test"},
                        {"values",
                         {{"id", "{{ $json.id }}"},
                          {"name", "{{ $json.name }}"},
                          {"ok", true},
                          {"price", "12.50"},
                          {"tags", json{{"a", 1}}},
                          {"at", "2026-01-02T03:04:05+02:00"}}}},
                       in);
  REQUIRE(ins.size() == 2);
  CHECK(ins[1].paired->item == 1);
  CHECK(ins[0].json == json{{"id", 1},
                            {"name", "n1"},
                            {"ok", true},
                            {"price", "12.50"},
                            {"tags", {{"a", 1}}},
                            {"at", "2026-01-02 01:04:05+00"},
                            {"note", nullptr}});

  // A parameter is a value, never SQL.
  const auto evil = "x'; DROP TABLE sutra_pg_test; --";
  CHECK(sql(cred, "SELECT count(*)::int AS n FROM sutra_pg_test WHERE name = $1", {evil})[0].json ==
        json{{"n", 0}});

  const auto up = run(cred, {{"operation", "update"},
                             {"table", "sutra_pg_test"},
                             {"keyColumn", "id"},
                             {"values", {{"id", 2}, {"note", "hi"}}}});
  REQUIRE(up.size() == 1);
  CHECK(up[0].json["note"] == "hi");
  CHECK(sql(cred, "UPDATE sutra_pg_test SET ok = false")[0].json == json{{"rowCount", 2}});
  CHECK(sql(cred, "SELECT id FROM sutra_pg_test ORDER BY id").size() == 2);

  CHECK_THROWS(sql(cred, "SELECT * FROM no_such_table"));
  sql(cred, "DROP TABLE sutra_pg_test");
}

TEST_CASE("postgres: a wrong password fails the node", "[postgres]") {
  auto cred = credential();
  if (cred.is_null()) SKIP("SUTRA_TEST_POSTGRES is not set");
  cred["data"]["password"] = "wrong";
  CHECK_THROWS(sql(cred, "SELECT 1"));
}
