#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/queue.hpp"
#include "scheduler/scheduler.hpp"
#include "scheduler/webhooks.hpp"
#include "security/master_key.hpp"
#include "security/oauth2.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::server {

struct ApiResponse {
  unsigned status = 200;
  std::string body;  // JSON; empty for 204
};

struct WebhookReply {
  unsigned status = 200;
  std::string content_type = "application/json";
  std::map<std::string, std::string> headers;  // set after content_type, so they can override it
  std::string body;
};
using WebhookDone = std::function<void(WebhookReply)>;

// REST API v1 (docs/api/openapi.yaml), transport-free so tests call it directly. Reads lease a
// connection from the pool; writes go through the writer queue.
// ponytail: handlers block their caller (an io thread) on SQLite; move them onto a pool if slow
// queries starve the acceptor.
class Api {
 public:
  // An empty token turns auth off; serve passes $SUTRA_API_TOKEN. Without a key the /credentials
  // routes answer 503, without oauth the /oauth2 ones.
  Api(storage::Database& db, storage::Writer& writer, ExecutionQueue& queue, std::string token = "",
      const security::MasterKey* key = nullptr, security::OAuth2* oauth = nullptr);

  // target: path under /api/v1 plus query string. authorization: the Authorization header.
  ApiResponse handle(std::string_view method, std::string_view target, std::string_view body,
                     std::string_view authorization = "");

  // Whether `authorization` (an Authorization header value) passes; always true with no token.
  bool authorized(std::string_view authorization) const;

  // /webhook/<workflow id>/<path> and /webhook-test/...: runs the matching webhookTrigger with
  // {headers, params, query, body}. `done` gets exactly one reply: maybe before this returns,
  // maybe later from a runner thread (responseMode lastNode / responseNode). headers: lower-case
  // names to values.
  void webhook(std::string_view method, std::string_view target, const nlohmann::json& headers,
               std::string_view body, WebhookDone done);

  // GET /oauth2/callback?state&code (outside /api/v1, no token: the random single-use state is
  // the proof): the provider's redirect after consent. Answers a small HTML page.
  WebhookReply oauth2_callback(std::string_view query);

  // Boot: registers the scheduleTriggers (honouring missedRuns since each workflow's last cron
  // run) and webhookTriggers of every active workflow.
  void load_triggers();
  std::chrono::steady_clock::time_point scheduler_heartbeat() const {
    return scheduler_.heartbeat();
  }

  // Boot, before load_triggers and before serving: executions left QUEUED or RUNNING by a dead
  // process become INTERRUPTED; those of a workflow with retryOnCrash are queued again as new
  // executions (same mode, start node and trigger items) with retryOf set. Returns how many were
  // interrupted.
  std::size_t recover();

  // Retention: deletes finished executions (and their node_runs) started before now - max_age, or
  // older than the newest max_count, in writer ops of <= 500 rows that each end with
  // PRAGMA incremental_vacuum. serve calls it hourly. Returns how many were deleted.
  std::size_t prune(SysMs now, std::chrono::days max_age, std::int64_t max_count);

  // Every route as "METHOD /path" with OpenAPI-style {params}; the spec check test compares it
  // with docs/api/openapi.yaml.
  static std::vector<std::string> route_list();

 private:
  struct Req {
    std::vector<std::string> seg;  // path segments under /api/v1, url-decoded
    std::string_view query, body;
  };
  struct Route {
    std::string_view method, path;
    ApiResponse (Api::*fn)(const Req&);
  };
  static std::span<const Route> routes();

  // Handlers: api_workflows.cpp, api_executions.cpp, api_webhooks.cpp, api_credentials.cpp.
  ApiResponse cancel_execution(const Req& rq);
  ApiResponse create_credential(const Req& rq);
  ApiResponse delete_credential(const Req& rq);
  ApiResponse list_credential_types(const Req& rq);
  ApiResponse list_credentials(const Req& rq);
  ApiResponse read_credential(const Req& rq);
  ApiResponse test_credential(const Req& rq);
  ApiResponse update_credential(const Req& rq);
  const security::MasterKey& vault_key() const;  // 503 without one
  ApiResponse oauth2_auth_url(const Req& rq);
  ApiResponse check_workflow(const Req& rq);
  ApiResponse create_workflow(const Req& rq);
  ApiResponse delete_execution(const Req& rq);
  ApiResponse delete_workflow(const Req& rq);
  ApiResponse get_node_types(const Req& rq);
  ApiResponse get_stats(const Req& rq);
  ApiResponse list_executions(const Req& rq);
  ApiResponse list_pins(const Req& rq);
  ApiResponse list_schedules(const Req& rq);
  ApiResponse list_workflows(const Req& rq);
  ApiResponse preview_expression(const Req& rq);
  ApiResponse put_pin(const Req& rq);
  ApiResponse delete_pin(const Req& rq);
  ApiResponse listen_webhook_test(const Req& rq);
  ApiResponse read_execution(const Req& rq);
  ApiResponse read_node_run(const Req& rq);
  ApiResponse read_workflow(const Req& rq);
  ApiResponse retry_execution(const Req& rq);
  ApiResponse run_workflow(const Req& rq);
  ApiResponse toggle_workflow(const Req& rq);  // activate and deactivate
  ApiResponse update_workflow(const Req& rq);
  nlohmann::json get_workflow(const std::string& id);  // 404 if missing

  ApiResponse route(std::string_view method, std::string_view path, std::string_view query,
                    std::string_view body);
  std::string start(const std::string& workflow_id, Workflow wf);  // returns the execution id
  // Queues a new run of wf from start with the stored trigger items (JSON array, "" = [{}]),
  // retryOf = of. Returns the new id; 429 if the queue is full.
  std::string resubmit(const std::string& of, const std::string& workflow_id,
                       const std::string& mode, const std::string& start,
                       const std::string& trigger, Workflow wf);
  void fire_cron(const std::string& workflow_id, const std::string& trigger_id);

  // Registers (or with an empty list removes) the workflow's live webhook routes.
  void set_webhooks(const std::string& workflow_id, const Workflow& wf,
                    std::vector<std::pair<std::string, Webhook>> hooks);

  storage::Database& db_;
  storage::Writer& writer_;
  ExecutionQueue& queue_;
  std::string token_;
  const security::MasterKey* key_;
  security::OAuth2* oauth_;
  WebhookRouter router_;
  Scheduler scheduler_;  // last: its thread calls fire_cron, so it stops first
};

}  // namespace sutra::server
