#include "core/executor.hpp"
#include "core/metrics.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <format>
#include <stdexcept>
#include <unordered_map>

#include "core/log.hpp"
#include "core/queue.hpp"
#include "core/uuid.hpp"
#include "storage/codec.hpp"
#include "storage/writer.hpp"

namespace sutra {

// --- WorkerPool ---------------------------------------------------------------------------------

WorkerPool::WorkerPool(std::size_t threads) {
  if (threads == 0) threads = std::max(2u, std::thread::hardware_concurrency());
  for (std::size_t i = 0; i < threads; ++i)
    threads_.emplace_back([this](std::stop_token stop) { loop(stop); });
}

void WorkerPool::post(std::move_only_function<void()> task) {
  {
    std::lock_guard lock{mu_};
    q_.push_back(std::move(task));
  }
  cv_.notify_one();
}

void WorkerPool::loop(std::stop_token stop) {
  for (;;) {
    std::move_only_function<void()> task;
    {
      std::unique_lock lock{mu_};
      cv_.wait(lock, stop, [&] { return !q_.empty(); });
      if (q_.empty()) return;  // stopping and drained
      task = std::move(q_.front());
      q_.pop_front();
    }
    task();
  }
}

// --- Execution ----------------------------------------------------------------------------------

namespace {

using Clock = std::chrono::steady_clock;

std::string now_iso() {
  return std::format(
      "{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
}

// Stored copies only (the run still sees them): secret-bearing headers of an item's top-level
// `headers` object, as webhook triggers and fullResponse emit them.
nlohmann::json redacted(const Item& it) {
  auto j = item_json(it);
  const auto h = j["json"].find("headers");
  if (h == j["json"].end() || !h->is_object()) return j;
  for (auto& [k, v] : h->items()) {
    std::string name = k;
    std::ranges::transform(name, name.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name == "authorization" || name == "proxy-authorization" || name == "cookie" ||
        name == "set-cookie" || name == "x-api-key")
      v = "\u2022\u2022\u2022\u2022";
  }
  return j;
}

// node_runs blobs: flat item arrays, each item tagged with its input index / output port.
std::vector<unsigned char> inputs_blob(const std::vector<Items>& inputs) {
  auto all = nlohmann::json::array();
  for (std::size_t i = 0; i < inputs.size(); ++i)
    for (const auto& it : inputs[i]) {
      auto j = redacted(it);
      j["input"] = i;
      all.push_back(std::move(j));
    }
  return storage::compress(storage::encode_items(all));
}

std::vector<unsigned char> outputs_blob(const Outputs& outputs) {
  auto all = nlohmann::json::array();
  for (const auto& [port, items] : outputs)
    for (const auto& it : items) {
      auto j = redacted(it);
      j["port"] = port;
      all.push_back(std::move(j));
    }
  return storage::compress(storage::encode_items(all));
}

std::int64_t item_count(const Outputs& o) {
  std::size_t n = 0;
  for (const auto& [_, items] : o) n += items.size();
  return static_cast<std::int64_t>(n);
}

Port first_port(const NodeSpec* spec) {
  return Port{spec && !spec->type.outputs.empty() ? spec->type.outputs.front() : "main"};
}

// One execution's state. Every field below `mu` is guarded by it.
struct Run {
  struct N {
    const Node* node;
    const NodeSpec* spec = nullptr;
    bool reachable = false;
    int pending = 0;              // unresolved incoming edges
    bool delivered = false;       // some incoming edge brought items
    std::vector<Items> inputs{};  // by input index
    std::vector<const Edge*> out{};
    bool done = false;
    NodeRun run{};
  };

  const Workflow& wf;
  ExecutionRequest req;
  WorkerPool& pool;
  const NodeRegistry& registry;
  storage::Writer* writer;
  const EventSink& events;
  Backoff backoff;
  const CredentialFn& credentials;
  Executor& exec;
  std::stop_source stop{};  // fired on failure or cancel; every node attempt watches it

  std::mutex mu{};
  std::condition_variable idle{};
  std::vector<N> nodes{};
  std::unordered_map<std::string_view, std::size_t> by_id{}, by_name{};
  int in_flight = 0;
  bool finished = false;
  std::string status = "SUCCESS", error{};
  // ponytail: one thread per running wait node so long waits hold no pool worker; a timer queue
  // that re-posts the node if thousands of waits run at once.
  std::vector<std::jthread> sleepers{};  // last: joined before anything else is destroyed

  void emit(std::string type, std::string node_id, nlohmann::json data = nlohmann::json::object()) {
    if (events)
      events({std::move(type), req.info.id, req.info.workflow_id, std::move(node_id),
              std::move(data)});
  }

  // Fails the execution (first failure wins) and stops whatever is in flight.
  void fail(std::string st, std::string err) {
    if (status == "SUCCESS") {
      status = std::move(st);
      error = std::move(err);
    }
    stop.request_stop();
  }

  void persist(std::move_only_function<void(storage::Connection&)> op) {
    if (!writer) return;
    try {
      writer->post(std::move(op));
    } catch (const storage::Backpressure&) {
      fail("FAILED", "STORAGE_BACKPRESSURE");
    }
  }

  void persist_node(std::size_t i, std::string started_at, std::int64_t duration_ms,
                    std::vector<unsigned char> in, std::vector<unsigned char> out) {
    const auto& r = nodes[i].run;
    persist([exec = req.info.id, node = nodes[i].node->id, st = r.status, started_at, duration_ms,
             count = item_count(r.outputs), in = std::move(in), out = std::move(out), err = r.error,
             logs = r.logs](storage::Connection& c) {
      c.query(
           "INSERT INTO node_runs(execution_id, node_id, status, started_at, duration_ms, "
           "item_count, input_zst, output_zst, error, logs) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)")
          .bind(exec, node, st, started_at, duration_ms, count, std::span{in}, std::span{out}, err,
                logs)
          .run();
    });
  }

  // Records a node that never ran (SKIPPED or CANCELED). Caller holds mu.
  void close(std::size_t i, std::string st) {
    auto& n = nodes[i];
    n.done = true;
    n.run.status = std::move(st);
    n.run.started = n.run.finished = Clock::now();
    persist_node(i, now_iso(), 0, inputs_blob({}), outputs_blob({}));
    emit("NODE_COMPLETED", n.node->id,
         {{"status", n.run.status},
          {"items", 0},
          {"itemCount", nlohmann::json::object()},
          {"durationMs", 0},
          {"error", ""}});
  }

  // Caller holds mu.
  void schedule(std::size_t i) {
    ++in_flight;
    if (nodes[i].node->type == "wait")
      sleepers.emplace_back([this, i] { execute(i); });
    else
      pool.post([this, i] { execute(i); });
  }

  // Resolves i's outgoing edges with `outputs`. Caller holds mu.
  void propagate(std::size_t i, const Outputs& outputs) {
    for (const Edge* e : nodes[i].out) {
      const std::size_t t = by_id.at(e->target);
      auto& target = nodes[t];
      const auto it = outputs.find(e->source_port);
      if (it != outputs.end() && !it->second.empty()) {
        auto& in = target.inputs[static_cast<std::size_t>(e->target_port)];
        in.insert(in.end(), it->second.begin(), it->second.end());
        target.delivered = true;
      }
      if (--target.pending > 0) continue;
      if (target.delivered) {
        schedule(t);
      } else {
        close(t, "SKIPPED");
        propagate(t, {});
      }
    }
  }

  const Outputs* upstream(std::string_view name) {
    std::lock_guard lock{mu};
    const auto it = by_name.find(name);
    if (it == by_name.end()) return nullptr;
    const auto& n = nodes[it->second];
    return n.done && n.run.status == "SUCCESS" ? &n.run.outputs : nullptr;
  }

  void execute(std::size_t i) {
    auto& n = nodes[i];
    const Node& node = *n.node;
    const auto started_at = now_iso();
    const auto t0 = Clock::now();
    bool stopped;
    {
      std::lock_guard lock{mu};
      stopped = status != "SUCCESS";  // queued before the execution failed or was canceled
      if (!stopped) emit("NODE_RUNNING", node.id);
    }

    std::string logs;
    // Parameters go in raw: nodes resolve {{ }} per item (expr::Resolver).
    NodeContext ctx{node,
                    std::move(n.inputs),
                    node.parameters,
                    req.info,
                    [this](std::string_view name) { return upstream(name); },
                    [&logs](std::string_view line) { (logs += line) += '\n'; },
                    {},
                    req.respond,
                    credentials,
                    [this](const std::string& id, Items items, std::stop_token st, bool wait) {
                      return exec.run_workflow(id, std::move(items), st, wait, req.info);
                    },
                    exec.load_workflow,
                    exec.tables};
    const bool test_mode = req.info.mode == "manual" || req.info.mode == "test";
    const auto pinned = test_mode ? req.pinned.find(node.id) : req.pinned.end();

    NodeResult res;
    if (stopped) {
      res = std::unexpected(NodeError{"canceled", true});
    } else if (pinned != req.pinned.end()) {
      res = Outputs{{first_port(n.spec), pinned->second}};
    } else if (node.id == req.start && req.trigger_items) {
      res = Outputs{{first_port(n.spec), *req.trigger_items}};
    } else if (node.disabled) {
      Items all;
      for (const auto& in : ctx.inputs) all.insert(all.end(), in.begin(), in.end());
      res = Outputs{{first_port(n.spec), std::move(all)}};
    } else if (!n.spec || !n.spec->make) {
      res = std::unexpected(NodeError{"node type \"" + node.type + "\" is not implemented"});
    } else {
      try {
        const auto runner = n.spec->make();
        res = run_node(*runner, ctx, n.spec->type, stop.get_token(), backoff);
      } catch (const std::exception& e) {  // factory threw
        res = std::unexpected(NodeError{e.what()});
      }
    }
    const auto t1 = Clock::now();
    // Compress off the lock.
    auto in = inputs_blob(ctx.inputs);
    auto out = res ? outputs_blob(*res) : outputs_blob({});

    std::lock_guard lock{mu};
    --in_flight;
    n.done = true;
    n.run.logs = std::move(logs);
    n.run.started = t0;
    n.run.finished = t1;
    if (res) {
      n.run.status = "SUCCESS";
      n.run.outputs = std::move(*res);
    } else {
      n.run.status = res.error().cancelled ? "CANCELED" : "FAILED";
      n.run.error = res.error().message;
      if (!res.error().cancelled) fail("FAILED", node.name + ": " + n.run.error);
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    metrics().node_seconds.observe(std::chrono::duration<double>(t1 - t0).count());
    persist_node(i, started_at, ms, std::move(in), std::move(out));
    auto per_port = nlohmann::json::object();
    for (const auto& [port, items] : n.run.outputs) per_port[port] = items.size();
    auto data = nlohmann::json{{"status", n.run.status},
                               {"items", item_count(n.run.outputs)},
                               {"itemCount", std::move(per_port)},
                               {"durationMs", ms},
                               {"error", n.run.error}};
    if (!n.run.logs.empty()) data["logs"] = n.run.logs;
    emit(res ? "NODE_COMPLETED" : "NODE_FAILED", node.id, std::move(data));
    if (res && status == "SUCCESS") propagate(i, n.run.outputs);
    if (in_flight == 0) idle.notify_all();
  }
};

}  // namespace

ExecutionResult Executor::run(const Workflow& wf, ExecutionRequest req, std::stop_token cancel) {
  if (!wf.node(req.start))
    throw std::invalid_argument{"start node \"" + req.start + "\" is not in the workflow"};
  if (req.info.id.empty()) req.info.id = uuid_v7();
  if (req.info.workflow_name.empty()) req.info.workflow_name = wf.name;

  Run r{.wf = wf,
        .req = std::move(req),
        .pool = pool_,
        .registry = registry_,
        .writer = writer_,
        .events = events_,
        .backoff = backoff,
        .credentials = credentials,
        .exec = *this};

  // Graph: nodes reachable from start; only edges between reachable nodes count.
  r.nodes.reserve(wf.nodes.size());
  for (std::size_t i = 0; i < wf.nodes.size(); ++i) {
    const auto& node = wf.nodes[i];
    r.nodes.push_back({.node = &node, .spec = registry_.find(node.type)});
    r.by_id.emplace(node.id, i);
    r.by_name.emplace(node.name, i);
  }
  for (const auto& e : wf.edges) r.nodes[r.by_id.at(e.source)].out.push_back(&e);
  std::vector<std::size_t> stack{r.by_id.at(r.req.start)};
  r.nodes[stack.back()].reachable = true;
  while (!stack.empty()) {
    const auto i = stack.back();
    stack.pop_back();
    for (const Edge* e : r.nodes[i].out) {
      auto& t = r.nodes[r.by_id.at(e->target)];
      if (!t.reachable) {
        t.reachable = true;
        stack.push_back(r.by_id.at(e->target));
      }
    }
  }
  for (auto& n : r.nodes) {
    if (!n.reachable) n.out.clear();
    for (const Edge* e : n.out) {
      auto& t = r.nodes[r.by_id.at(e->target)];
      ++t.pending;
      t.inputs.resize(std::max(t.inputs.size(), static_cast<std::size_t>(e->target_port) + 1));
    }
  }

  const auto& info = r.req.info;
  r.persist([id = info.id, wid = info.workflow_id, mode = info.mode,
             at = now_iso()](storage::Connection& c) {
    auto q = c.query(
        "INSERT INTO executions(id, workflow_id, workflow_version, mode, status, started_at) "
        "VALUES (?1, ?2, (SELECT version FROM workflows WHERE id = ?2), ?3, 'RUNNING', ?4) "
        "ON CONFLICT(id) DO UPDATE SET status = 'RUNNING', "
        "started_at = excluded.started_at");  // the queue inserted it as QUEUED
    if (wid.empty())
      q.bind(id, nullptr, mode, at).run();
    else
      q.bind(id, wid, mode, at).run();
  });
  {
    std::lock_guard lock{r.mu};
    r.emit("EXECUTION_STARTED", "", {{"workflowId", info.workflow_id}, {"mode", info.mode}});
  }

  {
    // Declared before taking the lock: it runs inline if `cancel` already fired.
    std::stop_callback on_cancel{cancel, [&r] {
                                   std::lock_guard lock{r.mu};
                                   if (!r.finished) r.fail("CANCELED", "canceled");
                                 }};
    std::unique_lock lock{r.mu};
    if (r.status == "SUCCESS") r.schedule(r.by_id.at(r.req.start));
    r.idle.wait(lock, [&] { return r.in_flight == 0; });
    r.finished = true;
  }

  ExecutionResult result{.id = info.id, .status = r.status, .error = r.error, .nodes = {}};
  for (std::size_t i = 0; i < r.nodes.size(); ++i) {
    if (!r.nodes[i].reachable) continue;
    if (!r.nodes[i].done) r.close(i, "CANCELED");
    result.nodes.emplace(r.nodes[i].node->id, std::move(r.nodes[i].run));
  }
  // saveSuccessfulExecutions drops unattended runs; manual and test runs are always kept.
  const bool drop = (info.mode == "cron" || info.mode == "webhook") &&
                    (wf.save_executions == "none" ||
                     (wf.save_executions == "errorsOnly" && r.status == "SUCCESS"));
  r.persist(
      [id = info.id, st = r.status, err = r.error, at = now_iso(), drop](storage::Connection& c) {
        if (drop)
          c.query("DELETE FROM executions WHERE id = ?").bind(id).run();  // node_runs cascade
        else
          c.query("UPDATE executions SET status = ?, finished_at = ?, error = ? WHERE id = ?")
              .bind(st, at, err, id)
              .run();
      });
  // Persisting may have failed the execution just now.
  result.status = r.status;
  result.error = r.error;
  r.emit("EXECUTION_FINISHED", "", {{"status", result.status}, {"error", result.error}});
  return result;
}

Items Executor::run_workflow(const std::string& id, Items items, std::stop_token stop, bool wait,
                             const ExecutionInfo& parent) {
  if (!load_workflow)
    throw std::runtime_error("executeWorkflow needs sutra serve (no stored workflows here)");
  if (depth >= 10) throw std::runtime_error("sub-workflows nest more than 10 deep");
  const Workflow wf = load_workflow(id);
  const auto of_type = [&](std::string_view t) {
    return std::ranges::find(wf.nodes, t, &Node::type);
  };
  auto start = of_type("executeWorkflowTrigger");
  if (start == wf.nodes.end()) start = of_type("manualTrigger");
  if (start == wf.nodes.end())
    throw std::runtime_error("workflow \"" + wf.name +
                             "\" has no executeWorkflowTrigger or manualTrigger node");
  ExecutionRequest req{.info = {.id = "",
                                .workflow_id = parent.workflow_id.empty() ? "" : id,
                                .mode = "subworkflow",
                                .workflow_name = ""},
                       .start = start->id,
                       .trigger_items = std::move(items),
                       .pinned = {},
                       .respond = {}};
  if (!wait) {
    // ponytail: a queued run starts at depth 0, so a workflow that starts itself without waiting
    // runs until it is deactivated; carry depth in ExecutionRequest if that bites.
    if (!submit) throw std::runtime_error("waitForCompletion false needs sutra serve");
    if (!submit(wf, req)) throw std::runtime_error("execution queue is full");
    return {};
  }
  // ponytail: 2 fresh threads per sub-run; a shared pool that grows while workers block if
  // sub-workflows get hot.
  WorkerPool pool{2};
  Executor child{pool, registry_, writer_, events_};
  child.backoff = backoff;
  child.credentials = credentials;
  child.load_workflow = load_workflow;
  child.submit = submit;
  child.tables = tables;
  child.depth = depth + 1;
  const auto res = child.run(wf, std::move(req), stop);
  if (res.status != "SUCCESS")
    throw std::runtime_error("sub-workflow \"" + wf.name + "\" " +
                             (res.status == "CANCELED" ? "was canceled" : "failed: " + res.error) +
                             " (execution " + res.id + ")");
  return final_items(res);
}

Items final_items(const ExecutionResult& res) {
  const NodeRun* last = nullptr;
  for (const auto& [_, n] : res.nodes)
    if (n.status == "SUCCESS" && item_count(n.outputs) > 0 &&
        (!last || n.finished > last->finished))
      last = &n;
  Items out;
  if (last)
    for (const auto& [_, port] : last->outputs) out.insert(out.end(), port.begin(), port.end());
  return out;
}

// --- ExecutionQueue -----------------------------------------------------------------------------

ExecutionQueue::ExecutionQueue(Executor& executor, storage::Writer* writer, Options opts)
    : executor_(executor), writer_(writer), capacity_(opts.capacity) {
  auto n = opts.runners;
  if (n == 0) n = std::max(4u, 2 * std::thread::hardware_concurrency());
  for (std::size_t i = 0; i < n; ++i)
    runners_.emplace_back([this](std::stop_token stop) { loop(stop); });
}

ExecutionQueue::~ExecutionQueue() {
  {
    std::lock_guard lock{mu_};
    for (auto& j : queued_) j.drop(*this, "INTERRUPTED", "shutdown");
    queued_.clear();
    for (auto& [_, r] : running_) r.stop.request_stop();
  }
  runners_.clear();  // request_stop + join; running executions end CANCELED
}

void ExecutionQueue::Job::drop(ExecutionQueue& q, const std::string& status,
                               const std::string& error) {
  q.finish_queued(req.info.id, status, error);
  if (done) done({.id = req.info.id, .status = status, .error = error, .nodes = {}});
}

void ExecutionQueue::finish_queued(std::string id, std::string status, std::string error) {
  if (!writer_) return;
  try {
    writer_->post([id = std::move(id), status = std::move(status), error = std::move(error),
                   at = now_iso()](storage::Connection& c) {
      c.query("UPDATE executions SET status = ?, finished_at = ?, error = ? WHERE id = ?")
          .bind(status, at, error, id)
          .run();
    });
  } catch (const storage::Backpressure&) {
    // ponytail: row stays QUEUED; boot recovery (#39) sweeps it.
  }
}

bool ExecutionQueue::submit(Workflow wf, ExecutionRequest& req, Done done) {
  if (req.info.id.empty()) req.info.id = uuid_v7();
  // For crash recovery (Api::recover). ponytail: item json only; binary refs are not kept.
  std::vector<unsigned char> trigger;
  if (writer_ && req.trigger_items) {
    auto all = nlohmann::json::array();
    for (const auto& it : *req.trigger_items) all.push_back(it.json);
    trigger = storage::compress(all.dump());
  }
  {
    std::lock_guard lock{mu_};
    if (draining_ || queued_.size() >= capacity_) return false;
    // Under the lock so the QUEUED insert is queued on the writer before any runner's RUNNING
    // upsert; it blocks at most the writer's enqueue timeout.
    // ponytail: workflow_version is the stored version when the row is written, so a save racing
    // a submit can label a run with the newer version; carry it in the request if that matters.
    if (writer_)
      writer_->post([id = req.info.id, wid = req.info.workflow_id, mode = req.info.mode,
                     start = req.start, trigger = std::move(trigger),
                     at = now_iso()](storage::Connection& c) {
        auto q = c.query(
            "INSERT INTO executions(id, workflow_id, workflow_version, mode, status, "
            "started_at, start_node, trigger_zst) VALUES (?1, ?2, (SELECT version FROM "
            "workflows WHERE id = ?2), ?3, 'QUEUED', ?4, ?5, ?6)");
        if (wid.empty())
          q.bind(id, nullptr, mode, at, start, trigger).run();
        else
          q.bind(id, wid, mode, at, start, trigger).run();
      });
    queued_.push_back({std::move(wf), req, std::move(done)});
  }
  cv_.notify_one();
  return true;
}

std::size_t ExecutionQueue::drain(std::chrono::milliseconds grace) {
  std::unique_lock lock{mu_};
  draining_ = true;
  for (auto& j : queued_) j.drop(*this, "INTERRUPTED", "shutdown");
  queued_.clear();
  cv_.wait_for(lock, grace, [&] { return running_.empty(); });  // runners notify as they finish
  return running_.size();
}

bool ExecutionQueue::cancel(std::string_view id) {
  std::lock_guard lock{mu_};
  if (const auto it = running_.find(id); it != running_.end()) {
    it->second.stop.request_stop();
    return true;
  }
  const auto it = std::ranges::find(queued_, id, [](const Job& j) { return j.req.info.id; });
  if (it == queued_.end()) return false;
  it->drop(*this, "CANCELED", "canceled");
  queued_.erase(it);
  return true;
}

bool ExecutionQueue::active(std::string_view id) const {
  std::lock_guard lock{mu_};
  return running_.contains(id) ||
         std::ranges::any_of(queued_, [&](const Job& j) { return j.req.info.id == id; });
}

bool ExecutionQueue::workflow_active(std::string_view workflow_id) const {
  std::lock_guard lock{mu_};
  return per_flow_.contains(workflow_id) || std::ranges::any_of(queued_, [&](const Job& j) {
           return j.req.info.workflow_id == workflow_id;
         });
}

ExecutionQueue::Stats ExecutionQueue::stats() const {
  std::lock_guard lock{mu_};
  return {queued_.size(), capacity_, running_.size()};
}

void ExecutionQueue::start_error_workflow(const Workflow& wf, const ExecutionInfo& info,
                                          const ExecutionResult& res) {
  try {
    if (!executor_.load_workflow) return;
    auto ewf = executor_.load_workflow(wf.error_workflow);
    const auto t = std::ranges::find(ewf.nodes, "errorTrigger", &Node::type);
    if (t == ewf.nodes.end())
      throw std::runtime_error("workflow \"" + ewf.name + "\" has no errorTrigger node");
    std::string last;
    for (const auto& [node_id, n] : res.nodes)
      if (n.status == "FAILED")
        if (const auto* node = wf.node(node_id)) last = node->name;
    Item item;
    item.json = {
        {"execution",
         {{"id", info.id}, {"mode", info.mode}, {"error", res.error}, {"lastNodeExecuted", last}}},
        {"workflow", {{"id", info.workflow_id}, {"name", wf.name}}}};
    ExecutionRequest req{
        .info = {.id = "", .workflow_id = wf.error_workflow, .mode = "error", .workflow_name = ""},
        .start = t->id,
        .trigger_items = Items{std::move(item)},
        .pinned = {},
        .respond = {}};
    if (!submit(std::move(ewf), req)) throw std::runtime_error("execution queue is full");
  } catch (const std::exception& e) {
    log::warn("error workflow {} of execution {} not started: {}", wf.error_workflow, info.id,
              e.what());
  }
}

void ExecutionQueue::loop(std::stop_token stop) {
  for (;;) {
    Job job;
    std::stop_token cancel;
    {
      std::unique_lock lock{mu_};
      // Oldest job whose workflow is below its maxConcurrency.
      // ponytail: linear scan of the queue per pick; fine at 1024, index by workflow if not.
      auto it = queued_.end();
      cv_.wait(lock, stop, [&] {
        it = std::ranges::find_if(queued_, [&](const Job& j) {
          if (j.wf.max_concurrency <= 0) return true;
          const auto f = per_flow_.find(j.req.info.workflow_id);
          return f == per_flow_.end() || f->second < static_cast<std::size_t>(j.wf.max_concurrency);
        });
        return it != queued_.end();
      });
      if (stop.stop_requested()) return;
      job = std::move(*it);
      queued_.erase(it);
      auto& r = running_[job.req.info.id];
      r.workflow_id = job.req.info.workflow_id;
      cancel = r.stop.get_token();
      ++per_flow_[r.workflow_id];
    }
    const auto info = job.req.info;
    const auto& id = info.id;
    const auto& wid = info.workflow_id;
    ExecutionResult res{.id = id, .status = "FAILED", .error = "", .nodes = {}};
    try {
      res = executor_.run(job.wf, std::move(job.req), cancel);
    } catch (const std::exception& e) {
      log::error("execution {}: {}", id, e.what());
      finish_queued(id, "FAILED", e.what());  // threw before the RUNNING upsert
      res.error = e.what();
    }
    {
      std::lock_guard lock{mu_};
      running_.erase(id);
      if (--per_flow_[wid] == 0) per_flow_.erase(wid);
    }
    cv_.notify_all();  // a maxConcurrency slot may have opened
    if (res.status == "FAILED" && (info.mode == "cron" || info.mode == "webhook") &&
        !job.wf.error_workflow.empty())
      start_error_workflow(job.wf, info, res);
    if (on_finish) try {
        on_finish(job.wf, info, res);
      } catch (const std::exception& e) {
        log::error("execution {}: {}", id, e.what());
      }
    if (job.done) job.done(res);
  }
}

}  // namespace sutra
