#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>
#include <vector>

#include "core/nodes.hpp"

using namespace sutra;
using json = nlohmann::json;

namespace {

Items items(const std::vector<json>& js) {
  Items out;
  for (const auto& j : js) out.push_back({.json = j, .binary = {}, .paired = {}});
  return out;
}

struct Fixture {
  Node node;
  NodeContext ctx;
  Fixture(json params, Items in)
      : ctx{.node = node,
            .inputs = {std::move(in)},
            .parameters = std::move(params),
            .execution = {},
            .upstream = {},
            .log = {},
            .emit = {},
            .respond = {},
            .credential = {},
            .run_workflow = {}} {}
};

std::vector<json> jsons(const Outputs& out, const std::string& port) {
  std::vector<json> v;
  if (const auto it = out.find(port); it != out.end())
    for (const auto& i : it->second) v.push_back(i.json);
  return v;
}

}  // namespace

TEST_CASE("conditions: operators and coercion") {
  struct Row {
    json left;
    std::string op;
    json right;
    std::string type;
    bool want;
  };
  const std::vector<Row> rows = {
      // number
      {"10", "gt", 9, "number", true},
      {10, "gt", "9", "number", true},
      {" 10 ", "eq", 10, "number", true},
      {"10abc", "gt", 9, "number", false},
      {nullptr, "lt", 9, "number", false},
      {nullptr, "ne", 9, "number", false},
      {5, "gte", 5, "number", true},
      {5, "lte", 4.5, "number", false},
      {true, "eq", 1, "number", true},
      // string
      {"abc", "eq", "abc", "string", true},
      {"abc", "ne", "abd", "string", true},
      {10, "eq", "10", "string", true},
      {"hello world", "contains", "lo w", "string", true},
      {"hello", "notContains", "x", "string", true},
      {nullptr, "notContains", "x", "string", false},
      {"hello", "startsWith", "he", "string", true},
      {"hello", "endsWith", "lo", "string", true},
      {"a-123", "regex", "^a-\\d+$", "string", true},
      {"", "isEmpty", nullptr, "string", true},
      {nullptr, "isEmpty", nullptr, "string", true},
      {"x", "isNotEmpty", nullptr, "string", true},
      {nullptr, "isNotEmpty", nullptr, "string", false},
      {"b", "gt", "a", "string", true},
      // boolean
      {true, "isTrue", nullptr, "boolean", true},
      {"false", "isFalse", nullptr, "boolean", true},
      {nullptr, "isFalse", nullptr, "boolean", false},
      {0, "eq", false, "boolean", true},
      {"yes", "eq", true, "boolean", false},
      // date
      {"2024-01-02", "gt", "2024-01-01T23:59:59Z", "date", true},
      {"2024-01-01T10:00:00+02:00", "eq", "2024-01-01T08:00:00Z", "date", true},
      {"2024-01-01T00:00:00.500Z", "gt", "2024-01-01T00:00:00Z", "date", true},
      {"2024-01-01", "eq", 1704067200000, "date", true},
      {"not a date", "lt", "2024-01-01", "date", false},
      // exists (any type)
      {0, "exists", nullptr, "string", true},
      {nullptr, "exists", nullptr, "number", false},
      {nullptr, "notExists", nullptr, "date", true},
  };
  for (const auto& r : rows) {
    INFO(r.left.dump() << " " << r.op << " " << r.right.dump() << " as " << r.type);
    CHECK(condition_holds(
              {{"left", r.left}, {"operator", r.op}, {"right", r.right}, {"type", r.type}}) ==
          r.want);
  }
  CHECK_THROWS(condition_holds({{"left", 1}, {"operator", "contains"}, {"type", "number"}}));
  CHECK_THROWS(condition_holds({{"left", 1}, {"operator", "eq"}, {"type", "money"}}));
}

TEST_CASE("if: routes per item, and/or combine") {
  const json cond = {
      {"left", "{{ $json.total }}"}, {"operator", "gt"}, {"right", 100}, {"type", "number"}};
  Fixture f{{{"conditions", {cond}}}, items({{{"total", 150}}, {{"total", "50"}}, json::object()})};
  auto out = if_node(f.ctx);
  CHECK(jsons(out, "true") == std::vector<json>{{{"total", 150}}});
  CHECK(jsons(out, "false").size() == 2);
  CHECK(out["false"][1].paired->item == 2);

  const json even = {
      {"left", "{{ $json.total }}"}, {"operator", "eq"}, {"right", 50}, {"type", "number"}};
  Fixture any{{{"combine", "or"}, {"conditions", {cond, even}}}, items({{{"total", 50}}})};
  CHECK(jsons(if_node(any.ctx), "true").size() == 1);
  Fixture all{{{"combine", "and"}, {"conditions", {cond, even}}}, items({{{"total", 50}}})};
  CHECK(jsons(if_node(all.ctx), "true").empty());
}

