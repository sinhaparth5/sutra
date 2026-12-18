#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "core/data_tables.hpp"
#include "core/nodes.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {

struct Db {
  fs::path dir = fs::temp_directory_path() / ("sutra-dt-" + std::to_string(std::random_device{}()));
  storage::Database db{dir};
  storage::Writer writer{db.writer()};
  DataTables t{db, writer};
  ~Db() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

const json kColumns = json::array({{{"name", "email"}, {"type", "string"}, {"unique", true}},
                                   {{"name", "visits"}, {"type", "number"}},
                                   {{"name", "vip"}, {"type", "boolean"}},
                                   {{"name", "seen"}, {"type", "date"}},
                                   {{"name", "extra"}, {"type", "json"}}});

unsigned status_of(auto f) {
  try {
    f();
  } catch (const DataTableError& e) {
    return e.status;
  }
  return 0;
}

}  // namespace

TEST_CASE("data tables: columns are checked and values converted", "[datatable]") {
  Db d;
  CHECK(status_of([&] { d.t.create({{"name", ""}, {"columns", json::array()}}); }) == 400);
  CHECK(status_of([&] {
          d.t.create({{"name", "x"}, {"columns", {{{"name", "id"}, {"type", "string"}}}}});
        }) == 400);  // reserved
  CHECK(status_of([&] {
          d.t.create({{"name", "x"}, {"columns", {{{"name", "a"}, {"type", "money"}}}}});
        }) == 400);
  CHECK(status_of([&] {
          d.t.create({{"name", "x"},
                      {"columns",
                       {{{"name", "a"}, {"type", "string"}, {"unique", true}},
                        {{"name", "b"}, {"type", "string"}, {"unique", true}}}}});
        }) == 400);

  const auto table = d.t.create({{"name", "users"}, {"columns", kColumns}});
  CHECK(table["rowCount"] == 0);
  CHECK(d.t.get("users")["id"] == table["id"]);  // by name or id
  CHECK(status_of([&] { d.t.create({{"name", "users"}, {"columns", kColumns}}); }) == 409);
  CHECK(status_of([&] { d.t.get("nope"); }) == 404);

  const auto row = d.t.insert("users", {{"email", "a@x"},
                                        {"visits", "5"},
                                        {"vip", "true"},
                                        {"seen", "2026-12-18T10:00:00Z"},
                                        {"extra", {{"k", 1}}}});
  CHECK(row["visits"] == 5);
  CHECK(row["vip"] == true);
  CHECK(row["extra"]["k"] == 1);
  CHECK(row["id"].is_number_integer());
  const auto sparse = d.t.insert("users", {{"email", "b@x"}});
  CHECK(sparse["visits"].is_null());  // missing columns read as null

  CHECK(status_of([&] { d.t.insert("users", {{"visits", "lots"}}); }) == 400);
  CHECK(status_of([&] { d.t.insert("users", {{"seen", "yesterday"}}); }) == 400);
  CHECK(status_of([&] { d.t.insert("users", {{"nope", 1}}); }) == 400);
  CHECK(status_of([&] { d.t.insert("users", {{"email", "a@x"}}); }) == 409);  // unique
  CHECK(d.t.get("users")["rowCount"] == 2);
}

TEST_CASE("data tables: find, update, delete, upsert and paging", "[datatable]") {
  Db d;
  d.t.create({{"name", "users"}, {"columns", kColumns}});
  for (int i = 0; i < 5; ++i)
    d.t.insert("users", {{"email", "u" + std::to_string(i)}, {"visits", i % 2}});

  CHECK(d.t.find("users", "visits", 1, 100).size() == 2);
  CHECK(d.t.find("users", "visits", "1", 1).size() == 1);              // converted, limited
  CHECK(d.t.find("users", "email", "u3", 10).at(0)["email"] == "u3");  // by the unique key
  CHECK(d.t.find("users", "vip", nullptr, 100).size() == 5);           // missing = null
  CHECK(status_of([&] { d.t.find("users", "nope", 1, 1); }) == 400);

  const auto up = d.t.update_where("users", "visits", 0, {{"vip", true}});
  CHECK(up.size() == 3);
  CHECK(up[0]["vip"] == true);
  CHECK(up[0]["visits"] == 0);  // merged, not replaced
  CHECK(status_of([&] { d.t.update_where("users", "email", "u0", {{"email", "u1"}}); }) == 409);

  const auto first = d.t.rows("users", 0, 2);
  CHECK(first["items"].size() == 2);
  REQUIRE(first["nextCursor"].is_string());
  const auto rest = d.t.rows("users", std::stoll(first["nextCursor"].get<std::string>()), 10);
  CHECK(rest["items"].size() == 3);
  CHECK(rest["nextCursor"].is_null());

  CHECK(d.t.upsert("users", {{"email", "u2"}, {"visits", 9}})["id"] == rest["items"][0]["id"]);
  CHECK(d.t.upsert("users", {{"email", "new"}})["email"] == "new");
  CHECK(d.t.get("users")["rowCount"] == 6);
  CHECK(status_of([&] { d.t.upsert("users", {{"visits", 1}}); }) == 400);  // no key value

  CHECK(d.t.delete_where("users", "visits", 1).size() == 2);
  CHECK(status_of([&] { d.t.delete_row("users", 999999); }) == 404);
  CHECK(d.t.get("users")["rowCount"] == 4);

  // A new unique column needs distinct values; dropping it frees the key.
  auto cols = kColumns;
  cols[0].erase("unique");
  cols[1]["unique"] = true;
  d.t.insert("users", {{"email", "dup"}, {"visits", 0}});
  CHECK(status_of([&] { d.t.update("users", {{"columns", cols}}); }) == 409);
  cols[1].erase("unique");
  CHECK(d.t.update("users", {{"columns", cols}, {"name", "people"}})["name"] == "people");
  d.t.insert("people", {{"email", "u0"}});  // email no longer unique

  d.t.remove("people");
  CHECK(status_of([&] { d.t.get("people"); }) == 404);
  CHECK(d.t.list().empty());
}

