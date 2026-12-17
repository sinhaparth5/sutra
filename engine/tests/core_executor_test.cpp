#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "core/executor.hpp"
#include "core/queue.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using namespace sutra;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
using Fn = std::function<NodeResult(NodeContext&, std::stop_token)>;

struct FnRunner : NodeRunner {
  Fn f;
  explicit FnRunner(Fn f) : f(std::move(f)) {}
  NodeResult run(NodeContext& ctx, std::stop_token stop) override { return f(ctx, stop); }
};

// Builtin node types with fake runners.
NodeRegistry fakes(const std::map<std::string, Fn>& impls) {
  NodeRegistry r;
  for (const auto& [type, f] : impls) {
    NodeSpec s = *builtin_registry().find(type);
    s.make = [f] { return std::make_unique<FnRunner>(f); };
    r.add(std::move(s));
  }
  return r;
}

// nodes: {id, type}; edges: {source, port, target, targetPort}. Node names equal ids.
Workflow graph(const std::vector<std::pair<std::string, std::string>>& nodes,
               const std::vector<std::tuple<std::string, std::string, std::string, int>>& edges) {
  Workflow wf;
  for (const auto& [id, type] : nodes) {
    Node n;
    n.id = n.name = id;
    n.type = type;
    wf.nodes.push_back(std::move(n));
  }
  for (const auto& [s, port, t, tp] : edges)
    wf.edges.push_back({.source = s, .source_port = port, .target = t, .target_port = tp});
  return wf;
}

ExecutionRequest from(std::string start, std::string mode = "test") {
  ExecutionRequest r;
  r.start = std::move(start);
  r.info.mode = std::move(mode);
  return r;
}

NodeResult one_item(NodeContext&, std::stop_token) { return Outputs{{"main", {Item{}}}}; }

NodeResult pass(NodeContext& ctx, std::stop_token) {
  Items all;
  for (const auto& in : ctx.inputs) all.insert(all.end(), in.begin(), in.end());
  return Outputs{{"main", std::move(all)}};
}

NodeResult slow_pass(NodeContext& ctx, std::stop_token stop) {
  std::this_thread::sleep_for(50ms);
  return pass(ctx, stop);
}

NodeResult until_stopped(NodeContext&, std::stop_token stop) {
  while (!stop.stop_requested()) std::this_thread::sleep_for(1ms);
  return std::unexpected(NodeError{"stopped", true});
}

NodeResult all_true(NodeContext& ctx, std::stop_token) {
  return Outputs{{"true", ctx.inputs[0]}, {"false", {}}};
}

// If -> true: X, false: Y -> Merge; Y -> Z.
Workflow if_merge() {
  return graph({{"T", "manualTrigger"},
                {"If", "if"},
                {"X", "setFields"},
                {"Y", "setFields"},
                {"Z", "setFields"},
                {"M", "merge"}},
               {{"T", "main", "If", 0},
                {"If", "true", "X", 0},
                {"If", "false", "Y", 0},
                {"X", "main", "M", 0},
                {"Y", "main", "M", 1},
                {"Y", "main", "Z", 0}});
}

struct TempDir {
  fs::path path =
      fs::temp_directory_path() / ("sutra-exec-" + std::to_string(std::random_device{}()));
  ~TempDir() { fs::remove_all(path); }
};
}  // namespace

TEST_CASE("diamond runs its branches concurrently") {
  WorkerPool pool{4};
  const auto reg = fakes({{"manualTrigger", one_item}, {"setFields", slow_pass}, {"merge", pass}});
  Executor ex{pool, reg};
  const auto wf = graph(
      {{"A", "manualTrigger"}, {"B", "setFields"}, {"C", "setFields"}, {"D", "merge"}},
      {{"A", "main", "B", 0}, {"A", "main", "C", 0}, {"B", "main", "D", 0}, {"C", "main", "D", 1}});
  const auto r = ex.run(wf, from("A"));
  REQUIRE(r.status == "SUCCESS");
  const auto &b = r.nodes.at("B"), &c = r.nodes.at("C"), &d = r.nodes.at("D");
  CHECK(b.started < c.finished);
  CHECK(c.started < b.finished);
  CHECK(d.started >= std::max(b.finished, c.finished));
  CHECK(d.outputs.at("main").size() == 2);
}

