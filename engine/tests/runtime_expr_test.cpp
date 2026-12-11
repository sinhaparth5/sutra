#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <stdexcept>

#include "core/node_types.hpp"
#include "core/nodes.hpp"
#include "core/runner.hpp"
#include "runtime/expr.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;

namespace {

json resolve(const json& params, const json& item = json::object(), std::size_t index = 0) {
  expr::Resolver r;
  return r.resolve(params, item, index);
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
  expr::Resolver r;
  CHECK(r.resolve("{{ $json.v + $itemIndex }}", {{"v", 1}}, 0) == 1);
  CHECK(r.resolve("{{ $json.v + $itemIndex }}", {{"v", 10}}, 1) == 11);
  CHECK(r.resolve("{{ $json.v + $itemIndex }}", json::object(), 2).is_null());  // NaN -> null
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
                  .emit = {}};
  struct Runner : NodeRunner {
    NodeResult run(NodeContext& c, std::stop_token) override { return set_fields(c); }
  } runner;
  auto res = run_node(runner, ctx, *builtin_node_type("setFields"), {});
  REQUIRE(!res);
  CHECK_THAT(res.error().message, ContainsSubstring("parameters.fields[0].value: ReferenceError") &&
                                      ContainsSubstring("in {{ nope() }}"));
}
