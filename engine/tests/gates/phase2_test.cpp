// Phase 2 exit gate: the QuickJS runtime end to end. Run with `ctest -L gate-phase2`.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <latch>
#include <string>
#include <thread>

#include "core/executor.hpp"
#include "core/node_types.hpp"
#include "core/nodes.hpp"
#include "runtime/expr.hpp"
#include "runtime/js.hpp"

using namespace sutra;
using namespace std::chrono_literals;
using json = nlohmann::json;

namespace {

Item item_of(json j) { return Item{.json = std::move(j), .binary = {}, .paired = {}}; }

NodeContext context(const Node& node, std::vector<Items> inputs = {}) {
  return {.node = node,
          .inputs = std::move(inputs),
          .parameters = {},
          .execution = {},
          .upstream = {},
          .log = {},
          .emit = {},
          .respond = {},
          .credential = {},
          .run_workflow = {},
          .workflow = {},
          .tables = {}};
}

json resolve(const json& params, const json& item = json::object()) {
  const Node node;
  const auto ctx = context(node);
  expr::Resolver r{ctx};
  return r.resolve(params, item_of(item), 0);
}

std::string code_error(const std::string& code) {
  Node node;
  node.type = "code";
  node.parameters = {{"code", code}};
  auto ctx = context(node, {{item_of({{"a", 1}})}});
  ctx.parameters = node.parameters;
  try {
    code_node(ctx, {});
  } catch (const std::exception& e) {
    return e.what();
  }
  FAIL("code node did not fail");
  return {};
}

}  // namespace

TEST_CASE("phase 2 gate: expressions preserve json types", "[quickjs][gate][gate-phase2]") {
  const json item = {{"n", 7}, {"s", "x"}, {"o", {{"k", true}}}};
  CHECK(resolve("{{ $json.n }}", item) == 7);
  CHECK(resolve("{{ $json.n / 2 }}", item) == 3.5);
  CHECK(resolve("{{ $json.o.k }}", item) == true);
  CHECK(resolve("{{ null }}") == nullptr);
  CHECK(resolve("{{ [1, 'a'] }}") == json{1, "a"});
  CHECK(resolve("{{ $json.o }}", item) == json{{"k", true}});
  CHECK(resolve("n={{ $json.n }}", item) == "n=7");  // templates stay strings
  CHECK(resolve(json{{"deep", {"{{ $json.n + 1 }}"}}}, item) == json{{"deep", {8}}});
}

TEST_CASE("phase 2 gate: $node looks up earlier nodes", "[quickjs][gate][gate-phase2]") {
  Workflow wf;
  wf.name = "gate";
  const auto add = [&](std::string name, std::string type, json params = json::object()) {
    Node n;
    n.id = n.name = std::move(name);
    n.type = std::move(type);
    n.parameters = std::move(params);
    wf.nodes.push_back(std::move(n));
  };
  add("Start", "manualTrigger");
  add("Seed", "setFields", {{"fields", {{{"name", "id"}, {"value", 42}, {"type", "number"}}}}});
  add("Code", "code",
      {{"code", "return items.map(i => ({json: {sum: i.json.id + $node['Seed'].json.id}}))"}});
  add("Use", "setFields",
      {{"fields",
        {{{"name", "v"},
          {"value", "{{ $node.Code.json.sum + $node['Seed'].json.id }}"},
          {"type", "number"}}}}});
  for (auto [s, t] : {std::pair{"Start", "Seed"}, {"Seed", "Code"}, {"Code", "Use"}})
    wf.edges.push_back({.source = s, .source_port = "main", .target = t, .target_port = 0});

  WorkerPool pool{2};
  Executor ex{pool, builtin_registry()};
  ExecutionRequest req;
  req.start = "Start";
  req.info.mode = "test";
  const auto res = ex.run(wf, req);
  INFO(res.error);
  REQUIRE(res.status == "SUCCESS");
  CHECK(res.nodes.at("Use").outputs.at("main").at(0).json.at("v") == 126);
}

TEST_CASE("phase 2 gate: out of memory is rejected and recovers", "[quickjs][gate][gate-phase2]") {
  CHECK(std::holds_alternative<js::JsOutOfMemory>(js::eval("new Array(1e9).fill(1)").error()));
  const auto err = code_error("const a = []; for (;;) a.push({}); return a;");
  INFO(err);
  CHECK(err.find("out of memory") != std::string::npos);
  CHECK(resolve("{{ [1, 2].length }}") == 2);
}

TEST_CASE("phase 2 gate: infinite loop is terminated at 5 s", "[quickjs][gate][gate-phase2]") {
  const auto t0 = std::chrono::steady_clock::now();
  const auto err = code_error("while (true) {}");  // code node default timeoutMs
  const auto took = std::chrono::steady_clock::now() - t0;
  CHECK(err.find("timed out after 5000 ms") != std::string::npos);
  CHECK(took >= 5000ms);
  CHECK(took < 5500ms);  // ponytail: slack for ASan/TSan builds
}

TEST_CASE("phase 2 gate: sandbox has no host globals", "[quickjs][gate][gate-phase2]") {
  for (const char* name : {"require", "process", "std", "os", "fetch", "setTimeout", "setInterval",
                           "XMLHttpRequest", "WebAssembly", "Worker", "import"}) {
    INFO(name);
    CHECK(resolve(std::string{"{{ typeof globalThis['"} + name + "'] }}") == "undefined");
  }
  CHECK(code_error("return [{json: {x: require('fs')}}]").find("ReferenceError") !=
        std::string::npos);
}

TEST_CASE("phase 2 gate: concurrent evaluation on every worker", "[quickjs][gate][gate-phase2]") {
  const std::size_t threads = std::max(2u, std::thread::hardware_concurrency());
  const std::size_t tasks = threads * 4;
  WorkerPool pool{threads};
  std::latch done{static_cast<std::ptrdiff_t>(tasks)};
  std::atomic<int> bad{0};
  for (std::size_t t = 0; t < tasks; ++t)
    pool.post([&, t] {
      for (int i = 0; i < 25; ++i) {
        const json item = {{"t", t}, {"i", i}};
        if (resolve("{{ $json.t * 100 + $json.i }}", item) != json(t * 100 + std::size_t(i))) ++bad;
      }
      // one task per round also hits the limits, so runtimes are recreated under load
      js::Limits limits;
      limits.timeout = 50ms;
      if (t % threads == 0 &&
          !std::holds_alternative<js::JsTimeout>(js::eval("for (;;) {}", {}, limits).error()))
        ++bad;
      done.count_down();
    });
  done.wait();
  CHECK(bad == 0);
}