TEST_CASE("real Merge: all inputs skipped -> Merge skipped; one live input -> append") {
  WorkerPool pool{2};
  Executor ex{pool, builtin_registry()};
  // T -> If -> true: M[0], M[1]; If -> false: M2[0].
  auto wf = graph({{"T", "manualTrigger"}, {"If", "if"}, {"M", "merge"}, {"M2", "merge"}},
                  {{"T", "main", "If", 0},
                   {"If", "true", "M", 0},
                   {"If", "true", "M", 1},
                   {"If", "false", "M2", 0}});
  wf.nodes[1].parameters = {
      {"conditions",
       {{{"left", 1}, {"operator", "eq"}, {"right", 2}, {"type", "number"}}}}};  // always false
  const auto r = ex.run(wf, from("T"));
  REQUIRE(r.status == "SUCCESS");
  CHECK(r.nodes.at("M").status == "SKIPPED");
  CHECK(r.nodes.at("M2").status == "SUCCESS");
  CHECK(r.nodes.at("M2").outputs.at("main").size() == 1);
}

TEST_CASE("an If sending everything to true skips the false branch; Merge still runs") {
  WorkerPool pool{2};
  const auto reg =
      fakes({{"manualTrigger", one_item}, {"if", all_true}, {"setFields", pass}, {"merge", pass}});
  Executor ex{pool, reg};
  const auto r = ex.run(if_merge(), from("T"));
  REQUIRE(r.status == "SUCCESS");
  CHECK(r.nodes.at("X").status == "SUCCESS");
  CHECK(r.nodes.at("Y").status == "SKIPPED");
  CHECK(r.nodes.at("Z").status == "SKIPPED");  // skip propagates
  CHECK(r.nodes.at("M").status == "SUCCESS");
  CHECK(r.nodes.at("M").outputs.at("main").size() == 1);
}

TEST_CASE("cancel stops every in-flight node within 100 ms") {
  WorkerPool pool{4};
  const auto reg = fakes({{"manualTrigger", one_item}, {"setFields", until_stopped}});
  Executor ex{pool, reg};
  const auto wf = graph(
      {{"A", "manualTrigger"},
       {"B", "setFields"},
       {"C", "setFields"},
       {"D", "setFields"},
       {"E", "setFields"}},
      {{"A", "main", "B", 0}, {"A", "main", "C", 0}, {"A", "main", "D", 0}, {"B", "main", "E", 0}});
  std::stop_source cancel;
  std::chrono::steady_clock::time_point asked;
  std::jthread canceller{[&] {
    std::this_thread::sleep_for(50ms);
    asked = std::chrono::steady_clock::now();
    cancel.request_stop();
  }};
  const auto r = ex.run(wf, from("A"), cancel.get_token());
  const auto took = std::chrono::steady_clock::now() - asked;
  canceller.join();
  CHECK(took < 100ms);
  CHECK(r.status == "CANCELED");
  for (const auto* id : {"B", "C", "D", "E"}) CHECK(r.nodes.at(id).status == "CANCELED");
}

TEST_CASE("a failing node fails the execution and cancels the rest") {
  WorkerPool pool{4};
  const auto reg = fakes({{"manualTrigger", one_item},
                          {"setFields", until_stopped},
                          {"httpRequest", [](NodeContext&, std::stop_token) -> NodeResult {
                             std::this_thread::sleep_for(20ms);
                             return std::unexpected(NodeError{"boom"});
                           }}});
  Executor ex{pool, reg};
  const auto wf = graph(
      {{"A", "manualTrigger"}, {"H", "httpRequest"}, {"S", "setFields"}, {"After", "setFields"}},
      {{"A", "main", "H", 0}, {"A", "main", "S", 0}, {"H", "main", "After", 0}});
  const auto r = ex.run(wf, from("A"));
  CHECK(r.status == "FAILED");
  CHECK(r.error == "H: boom");
  CHECK(r.nodes.at("H").status == "FAILED");
  CHECK(r.nodes.at("S").status == "CANCELED");
  CHECK(r.nodes.at("After").status == "CANCELED");
}

TEST_CASE("pinned data replaces the node in test mode only") {
  WorkerPool pool{2};
  std::atomic<int> calls = 0;
  const auto reg =
      fakes({{"manualTrigger", one_item}, {"setFields", [&](NodeContext& c, std::stop_token s) {
                                             ++calls;
                                             return pass(c, s);
                                           }}});
  Executor ex{pool, reg};
  const auto wf = graph({{"A", "manualTrigger"}, {"B", "setFields"}}, {{"A", "main", "B", 0}});
  auto req = from("A");
  req.pinned["B"] = Items(3);
  CHECK(ex.run(wf, req).nodes.at("B").outputs.at("main").size() == 3);
  CHECK(calls == 0);
  req.info.mode = "webhook";
  CHECK(ex.run(wf, req).nodes.at("B").outputs.at("main").size() == 1);
  CHECK(calls == 1);
}