TEST_CASE("data tables: concurrent upserts of one key make one row", "[datatable]") {
  Db d;
  d.t.create({{"name", "c"},
              {"columns",
               {{{"name", "k"}, {"type", "string"}, {"unique", true}},
                {{"name", "n"}, {"type", "number"}}}}});
  {
    std::vector<std::jthread> ts;
    for (int i = 0; i < 8; ++i)
      ts.emplace_back([&, i] {
        for (int j = 0; j < 25; ++j) d.t.upsert("c", {{"k", "same"}, {"n", i * 100 + j}});
      });
  }
  CHECK(d.t.get("c")["rowCount"] == 1);
}

TEST_CASE("data tables: row and size limits come from settings", "[datatable]") {
  Db d;
  d.writer
      .submit([](storage::Connection& c) {
        c.exec("INSERT INTO settings(key, value) VALUES ('dataTables.maxRows', '2')");
      })
      .get();
  d.t.create({{"name", "small"}, {"columns", {{{"name", "v"}, {"type", "string"}}}}});
  d.t.insert("small", {{"v", "a"}});
  d.t.insert("small", {{"v", "b"}});
  try {
    d.t.insert("small", {{"v", "c"}});
    FAIL("the third row went in");
  } catch (const DataTableError& e) {
    CHECK(e.status == 409);
    CHECK_THAT(e.what(), ContainsSubstring("dataTables.maxRows"));
  }
  // insert_many is all or nothing.
  d.t.delete_row("small", d.t.rows("small", 0, 1)["items"][0]["id"].get<std::int64_t>());
  CHECK(status_of([&] { d.t.insert_many("small", {{{"v", "x"}}, {{"v", "y"}}}); }) == 409);
  CHECK(d.t.get("small")["rowCount"] == 1);

  d.writer
      .submit([](storage::Connection& c) {
        c.exec("INSERT INTO settings(key, value) VALUES ('dataTables.maxBytes', '20')");
      })
      .get();
  CHECK(status_of([&] { d.t.insert("small", {{"v", std::string(30, 'x')}}); }) == 409);
}

TEST_CASE("dataTable node: operations per item, exists routes true and false", "[datatable]") {
  Db d;
  d.t.create(
      {{"name", "seen"}, {"columns", {{{"name", "guid"}, {"type", "string"}, {"unique", true}}}}});
  const auto run = [&](json params, std::vector<json> in) {
    Items items;
    for (auto& j : in) items.push_back({.json = std::move(j), .binary = {}, .paired = {}});
    Node node;
    NodeContext ctx{.node = node,
                    .inputs = {std::move(items)},
                    .parameters = std::move(params),
                    .execution = {},
                    .upstream = {},
                    .log = {},
                    .emit = {},
                    .respond = {},
                    .credential = {},
                    .run_workflow = {},
                    .workflow = {},
                    .tables = &d.t};
    return data_table_node(ctx, {});
  };
  const json in = {{"guid", "a"}};
  const auto ins =
      run({{"table", "seen"}, {"operation", "upsert"}, {"values", {{"guid", "{{ $json.guid }}"}}}},
          {in, {{"guid", "b"}}, in});
  CHECK(ins.at("main").size() == 3);
  CHECK(ins.at("main")[2].paired->item == 2);
  CHECK(d.t.get("seen")["rowCount"] == 2);

  const auto ex = run({{"table", "seen"},
                       {"operation", "exists"},
                       {"filterColumn", "guid"},
                       {"filterValue", "{{ $json.guid }}"}},
                      {{{"guid", "a"}}, {{"guid", "z"}}});
  REQUIRE(ex.at("true").size() == 1);
  CHECK(ex.at("true")[0].json["guid"] == "a");
  CHECK(ex.at("false")[0].json["guid"] == "z");
  CHECK(!ex.contains("main"));

  const auto got = run({{"table", "seen"}, {"operation", "get"}, {"limit", 1}}, {json::object()});
  CHECK(got.at("main").size() == 1);

  CHECK_THROWS_WITH(run({{"table", "seen"}, {"operation", "delete"}}, {json::object()}),
                    ContainsSubstring("filterColumn"));
  const auto del = run(
      {{"table", "seen"}, {"operation", "delete"}, {"filterColumn", "guid"}, {"filterValue", "a"}},
      {json::object()});
  CHECK(del.at("main")[0].json["guid"] == "a");
  CHECK(d.t.get("seen")["rowCount"] == 1);
}
