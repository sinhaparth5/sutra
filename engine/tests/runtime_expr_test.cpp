#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdlib>
#include <stdexcept>

#include "core/executor.hpp"
#include "core/node_types.hpp"
#include "core/nodes.hpp"
#include "core/runner.hpp"
#include "runtime/expr.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;

namespace {

Item item_of(json j) { return Item{.json = std::move(j), .binary = {}, .paired = {}}; }

NodeContext context(const Node& node, std::vector<Items> inputs = {}, ExecutionInfo info = {},
                    std::function<const Outputs*(std::string_view)> upstream = {}) {
  return {.node = node,
          .inputs = std::move(inputs),
          .parameters = {},
          .execution = std::move(info),
          .upstream = std::move(upstream),
          .log = {},
          .emit = {},
          .respond = {},
          .credential = {},
          .run_workflow = {},
          .workflow = {},
          .tables = {}};
}

json resolve(const json& params, const json& item = json::object(), std::size_t index = 0) {
  const Node node;
  const auto ctx = context(node);
  expr::Resolver r{ctx};
  return r.resolve(params, item_of(item), index);
}

}  // namespace

TEST_CASE("expr parse splits literals and expressions", "[expr]") {
  using Segs = std::vector<std::pair<bool, std::string>>;
  const auto segs = [](std::string_view s) {
    Segs out;
    for (auto& g : expr::parse(s)) out.emplace_back(g.expr, g.text);
    return out;
  };
  CHECK(segs("plain") == Segs{{false, "plain"}});
  CHECK(segs("a{{ x }}b{{y}}") == Segs{{false, "a"}, {true, " x "}, {false, "b"}, {true, "y"}});
  CHECK(segs("{{ {a:1}.a }}") == Segs{{true, " {a:1}.a "}});
  CHECK(segs("{{ '}}' }}") == Segs{{true, " '}}' "}});
  CHECK(segs(R"({{ "a\"}}" }})") == Segs{{true, R"( "a\"}}" )"}});
  CHECK(segs("{{ {b:{a:1}} }}") == Segs{{true, " {b:{a:1}} "}});
  CHECK(segs("x }} y") == Segs{{false, "x }} y"}});
  CHECK_THROWS_AS(expr::parse("{{ 1 "), std::invalid_argument);
  CHECK_THROWS_AS(expr::parse("{{ '}} "), std::invalid_argument);
}

TEST_CASE("expr single expressions keep their json type", "[expr]") {
  const json item{{"count", 2}, {"user", {{"id", 7}}}};
  CHECK(resolve("{{ 1 + 1 }}") == 2);
  CHECK(resolve("{{ 1.5 }}") == 1.5);
  CHECK(resolve("{{ $json }}", item) == item);
  CHECK(resolve("{{ null }}").is_null());
  CHECK(resolve("{{ undefined }}").is_null());
  CHECK(resolve("{{ true }}") == true);
  CHECK(resolve("{{ [1, 'a'] }}") == json{1, "a"});
  CHECK(resolve("{{ {a:1}.a }}") == 1);
  CHECK(resolve("{{ '}}' }}") == "}}");
  CHECK(resolve("{{ $json.count + 1 }}", item) == 3);
  CHECK(resolve("{{ $json.missing }}", item).is_null());
  CHECK(resolve("{{ $itemIndex }}", item, 4) == 4);
  CHECK(resolve("{{ 1 // trailing comment }}") == 1);
}

TEST_CASE("expr templates concatenate", "[expr]") {
  const json item{{"name", "ada"}, {"tags", {"x"}}};
  CHECK(resolve("n={{ 1 + 1 }}") == "n=2");
  CHECK(resolve("hi {{ $json.name }}!", item) == "hi ada!");
  CHECK(resolve("{{ $json.tags }} / {{ null }}|", item) == R"(["x"] / |)");
  CHECK(resolve(" {{ 1 }}") == " 1");  // not a single expression: a string
  CHECK(resolve("no braces") == "no braces");
}

TEST_CASE("expr walks objects and arrays", "[expr]") {
  const json params{
      {"a", {{"b", "{{ $json.v }}"}}}, {"list", {"{{ $json.v * 2 }}", 3, "lit"}}, {"n", 1}};
  CHECK(resolve(params, {{"v", 5}}) == json{{"a", {{"b", 5}}}, {"list", {10, 3, "lit"}}, {"n", 1}});
}

TEST_CASE("expr resolver binds each item and reuses its sandbox", "[expr]") {
  const Node node;
  const auto ctx = context(node);
  expr::Resolver r{ctx};
  CHECK(r.resolve("{{ $json.v + $itemIndex }}", item_of({{"v", 1}}), 0) == 1);
  CHECK(r.resolve("{{ $json.v + $itemIndex }}", item_of({{"v", 10}}), 1) == 11);
  CHECK(r.resolve("{{ $json.v + $itemIndex }}", item_of(json::object()), 2).is_null());  // NaN
}

TEST_CASE("expr errors name the parameter path and source", "[expr]") {
  CHECK_THROWS_WITH(resolve(json{{"body", {{"title", "x {{ $json.a.b }}"}}}}),
                    ContainsSubstring("parameters.body.title: TypeError") &&
                        ContainsSubstring("in {{ $json.a.b }}"));
  CHECK_THROWS_WITH(resolve(json{{"list", {"ok", "{{ ( }}"}}}),
                    ContainsSubstring("parameters.list[1]: SyntaxError"));
  CHECK_THROWS_WITH(resolve(json{{"u", "{{ 1"}}), Equals("parameters.u: unclosed '{{'"));
}

