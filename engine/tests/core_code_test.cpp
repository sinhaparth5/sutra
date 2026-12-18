#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>
#include <vector>

#include "core/executor.hpp"
#include "core/node_types.hpp"
#include "core/nodes.hpp"
#include "core/validate.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;

namespace {

struct Run {
  NodeResult res;
  std::vector<std::string> logs;
  json items() const {  // main output as [json...]
    json out = json::array();
    for (const auto& it : res.value().at("main")) out.push_back(it.json);
    return out;
  }
};

Run code(const std::string& body, const json& inputs = json::array(),
         const std::string& mode = "runOnceForAllItems", std::int64_t timeout_ms = 0) {
  Node node;
  node.name = "Code";
  node.timeout_ms = timeout_ms;
  Items in;
  for (const auto& j : inputs) in.push_back(Item{.json = j, .binary = {}, .paired = {}});
  Run r;
  NodeContext ctx{.node = node,
                  .inputs = {in},
                  .parameters = {{"code", body}, {"mode", mode}},
                  .execution = {},
                  .upstream = {},
                  .log = [&](std::string_view l) { r.logs.emplace_back(l); },
                  .emit = {},
                  .respond = {},
                  .credential = {},
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  struct Runner : NodeRunner {
    NodeResult run(NodeContext& c, std::stop_token stop) override { return code_node(c, stop); }
  } runner;
  r.res = run_node(runner, ctx, *builtin_node_type("code"), {});
  return r;
}

std::string error(const Run& r) { return r.res ? "<no error>" : r.res.error().message; }

}  // namespace

TEST_CASE("code: map / filter / reduce over items", "[code]") {
  const json in = {{{"n", 1}}, {{"n", 2}}, {{"n", 3}}};
  CHECK(code("return items.map(i => ({ n: i.json.n * 10 }));", in).items() ==
        json{{{"n", 10}}, {{"n", 20}}, {{"n", 30}}});
  CHECK(code("return items.filter(i => i.json.n % 2).map(i => i);", in).items() ==
        json{{{"n", 1}}, {{"n", 3}}});
  CHECK(code("return { sum: items.reduce((s, i) => s + i.json.n, 0) };", in).items() ==
        json{{{"sum", 6}}});
  CHECK(code("return [];", in).items() == json::array());
  CHECK(code("return [{ json: { a: $input.all().length, wf: typeof $workflow } }];", in).items() ==
        json{{{"a", 3}, {"wf", "object"}}});
}

TEST_CASE("code: run once per item", "[code]") {
  const auto r =
      code("return { ...$json, i: $itemIndex };", {{{"n", 1}}, {{"n", 2}}}, "runOnceForEachItem");
  CHECK(r.items() == json{{{"n", 1}, {"i", 0}}, {{"n", 2}, {"i", 1}}});
  CHECK(r.res->at("main")[1].paired->item == 1);
  CHECK_THAT(error(code("$json.n = 2; return $json;", {{{"n", 1}}}, "runOnceForEachItem")),
             ContainsSubstring("item 0: TypeError"));
}

TEST_CASE("code: bad return shapes are node errors", "[code]") {
  CHECK_THAT(error(code("return 5;")), ContainsSubstring("Code returned number; return an array"));
  CHECK_THAT(error(code("")), ContainsSubstring("Code returned null"));
  CHECK_THAT(error(code("return [{}, 'x'];")),
             ContainsSubstring("returned item 1: string is not an item"));
  CHECK_THAT(error(code("return { json: 3 };")),
             ContainsSubstring("\"json\" must be an object, got number"));
  CHECK_THAT(error(code("\n\nnope();")),
             ContainsSubstring("ReferenceError") && ContainsSubstring("(line 3)"));
}

TEST_CASE("code: console output is captured and capped", "[code]") {
  const auto r = code("console.log('a', 1, { b: [2] }); console.warn('w'); return [];");
  CHECK(r.logs == std::vector<std::string>{R"(a 1 {"b":[2]})", "[warn] w"});

  const auto big = code(
      "const s = 'x'.repeat(300000); for (let i = 0; i < 10; i++) "
      "console.log(s); return [];");
  REQUIRE(big.res);
  std::size_t total = 0;
  for (const auto& l : big.logs) total += l.size();
  CHECK(total < (1u << 20) + 100);
  CHECK(big.logs.size() == 4);
  CHECK_THAT(big.logs.back(), ContainsSubstring("[console output capped at 1 MB]"));
}

TEST_CASE("code: timeout and out-of-memory are node errors", "[code]") {
  CHECK_THAT(error(code("while (true) {}", json::array(), "runOnceForAllItems", 200)),
             ContainsSubstring("timed out after 200 ms"));
  CHECK_THAT(error(code("const a = []; while (true) a.push(new Array(1e5).fill(1.5));")),
             ContainsSubstring("ran out of memory"));
  CHECK(code("return [{ ok: 1 }];").items() == json{{{"ok", 1}}});  // runtime recovered
}

TEST_CASE("code: validation compiles the body instead of reading {{ }}", "[code]") {
  CHECK(!check_code("return [{json: {a: 1}}];"));
  CHECK_THAT(check_code("const x = ;\nreturn x;").value(), ContainsSubstring("SyntaxError"));

  Workflow wf;
  Node t, c;
  t.id = t.name = "t";
  t.type = "manualTrigger";
  c.id = c.name = "c";
  c.type = "code";
  c.parameters = {{"code", "return [{json: {a: 1}}];"}};
  wf.nodes = {t, c};
  wf.edges = {{.source = "t", .source_port = "main", .target = "c", .target_port = 0}};
  CHECK(validate(wf, builtin_node_type).empty());
  wf.nodes[1].parameters["code"] = "return (";
  const auto d = validate(wf, builtin_node_type);
  REQUIRE(d.size() == 1);
  CHECK(d[0].path == "nodes[1].parameters.code");
}

TEST_CASE("code: console output lands on the node run", "[code]") {
  Workflow wf;
  Node t, c;
  t.id = t.name = "t";
  t.type = "manualTrigger";
  c.id = c.name = "c";
  c.type = "code";
  c.parameters = {{"code", "console.log('hi', $node.t.all().length); return items;"}};
  wf.nodes = {t, c};
  wf.edges = {{.source = "t", .source_port = "main", .target = "c", .target_port = 0}};
  WorkerPool pool{2};
  Executor ex{pool, builtin_registry()};
  ExecutionRequest req;
  req.start = "t";
  req.info.mode = "test";
  const auto res = ex.run(wf, req);
  INFO(res.error);
  REQUIRE(res.status == "SUCCESS");
  CHECK(res.nodes.at("c").logs == "hi 1\n");
}
