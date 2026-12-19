#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/node_types.hpp"
#include "core/runner.hpp"
#include "core/workflow.hpp"

namespace sutra {

namespace storage {
class Writer;
}

// Fixed set of threads shared by every execution; tasks run FIFO. Destruction finishes the queued
// tasks, then joins.
class WorkerPool {
 public:
  explicit WorkerPool(std::size_t threads = 0);  // 0 = hardware threads (min 2)
  void post(std::move_only_function<void()> task);

 private:
  void loop(std::stop_token stop);

  std::mutex mu_;
  std::condition_variable_any cv_;
  std::deque<std::move_only_function<void()>> q_;
  std::vector<std::jthread> threads_;  // last: stopped and joined first
};

struct ExecutionRequest {
  ExecutionInfo info;  // id is minted (UUIDv7) when empty
  std::string start;   // id of the node the execution starts from (normally the trigger)
  std::optional<Items> trigger_items;   // emitted by `start` instead of running it
  std::map<std::string, Items> pinned;  // node id -> items, used instead of running the node in
                                        // manual/test mode
  std::function<bool(const nlohmann::json&)> respond;  // NodeContext::respond
};

struct NodeRun {
  std::string status;  // SUCCESS | FAILED | SKIPPED | CANCELED
  Outputs outputs;
  std::string error;
  // ctx.log lines (Code node console.*), newline-terminated. Also in node_runs.logs.
  std::string logs;
  std::chrono::steady_clock::time_point started, finished;
};

struct ExecutionResult {
  std::string id;
  std::string status;  // SUCCESS | FAILED | CANCELED
  std::string error;
  std::map<std::string, NodeRun> nodes;  // by node id; only nodes reachable from `start`
};

// What a finished run returns to its caller (executeWorkflow, an MCP tool call): every item of the
// last node that finished with output.
Items final_items(const ExecutionResult& res);

// EXECUTION_STARTED, NODE_RUNNING, NODE_COMPLETED, NODE_FAILED, EXECUTION_FINISHED.
// NODE_COMPLETED / NODE_FAILED data: status, items (total), itemCount {port: n}, durationMs, error,
// logs (when any).
struct Event {
  std::string type;
  std::string execution_id;
  std::string workflow_id;  // "" for CLI runs
  std::string node_id;      // "" for execution events
  nlohmann::json data;
};
// Called serially (under the execution's lock) from worker threads: keep it quick.
using EventSink = std::function<void(const Event&)>;

// Runs workflows on a shared pool with Kahn's algorithm (design doc §3, Execution semantics).
// A node is ready once all its incoming edges resolve: items delivered, or skipped because the
// source port emitted nothing. A node whose inputs are all skipped is SKIPPED and propagates.
// A node error (not routed by onError) fails the execution: in-flight nodes are stopped and nodes
// that never ran are CANCELED. Each reachable node gets exactly one node_runs row.
class Executor {
 public:
  Executor(WorkerPool& pool, const NodeRegistry& registry, storage::Writer* writer = nullptr,
           EventSink events = {})
      : pool_(pool), registry_(registry), writer_(writer), events_(std::move(events)) {}

  // Blocks until the execution finishes; never call it from a pool worker. `cancel` stops it
  // (status CANCELED). Throws std::invalid_argument if `req.start` is not a node of `wf`.
  ExecutionResult run(const Workflow& wf, ExecutionRequest req, std::stop_token cancel = {});

  Backoff backoff;  // retryOnFail delays
  // NodeContext::credential for every node; serve sets it to the vault.
  CredentialFn credentials;
  // A stored workflow by id (throws when there is none); serve sets it. Empty: executeWorkflow
  // nodes fail.
  std::function<Workflow(const std::string& id)> load_workflow;
  int depth = 0;  // sub-workflow nesting of the executions this executor runs
  // Queues an execution without waiting (serve: ExecutionQueue::submit); false when the queue is
  // full. Empty: executeWorkflow with waitForCompletion false fails.
  std::function<bool(Workflow wf, ExecutionRequest& req)> submit;
  DataTables* tables = nullptr;  // NodeContext::tables

  // NodeContext::run_workflow: runs workflow `id` from its executeWorkflowTrigger (else its
  // manualTrigger) in mode "subworkflow" on a pool of its own, so a parent node blocking a worker
  // cannot starve it. Returns the items of the last node to finish with output; throws when the
  // run does not succeed or nesting passes 10. With wait = false the run goes through `submit`
  // instead and nothing is returned. A parent with no stored workflow id (sutra run) records its
  // sub-runs without one too.
  Items run_workflow(const std::string& id, Items items, std::stop_token stop, bool wait,
                     const ExecutionInfo& parent);

 private:
  WorkerPool& pool_;
  const NodeRegistry& registry_;
  storage::Writer* writer_;
  EventSink events_;
};

}  // namespace sutra