TEST_CASE("switch: rules, fallback, expression mode") {
  const auto rule = [](int v) {
    return json{
        {"conditions",
         {{{"left", "{{ $json.n }}"}, {"operator", "eq"}, {"right", v}, {"type", "number"}}}}};
  };
  const auto in = items({{{"n", 1}}, {{"n", 2}}, {{"n", 3}}});

  // No match, no fallback: the item is dropped.
  Fixture drop{{{"rules", {rule(1), rule(2)}}}, in};
  auto out = switch_node(drop.ctx);
  CHECK(jsons(out, "case_0") == std::vector<json>{{{"n", 1}}});
  CHECK(jsons(out, "case_1") == std::vector<json>{{{"n", 2}}});
  CHECK(!out.contains("fallback"));

  Fixture fb{{{"rules", {rule(1), rule(1)}}, {"fallback", true}}, in};
  out = switch_node(fb.ctx);
  CHECK(jsons(out, "case_0").size() == 1);  // first match wins
  CHECK(!out.contains("case_1"));
  CHECK(jsons(out, "fallback").size() == 2);

  Fixture ex{{{"mode", "expression"}, {"output", "{{ $json.n }}"}}, in};
  out = switch_node(ex.ctx);
  CHECK(jsons(out, "case_1") == std::vector<json>{{{"n", 1}}});
  CHECK(jsons(out, "case_3") == std::vector<json>{{{"n", 3}}});
}

TEST_CASE("setFields: set, rename, remove, keepOnlySet, typed values") {
  const json item = {{"a", {{"b", 1}, {"c", 2}}}, {"old", "v"}, {"n", "41"}};
  Fixture f{{{"fields",
              {{{"name", "a.d"}, {"type", "number"}, {"value", "{{ $json.n }}"}},
               {{"name", "s"}, {"type", "string"}, {"value", 5}},
               {{"name", "flag"}, {"type", "boolean"}, {"value", "true"}},
               {{"name", "obj"}, {"type", "json"}, {"value", "{\"k\":[1]}"}},
               {{"name", "deep.new.x"}, {"value", "y"}}}},
             {"rename", {{{"from", "old"}, {"to", "renamed.v"}}, {{"from", "nope"}, {"to", "z"}}}},
             {"remove", {"a.c", "n", "absent.path"}}},
            items({item})};
  const json want = {
      {"a", {{"b", 1}, {"d", 41}}}, {"renamed", {{"v", "v"}}},        {"s", "5"}, {"flag", true},
      {"obj", {{"k", {1}}}},        {"deep", {{"new", {{"x", "y"}}}}}};
  CHECK(jsons(set_fields(f.ctx), "main") == std::vector<json>{want});

  Fixture only{{{"keepOnlySet", true},
                {"fields", {{{"name", "x"}, {"value", "1"}}}},
                {"rename", {{{"from", "old"}, {"to", "o"}}}}},
               items({item})};
  CHECK(jsons(set_fields(only.ctx), "main") == std::vector<json>{{{"o", "v"}, {"x", "1"}}});

  Fixture bad{{{"fields", {{{"name", "x"}, {"type", "number"}, {"value", "abc"}}}}}, items({item})};
  CHECK_THROWS(set_fields(bad.ctx));
}

TEST_CASE("native nodes are registered with runners and schemas") {
  for (const char* t : {"manualTrigger", "if", "switch", "setFields", "merge"}) {
    INFO(t);
    const auto* s = builtin_registry().find(t);
    REQUIRE(s);
    REQUIRE(s->make);
    Fixture f{json::object(), {}};
    CHECK(s->make()->run(f.ctx, {}).has_value());
  }
  const auto& if_schema = builtin_registry().find("if")->schema;
  CHECK(if_schema["required"] == json::array({"conditions"}));
  CHECK(if_schema["properties"]["conditions"]["items"]["required"] ==
        json::array({"left", "operator"}));
  CHECK(builtin_registry().find("setFields")->schema["properties"]["fields"]["items"]["required"] ==
        json::array({"name"}));
  Fixture f{json::object(), {}};
  CHECK(jsons(manual_trigger(f.ctx), "main") == std::vector<json>{json::object()});
}

TEST_CASE("merge append keeps input order and skips empty inputs") {
  Fixture f(json::object(), items({{{"a", 1}}, {{"a", 2}}}));
  f.ctx.inputs.push_back({});  // input 1 skipped
  f.ctx.inputs.push_back(items({{{"c", 1}}}));
  const auto out = merge(f.ctx).at("main");
  REQUIRE(out.size() == 3);
  CHECK(out[0].json == json{{"a", 1}});
  CHECK(out[1].json == json{{"a", 2}});
  CHECK(out[2].json == json{{"c", 1}});
  CHECK(out[1].paired->item == 1);
  CHECK(out[2].paired->input == 2);
  CHECK(out[2].paired->item == 0);
}