TEST_CASE("every reachable node gets exactly one node_runs row; events bracket the run") {
  TempDir dir;
  storage::Database db{dir.path, 2};
  WorkerPool pool{2};
  const auto reg =
      fakes({{"manualTrigger", one_item}, {"if", all_true}, {"setFields", pass}, {"merge", pass}});
  std::vector<std::string> events;
  std::string id;
  {
    storage::Writer w{db.writer()};
    Executor ex{pool, reg, &w, [&](const Event& e) { events.push_back(e.type); }};
    auto wf = if_merge();
    wf.nodes.push_back(wf.nodes[0]);  // a second trigger: unreachable, so no row
    wf.nodes.back().id = wf.nodes.back().name = "Other";
    id = ex.run(wf, from("T")).id;
  }  // the writer drains on destruction

  auto r = db.read();
  auto s = r->query(
      "SELECT node_id, count(*) FROM node_runs WHERE execution_id = ? GROUP BY node_id "
      "ORDER BY node_id");
  s.bind(id);
  std::map<std::string, std::int64_t> rows;
  while (s.step()) rows.emplace(s.text(0), s.int64(1));
  CHECK(rows == std::map<std::string, std::int64_t>{
                    {"If", 1}, {"M", 1}, {"T", 1}, {"X", 1}, {"Y", 1}, {"Z", 1}});
  auto e = r->query("SELECT status, finished_at IS NOT NULL FROM executions WHERE id = ?");
  e.bind(id);
  REQUIRE(e.step());
  CHECK(e.text(0) == "SUCCESS");
  CHECK(e.int64(1) == 1);

  REQUIRE(events.size() > 2);
  CHECK(events.front() == "EXECUTION_STARTED");
  CHECK(events.back() == "EXECUTION_FINISHED");
}

// --- #72: sub-workflows, wait, error workflows (real nodes) -------------------------------------

namespace {
Node real(std::string id, std::string type, nlohmann::json params = nlohmann::json::object()) {
  Node n;
  n.id = n.name = std::move(id);
  n.type = std::move(type);
  n.parameters = std::move(params);
  return n;
}

Workflow chain(std::string name, std::vector<Node> nodes) {
  Workflow wf;
  wf.name = std::move(name);
  for (std::size_t i = 1; i < nodes.size(); ++i)
    wf.edges.push_back({.source = nodes[i - 1].id,
                        .source_port = "main",
                        .target = nodes[i].id,
                        .target_port = 0});
  wf.nodes = std::move(nodes);
  return wf;
}

Items numbered(int n) {
  Items out;
  for (int i = 0; i < n; ++i) out.push_back({.json = {{"n", i}}, .binary = {}, .paired = {}});
  return out;
}
}  // namespace

TEST_CASE("executeWorkflow runs the sub-workflow once per batch and returns its last output") {
  WorkerPool pool{2};
  Executor ex{pool, builtin_registry()};
  std::atomic<int> loads = 0;
  ex.load_workflow = [&](const std::string& id) {
    REQUIRE(id == "child");
    ++loads;
    return chain("child",
                 {real("In", "executeWorkflowTrigger"),
                  real("Mark", "setFields", {{"fields", {{{"name", "seen"}, {"value", "yes"}}}}})});
  };
  const auto wf =
      chain("parent", {real("T", "manualTrigger"),
                       real("E", "executeWorkflow", {{"workflowId", "child"}, {"batchSize", 2}})});
  auto req = from("T");
  req.trigger_items = numbered(5);
  const auto r = ex.run(wf, std::move(req));
  REQUIRE(r.status == "SUCCESS");
  CHECK(loads == 3);
  const auto& out = r.nodes.at("E").outputs.at("main");
  REQUIRE(out.size() == 5);
  for (int i = 0; i < 5; ++i) {
    CHECK(out[static_cast<std::size_t>(i)].json["n"] == i);
    CHECK(out[static_cast<std::size_t>(i)].json["seen"] == "yes");
  }
}

TEST_CASE("executeWorkflow: a failing child fails the node; self-recursion stops at depth 10") {
  WorkerPool pool{2};
  Executor ex{pool, builtin_registry()};
  ex.load_workflow = [](const std::string& id) {
    if (id == "boom")
      return chain("boom", {real("In", "manualTrigger"),
                            real("Stop", "stopAndError", {{"message", "bad {{ $json.n }}"}})});
    return chain("loop", {real("In", "executeWorkflowTrigger"),
                          real("Again", "executeWorkflow", {{"workflowId", "loop"}})});
  };
  auto boom = chain(
      "p", {real("T", "manualTrigger"), real("E", "executeWorkflow", {{"workflowId", "boom"}})});
  auto req = from("T");
  req.trigger_items = numbered(1);
  auto r = ex.run(boom, std::move(req));
  CHECK(r.status == "FAILED");
  CHECK(r.error.contains("sub-workflow \"boom\" failed: Stop: bad 0"));

  r = ex.run(chain("p", {real("T", "manualTrigger"),
                         real("E", "executeWorkflow", {{"workflowId", "loop"}})}),
             from("T"));
  CHECK(r.status == "FAILED");
  CHECK(r.error.contains("nest more than 10 deep"));
}

