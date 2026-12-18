#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdlib>
#include <sstream>
#include <string>
#include <thread>

#include "core/nodes.hpp"

using namespace sutra;
using json = nlohmann::json;

namespace {

// SUTRA_TEST_MYSQL="host=127.0.0.1 port=3306 database=sutra user=root password=sutra" (CI's
// service container; locally e.g. `docker run -e MYSQL_ROOT_PASSWORD=sutra -e
// MYSQL_DATABASE=sutra -p 3306:3306 mysql:8.4`). The same tests pass against mariadb:11.
json credential() {
  const char* env = std::getenv("SUTRA_TEST_MYSQL");
  if (!env) return nullptr;
  json d = json::object();
  std::istringstream in{env};
  for (std::string kv; in >> kv;) {
    const auto eq = kv.find('=');
    d[kv.substr(0, eq)] = kv.substr(eq + 1);
  }
  return {{"id", "my"}, {"name", "my"}, {"type", "mysql"}, {"data", d}};
}

Items run(const json& cred, json params,
          Items in = {{.json = json::object(), .binary = {}, .paired = {}}}) {
  params["credential"] = "my";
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
  return mysql_node(ctx, {}).at("main");
}

Items sql(const json& cred, const std::string& q, json args = json::array()) {
  return run(cred, {{"query", q}, {"queryParams", std::move(args)}});
}

}  // namespace

TEST_CASE("mysql: parameters are bound, rows map to JSON, insert and update report counts",
          "[mysql]") {
  const auto cred = credential();
  if (cred.is_null()) SKIP("SUTRA_TEST_MYSQL is not set");

  sql(cred, "DROP TABLE IF EXISTS sutra_my_test");
  CHECK(sql(cred,
            "CREATE TABLE sutra_my_test (id int AUTO_INCREMENT PRIMARY KEY, name text, ok bool, "
            "big bigint unsigned, price decimal(10,2), ratio double, at timestamp NULL, "
            "raw varbinary(8), note text, doc json)")[0]
            .json == json{{"rowCount", 0}});

  // insert: one statement per item, values from each item through expressions.
  Items in;
  for (int i = 1; i <= 2; ++i)
    in.push_back({.json = {{"name", "n" + std::to_string(i)}}, .binary = {}, .paired = {}});
  const auto ins = run(cred,
                       {{"operation", "insert"},
                        {"table", "sutra_my_test"},
                        {"values",
                         {{"name", "{{ $json.name }}"},
                          {"ok", true},
                          {"big", 18446744073709551615ull},
                          {"price", "12.50"},
                          {"ratio", 0.25},
                          {"at", "2026-01-02 03:04:05"},
                          {"doc", json{{"a", 1}}}}}},
                       in);
  REQUIRE(ins.size() == 2);
  CHECK(ins[0].json == json{{"rowCount", 1}, {"insertId", 1}});
  CHECK(ins[1].json == json{{"rowCount", 1}, {"insertId", 2}});
  CHECK(ins[1].paired->item == 1);

  sql(cred, "UPDATE sutra_my_test SET raw = UNHEX('00FF') WHERE id = ?", {1});
  const auto rows = sql(cred, "SELECT * FROM sutra_my_test ORDER BY id");
  REQUIRE(rows.size() == 2);
  CHECK(rows[0].json == json{{"id", 1},
                             {"name", "n1"},
                             {"ok", 1},
                             {"big", 18446744073709551615ull},
                             {"price", "12.50"},
                             {"ratio", 0.25},
                             {"at", "2026-01-02 03:04:05"},
                             {"raw", "AP8="},
                             {"note", nullptr},
                             {"doc", {{"a", 1}}}});

  // A parameter is a value, never SQL.
  const auto evil = "x'; DROP TABLE sutra_my_test; --";
  CHECK(sql(cred, "SELECT count(*) AS n FROM sutra_my_test WHERE name = ?", {evil})[0].json ==
        json{{"n", 0}});

  const auto up = run(cred, {{"operation", "update"},
                             {"table", "sutra_my_test"},
                             {"keyColumn", "id"},
                             {"values", {{"id", 2}, {"note", "hi"}}}});
  CHECK(up[0].json == json{{"rowCount", 1}});
  CHECK(sql(cred, "SELECT note FROM sutra_my_test WHERE id = 2")[0].json == json{{"note", "hi"}});

  // A value longer than the first fetch buffer comes back whole.
  const std::string long_text(5000, 'x');
  sql(cred, "UPDATE sutra_my_test SET note = ? WHERE id = 1", {long_text});
  CHECK(sql(cred, "SELECT note FROM sutra_my_test WHERE id = 1")[0].json["note"] == long_text);

  CHECK_THROWS(sql(cred, "SELECT * FROM no_such_table"));
  CHECK_THROWS(sql(cred, "SELECT ?", json::array()));  // placeholder count mismatch
  sql(cred, "DROP TABLE sutra_my_test");
}