TEST_CASE("merge joinByKey") {
  const Items left = items({{{"id", 1}, {"l", "x"}},
                            {{"id", 2}, {"l", "y"}},
                            {{"l", "no id"}},
                            {{"id", nullptr}, {"l", "null id"}}});
  const Items right = items({{{"uid", 1}, {"r", "a"}},
                             {{"uid", 1}, {"r", "b"}},
                             {{"uid", 3}, {"r", "c"}},
                             {{"r", "no uid"}},
                             {{"uid", nullptr}, {"r", "null uid"}}});
  json p = {{"mode", "joinByKey"}, {"input1Field", "id"}, {"input2Field", "uid"}};

  SECTION("inner: duplicate keys give one row per pair; missing/null keys never match") {
    Fixture f(p, left);
    f.ctx.inputs.push_back(right);
    const auto out = merge(f.ctx).at("main");
    REQUIRE(out.size() == 2);
    CHECK(out[0].json == json{{"id", 1}, {"l", "x"}, {"uid", 1}, {"r", "a"}});
    CHECK(out[1].json == json{{"id", 1}, {"l", "x"}, {"uid", 1}, {"r", "b"}});
    CHECK(out[1].paired->item == 0);
  }
  SECTION("left keeps unmatched input 1 items") {
    p["join"] = "left";
    Fixture f(p, left);
    f.ctx.inputs.push_back(right);
    const auto out = merge(f.ctx).at("main");
    REQUIRE(out.size() == 5);
    CHECK(out[2].json == json{{"id", 2}, {"l", "y"}});
    CHECK(out[3].json == json{{"l", "no id"}});
  }
  SECTION("dot paths and input 2 winning on clashes") {
    Fixture f({{"mode", "joinByKey"}, {"input1Field", "k.v"}, {"input2Field", "k.v"}},
              items({{{"k", {{"v", "1"}}}, {"x", 1}}}));
    f.ctx.inputs.push_back(items({{{"k", {{"v", "1"}}}, {"x", 2}}}));
    CHECK(jsons(merge(f.ctx), "main") == std::vector<json>{{{"k", {{"v", "1"}}}, {"x", 2}}});
  }
  SECTION("skipped input 2: inner is empty") {
    Fixture f(p, left);  // inputs[1] absent
    CHECK(merge(f.ctx).at("main").empty());
  }
  SECTION("missing field parameter throws") {
    Fixture f({{"mode", "joinByKey"}, {"input1Field", "id"}}, left);
    CHECK_THROWS(merge(f.ctx));
  }
}

TEST_CASE("merge waitForAll passes input 1 through; bad mode throws") {
  Fixture f({{"mode", "waitForAll"}}, items({{{"a", 1}}}));
  f.ctx.inputs.push_back(items({{{"b", 1}}}));
  CHECK(jsons(merge(f.ctx), "main") == std::vector<json>{{{"a", 1}}});
  f.ctx.parameters = {{"mode", "zip"}};
  CHECK_THROWS(merge(f.ctx));
}

TEST_CASE("filter keeps matching items on main and the rest on discarded") {
  Fixture f{{{"conditions",
              {{{"left", "{{ $json.n }}"}, {"operator", "gt"}, {"right", 1}, {"type", "number"}}}}},
            items({{{"n", 1}}, {{"n", 2}}, {{"n", 3}}})};
  const auto out = filter_node(f.ctx);
  CHECK(jsons(out, "main") == std::vector<json>{{{"n", 2}}, {{"n", 3}}});
  CHECK(jsons(out, "discarded") == std::vector<json>{{{"n", 1}}});
}

TEST_CASE("noOp passes, stopAndError throws its resolved message, wait checks its unit") {
  Fixture f{{{"message", "bad {{ $json.n }}"}, {"unit", "weeks"}}, items({{{"n", 7}}})};
  CHECK(jsons(no_op(f.ctx), "main") == std::vector<json>{{{"n", 7}}});
  CHECK_THROWS_WITH(stop_and_error(f.ctx), "bad 7");
  CHECK_THROWS_WITH(wait_node(f.ctx, {}), "unit must be seconds, minutes, hours or days");
  Fixture past{{{"until", "2000-01-01T00:00:00Z"}}, items({{{"n", 1}}})};
  CHECK(jsons(wait_node(past.ctx, {}), "main") == std::vector<json>{{{"n", 1}}});
  Fixture none{{{"workflowId", "x"}}, items({})};
  CHECK_THROWS_WITH(execute_workflow(none.ctx, {}),
                    "executeWorkflow needs sutra serve (no stored workflows here)");
}
