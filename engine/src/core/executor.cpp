#include "core/executor.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <stdexcept>
#include <unordered_map>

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

nlohmann::json item_json(const Item& it) {
  nlohmann::json j = {{"json", it.json}};
  if (it.binary)
    j["binary"] = {{"key", it.binary->key},
                   {"mimeType", it.binary->mime_type},
                   {"fileName", it.binary->file_name},
                   {"size", it.binary->size}};
  if (it.paired) j["pairedItem"] = {{"item", it.paired->item}, {"input", it.paired->input}};
  return j;
}

// node_runs blobs: flat item arrays, each item tagged with its input index / output port.
std::vector<unsigned char> inputs_blob(const std::vector<Items>& inputs) {
  auto all = nlohmann::json::array();
  for (std::size_t i = 0; i < inputs.size(); ++i)
    for (const auto& it : inputs[i]) {
      auto j = item_json(it);
      j["input"] = i;
      all.push_back(std::move(j));
    }
  return storage::compress(storage::encode_items(all));
}

std::vector<unsigned char> outputs_blob(const Outputs& outputs) {
  auto all = nlohmann::json::array();
  for (const auto& [port, items] : outputs)
    for (const auto& it : items) {
      auto j = item_json(it);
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
  std::stop_source stop{};  // fired on failure or cancel; every node attempt watches it

  std::mutex mu{};
  std::condition_variable idle{};
  std::vector<N> nodes{};
  std::unordered_map<std::string_view, std::size_t> by_id{}, by_name{};
  int in_flight = 0;
  bool finished = false;
  std::string status = "SUCCESS", error{};

  void emit(std::string type, std::string node_id, nlohmann::json data = nlohmann::json::object()) {
    if (events) events({std::move(type), req.info.id, std::move(node_id), std::move(data)});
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
             count = item_count(r.outputs), in = std::move(in), out = std::move(out),
             err = r.error](storage::Connection& c) {
      c.query(
           "INSERT INTO node_runs(execution_id, node_id, status, started_at, duration_ms, "
           "item_count, input_zst, output_zst, error) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)")
          .bind(exec, node, st, started_at, duration_ms, count, std::span{in}, std::span{out}, err)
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
    emit("NODE_COMPLETED", n.node->id, {{"status", n.run.status}});
  }

  // Caller holds mu.
  void schedule(std::size_t i) {
    ++in_flight;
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

    // ponytail: parameters go in unresolved until the {{ }} resolver lands (#30).
    NodeContext ctx{node,
                    std::move(n.inputs),
                    node.parameters,
                    req.info,
                    [this](std::string_view name) { return upstream(name); },
                    {},
                    {}};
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
    persist_node(i, started_at,
                 std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count(),
                 std::move(in), std::move(out));
    emit(res ? "NODE_COMPLETED" : "NODE_FAILED", node.id,
         {{"status", n.run.status}, {"items", item_count(n.run.outputs)}, {"error", n.run.error}});
    if (res && status == "SUCCESS") propagate(i, n.run.outputs);
    if (in_flight == 0) idle.notify_all();
  }
};

}  // namespace

ExecutionResult Executor::run(const Workflow& wf, ExecutionRequest req, std::stop_token cancel) {
  if (!wf.node(req.start))
    throw std::invalid_argument{"start node \"" + req.start + "\" is not in the workflow"};
  if (req.info.id.empty()) req.info.id = uuid_v7();

  Run r{.wf = wf,
        .req = std::move(req),
        .pool = pool_,
        .registry = registry_,
        .writer = writer_,
        .events = events_,
        .backoff = backoff};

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
        "INSERT INTO executions(id, workflow_id, mode, status, started_at) VALUES (?, ?, ?, "
        "'RUNNING', ?)");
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
  r.persist([id = info.id, st = r.status, err = r.error, at = now_iso()](storage::Connection& c) {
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

}  // namespace sutra