TEST_CASE("expr check reports syntax errors only", "[expr]") {
  CHECK(!expr::check("{{ $json.a.b }} and {{ 1 }}"));
  CHECK(!expr::check("no braces }}"));
  CHECK(expr::check("{{ 1").value() == "unclosed '{{'");
  CHECK(expr::check("{{ {{ x }} }}").value().starts_with("SyntaxError"));
}

TEST_CASE("expression error becomes a node error, not a crash", "[expr]") {
  Node node;
  node.name = "Set";
  NodeContext ctx{.node = node,
                  .inputs = {Items{Item{}}},
                  .parameters = {{"fields", {{{"name", "x"}, {"value", "{{ nope() }}"}}}}},
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = {},
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  struct Runner : NodeRunner {
    NodeResult run(NodeContext& c, std::stop_token) override { return set_fields(c); }
  } runner;
  auto res = run_node(runner, ctx, *builtin_node_type("setFields"), {});
  REQUIRE(!res);
  CHECK_THAT(res.error().message, ContainsSubstring("parameters.fields[0].value: ReferenceError") &&
                                      ContainsSubstring("in {{ nope() }}"));
}

TEST_CASE("expr context bindings", "[expr]") {
  const Node node;
  Items in{item_of({{"n", 1}}), item_of({{"n", 2}})};
  in[0].binary = BinaryRef{.key = "k", .mime_type = "text/plain", .file_name = "a.txt", .size = 3};
  const Outputs fetch{{"main", {item_of({{"id", 42}})}}};
  const auto ctx = context(
      node, {in}, {.id = "e1", .workflow_id = "w1", .mode = "test", .workflow_name = "Flow"},
      [&](std::string_view n) { return n == "Fetch" ? &fetch : nullptr; });
  expr::Resolver r{ctx};
  const auto at = [&](const std::string& e, std::size_t i = 0) {
    return r.resolve("{{ " + e + " }}", in[i], i);
  };

  CHECK(at("$json.n", 1) == 2);
  CHECK(at("$itemIndex", 1) == 1);
  CHECK(at("$binary.fileName") == "a.txt");
  CHECK(at("$binary", 1).is_null());
  CHECK(at("$input.all().length") == 2);
  CHECK(at("[$input.first().json.n, $input.last().json.n, $input.item.json.n]", 1) ==
        json{1, 2, 2});
  CHECK(at("$node['Fetch'].json.id") == 42);
  CHECK(at("$node.Fetch.all().length") == 1);
  CHECK_THROWS_WITH(at("$node['Nope'].json"),
                    ContainsSubstring(R"($node["Nope"]: no node by that name has run yet)"));
  CHECK(at("[$execution.id, $execution.mode, $workflow.id, $workflow.name]") ==
        json{"e1", "test", "w1", "Flow"});
  CHECK(at("$now.toMillis() === Date.parse($now) && $now.endsWith('Z')") == true);
  CHECK(at("$today.endsWith('T00:00:00.000Z') && $today.toMillis() <= $now.toMillis()") == true);

  for (const auto* write : {"$json.n = 5", "$json = 1", "$node.Fetch.json.id = 1", "$env.X = 1",
                            "$input.item.json.n = 1", "$now.toMillis = 1"})
    CHECK_THROWS_WITH(at(write), ContainsSubstring("TypeError"));
}

TEST_CASE("expr $env is allowlist only", "[expr]") {
  const Node node;
  const auto ctx = context(node);
  ::setenv("SUTRA_TEST_FOO", "bar", 1);
  ::unsetenv("SUTRA_EXPR_ENV_ALLOWLIST");
  const auto env = [&] {
    expr::Resolver r{ctx};
    return r.resolve("{{ [$env.SUTRA_TEST_FOO, typeof $env.HOME] }}", item_of({}), 0);
  };
  CHECK(env() == json{nullptr, "undefined"});
  ::setenv("SUTRA_EXPR_ENV_ALLOWLIST", "SUTRA_TEST_FOO,,UNSET_ONE", 1);
  CHECK(env() == json{"bar", "undefined"});
  ::unsetenv("SUTRA_EXPR_ENV_ALLOWLIST");
  ::unsetenv("SUTRA_TEST_FOO");
}

TEST_CASE("expr $node reaches across 3 hops in a real execution", "[expr]") {
  Workflow wf;
  wf.name = "hops";
  const auto add = [&](std::string name, std::string type, json params = json::object()) {
    Node n;
    n.id = n.name = std::move(name);
    n.type = std::move(type);
    n.parameters = std::move(params);
    wf.nodes.push_back(std::move(n));
  };
  const auto field = [](std::string name, json value) {
    return json{{"fields", {{{"name", std::move(name)}, {"value", std::move(value)}}}}};
  };
  add("Start", "manualTrigger");
  add("Fetch User", "setFields", field("id", 42));
  add("A", "setFields", field("a", 1));
  add("B", "setFields", field("b", 2));
  add("Use", "setFields", field("user", R"({{ $node["Fetch User"].json.id + $workflow.name }})"));
  for (auto [s, t] :
       {std::pair{"Start", "Fetch User"}, {"Fetch User", "A"}, {"A", "B"}, {"B", "Use"}})
    wf.edges.push_back({.source = s, .source_port = "main", .target = t, .target_port = 0});

  WorkerPool pool{2};
  Executor ex{pool, builtin_registry()};
  ExecutionRequest req;
  req.start = "Start";
  req.info.mode = "test";
  const auto res = ex.run(wf, req);
  INFO(res.error);
  REQUIRE(res.status == "SUCCESS");
  CHECK(res.nodes.at("Use").outputs.at("main").at(0).json.at("user") == "42hops");
}