TEST_CASE("executeWorkflow without waiting queues one run per batch and passes its input on") {
  WorkerPool pool{2};
  Executor ex{pool, builtin_registry()};
  ex.load_workflow = [](const std::string&) {
    return chain("child", {real("In", "executeWorkflowTrigger")});
  };
  const auto wf = chain(
      "parent", {real("T", "manualTrigger"),
                 real("E", "executeWorkflow",
                      {{"workflowId", "child"}, {"batchSize", 2}, {"waitForCompletion", false}})});
  const auto start = [&] {
    auto req = from("T");
    req.trigger_items = numbered(3);
    return ex.run(wf, std::move(req));
  };

  auto r = start();  // no queue: sutra run
  CHECK(r.status == "FAILED");
  CHECK(r.error.contains("waitForCompletion false needs sutra serve"));

  std::vector<ExecutionRequest> queued;
  ex.submit = [&](Workflow, ExecutionRequest& req) {
    queued.push_back(std::move(req));
    return true;
  };
  r = start();
  REQUIRE(r.status == "SUCCESS");
  REQUIRE(queued.size() == 2);
  CHECK(queued[0].info.mode == "subworkflow");
  CHECK(queued[0].start == "In");
  CHECK(queued[0].trigger_items->size() == 2);
  CHECK(queued[1].trigger_items->size() == 1);
  const auto& out = r.nodes.at("E").outputs.at("main");
  REQUIRE(out.size() == 3);
  CHECK(out[2].json["n"] == 2);

  ex.submit = [](Workflow, ExecutionRequest&) { return false; };
  r = start();
  CHECK(r.status == "FAILED");
  CHECK(r.error.contains("execution queue is full"));
}

TEST_CASE("wait nodes sleep off the pool, so parallel waits overlap on a 1-thread pool") {
  WorkerPool pool{1};
  Executor ex{pool, builtin_registry()};
  const nlohmann::json w = {{"amount", 0.2}, {"unit", "seconds"}};
  const auto wf = graph(
      {{"T", "manualTrigger"}, {"A", "wait"}, {"B", "wait"}, {"M", "merge"}},
      {{"T", "main", "A", 0}, {"T", "main", "B", 0}, {"A", "main", "M", 0}, {"B", "main", "M", 1}});
  auto wf2 = wf;
  for (auto& n : wf2.nodes)
    if (n.type == "wait") n.parameters = w;
  const auto t0 = std::chrono::steady_clock::now();
  const auto r = ex.run(wf2, from("T"));
  REQUIRE(r.status == "SUCCESS");
  CHECK(std::chrono::steady_clock::now() - t0 < 350ms);
  CHECK(r.nodes.at("M").outputs.at("main").size() == 2);
}

TEST_CASE("a failed cron run starts its errorWorkflow at the errorTrigger") {
  WorkerPool pool{2};
  std::mutex mu;
  std::vector<nlohmann::json> caught;  // what the error workflow's noOp received
  const auto reg = fakes({{"manualTrigger", one_item},
                          {"errorTrigger", one_item},
                          {"stopAndError",
                           [](NodeContext&, std::stop_token) -> NodeResult {
                             return std::unexpected(NodeError{"boom"});
                           }},
                          {"noOp", [&](NodeContext& ctx, std::stop_token s) {
                             std::lock_guard lock{mu};
                             for (const auto& it : ctx.inputs[0]) caught.push_back(it.json);
                             return pass(ctx, s);
                           }}});
  Executor ex{pool, reg};
  ex.load_workflow = [](const std::string& id) {
    REQUIRE(id == "alerts-id");
    return chain("alerts", {real("E", "errorTrigger"), real("N", "noOp")});
  };
  auto wf = chain("job", {real("T", "manualTrigger"), real("Fail", "stopAndError")});
  wf.error_workflow = "alerts-id";
  {
    ExecutionQueue q{ex, nullptr, {}};
    for (const auto* mode : {"manual", "cron"}) {  // manual runs never start it
      ExecutionRequest req = from("T", mode);
      req.info.workflow_id = "job-id";
      REQUIRE(q.submit(wf, req));
    }
    for (int i = 0; i < 200; ++i) {
      {
        std::lock_guard lock{mu};
        if (!caught.empty()) break;
      }
      std::this_thread::sleep_for(10ms);
    }
    std::this_thread::sleep_for(50ms);
  }
  std::lock_guard lock{mu};
  REQUIRE(caught.size() == 1);
  CHECK(caught[0]["execution"]["mode"] == "cron");
  CHECK(caught[0]["execution"]["error"] == "Fail: boom");
  CHECK(caught[0]["execution"]["lastNodeExecuted"] == "Fail");
  CHECK(caught[0]["workflow"] == nlohmann::json{{"id", "job-id"}, {"name", "job"}});
}