TEST_CASE("mysql: a wrong password fails the node", "[mysql]") {
  auto cred = credential();
  if (cred.is_null()) SKIP("SUTRA_TEST_MYSQL is not set");
  cred["data"]["password"] = "wrong";
  CHECK_THROWS(sql(cred, "SELECT 1"));
}

// Needs a server with TLS on and a self-signed certificate, as mysql:8.4 sets up by default.
TEST_CASE("mysql: sslMode require uses TLS, disable doesn't, verify-full checks the cert",
          "[mysql]") {
  auto cred = credential();
  if (cred.is_null()) SKIP("SUTRA_TEST_MYSQL is not set");
  const auto cipher = [&](const char* mode) {
    cred["data"]["sslMode"] = mode;
    return sql(cred, "SHOW SESSION STATUS LIKE 'Ssl_cipher'")[0].json["Value"].get<std::string>();
  };
  CHECK_FALSE(cipher("require").empty());
  CHECK(cipher("disable").empty());
  // Through "localhost" rather than 127.0.0.1, which the connector exempts from the check. MySQL's
  // self-signed certificate fails it; MariaDB 11.4+ proves its own with a signature only a server
  // holding the password's hash can make, which the connector accepts.
  const bool maria = sql(cred, "SELECT VERSION() AS v")[0].json["v"].get<std::string>().find(
                         "MariaDB") != std::string::npos;
  cred["data"]["sslMode"] = "verify-full";
  cred["data"]["host"] = "localhost";
  if (maria)
    CHECK_NOTHROW(sql(cred, "SELECT 1"));
  else
    CHECK_THROWS_WITH(sql(cred, "SELECT 1"), Catch::Matchers::ContainsSubstring("certificate"));
  cred["data"]["sslMode"] = "require";
  CHECK(sql(cred, "SELECT 1 AS one")[0].json == json{{"one", 1}});  // "localhost" is TCP
  cred["data"]["sslMode"] = "sometimes";
  CHECK_THROWS(sql(cred, "SELECT 1"));
}

TEST_CASE("mysql: stopping the execution kills the running query", "[mysql]") {
  const auto cred = credential();
  if (cred.is_null()) SKIP("SUTRA_TEST_MYSQL is not set");
  Node node;
  const json params = {{"credential", "my"}, {"query", "SELECT SLEEP(20) AS s"}};
  NodeContext ctx{.node = node,
                  .inputs = {{{.json = json::object(), .binary = {}, .paired = {}}}},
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
  std::stop_source stop;
  std::jthread stopper{[&] {
    std::this_thread::sleep_for(std::chrono::milliseconds{500});
    stop.request_stop();
  }};
  const auto t0 = std::chrono::steady_clock::now();
  try {
    mysql_node(ctx, stop.get_token());
  } catch (const std::exception&) {  // a killed SLEEP returns 1; other statements fail instead
  }
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds{10});
}
