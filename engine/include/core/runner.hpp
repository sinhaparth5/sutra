#pragma once

#include <chrono>
#include <expected>
#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/item.hpp"
#include "core/node_types.hpp"
#include "core/workflow.hpp"

namespace sutra {

class DataTables;  // core/data_tables.hpp

using Outputs = std::map<Port, Items>;

struct NodeError {
  std::string message;
  bool cancelled = false;  // the execution was cancelled: never retried, never routed by onError
};

using NodeResult = std::expected<Outputs, NodeError>;

struct ExecutionInfo {
  std::string id;
  std::string workflow_id;
  std::string mode;           // manual | cron | webhook | test | cli
  std::string workflow_name;  // the executor fills it from the workflow when empty
};

using CredentialFn =
    std::function<nlohmann::json(const std::string& id, std::string_view rejected)>;

struct NodeContext {
  const Node& node;
  std::vector<Items> inputs;  // by input index
  nlohmann::json parameters;  // raw: runners resolve {{ }} per item with expr::Resolver
  ExecutionInfo execution;
  // Each callback may be empty.
  std::function<const Outputs*(std::string_view name)> upstream;  // $node["name"]; null = not run
  std::function<void(std::string_view)> log;
  std::function<void(const nlohmann::json&)> emit;  // telemetry
  // Answers the waiting webhook caller ({status, headers, body, contentType}); false when an
  // earlier respondToWebhook already did. Empty outside responseMode "responseNode".
  std::function<bool(const nlohmann::json&)> respond;
  // Decrypted credential {id, name, type, data}; throws when missing or undecryptable. Empty
  // without a vault (sutra run). Never put what it returns into items: they are stored.
  // `rejected`: an OAuth2 access token the service just answered 401 to, forcing one refresh.
  CredentialFn credential;
  // executeWorkflow: runs the stored workflow `id` with `items` as its trigger items and returns
  // the output of its last node; throws when it fails. With wait = false it only queues the run
  // and returns no items. Empty in tests that do not need it.
  std::function<Items(const std::string& id, Items items, std::stop_token stop, bool wait)>
      run_workflow;
  // The stored workflow `id` (the aiAgent node reads its tools' input schemas); throws when there
  // is none. Empty where executeWorkflow cannot run either.
  std::function<Workflow(const std::string& id)> workflow;
  // dataTable: sutra's Data Tables; null without a database (sutra run --no-persist).
  DataTables* tables = nullptr;
};

struct NodeRunner {
  virtual ~NodeRunner() = default;
  // Return outputs or an error, or throw. Long-running work must watch `stop` and return soon
  // after it fires (timeout or cancellation); a runner that ignores it blocks its worker.
  virtual NodeResult run(NodeContext& ctx, std::stop_token stop) = 0;
};

// Sleeps for `d`; true if `stop` fired first.
bool interrupted(std::stop_token stop, std::chrono::milliseconds d);

struct Backoff {
  std::chrono::milliseconds base{1000};
  std::chrono::milliseconds cap{30000};
};

// Runs a node under its settings: per-attempt timeoutMs, retryOnFail/maxTries with exponential
// backoff + jitter, then onError (stop: error; continue: inputs out of the first output port;
// errorPort: inputs + {"error": msg} out of "error"). `cancel` aborts attempts and backoff.
NodeResult run_node(NodeRunner& runner, NodeContext& ctx, const NodeType& type,
                    std::stop_token cancel, Backoff backoff = {});

}  // namespace sutra
