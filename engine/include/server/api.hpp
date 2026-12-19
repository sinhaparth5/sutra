#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/data_tables.hpp"
#include "core/mqtt.hpp"
#include "core/queue.hpp"
#include "scheduler/scheduler.hpp"
#include "scheduler/webhooks.hpp"
#include "security/master_key.hpp"
#include "security/oauth2.hpp"
#include "server/alerts.hpp"
#include "server/auth.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::server {

struct ApiResponse {
  unsigned status = 200;
  std::string body;        // JSON; empty for 204
  std::string set_cookie;  // a Set-Cookie value, or empty
  int retry_after = 0;     // seconds for Retry-After with 429; 0 = the default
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
  // No auth (or one that is not enabled) leaves the API open. Without a key the /credentials
  // routes answer 503, without oauth the /oauth2 ones.
  Api(storage::Database& db, storage::Writer& writer, ExecutionQueue& queue, Auth* auth = nullptr,
      const security::MasterKey* key = nullptr, security::OAuth2* oauth = nullptr,
      Alerts* alerts = nullptr);

  // target: path under /api/v1 plus query string. /auth/login and /auth/logout are public; every
  // other route goes through Auth::check.
  ApiResponse handle(std::string_view method, std::string_view target, std::string_view body,
                     const Caller& caller = {});

  // The /api/v1/ws upgrade's check (a WebSocket counts as unsafe: it must be same-origin).
  Auth::Result authorize(const Caller& caller) const {
    return auth_ ? auth_->check(caller, true) : Auth::Result{};
  }
  // The header a trusted proxy names the user in (--trust-proxy-auth), or empty.
  std::string_view proxy_header() const {
    return auth_ ? std::string_view{auth_->proxy_header()} : std::string_view{};
  }

  // /webhook/<workflow id>/<path> and /webhook-test/...: runs the matching webhookTrigger with
  // {headers, params, query, body}. `done` gets exactly one reply: maybe before this returns,
  // maybe later from a runner thread (responseMode lastNode / responseNode). headers: lower-case
  // names to values. /form/... and /form-test/...: a formTrigger's page (GET) and submissions
  // (POST, rate limited per `ip`), answered as HTML (api_forms.cpp). /chat/... and /chat-test/...:
  // a chatTrigger's page (GET), embed script (GET ?widget) and messages (POST {sessionId,
  // message} -> {reply}, rate limited per `ip`). /mcp: the MCP server (Streamable HTTP, JSON-RPC
  // answered as JSON) for an MCP token: each executeWorkflowTrigger with exposeViaMcp is a tool,
  // and list_workflows / get_execution when Settings switches them on.
  void webhook(std::string_view method, std::string_view target, const nlohmann::json& headers,
               std::string_view body, WebhookDone done, std::string_view ip = {});
  std::string client_ip(const Caller& c) const {
    return auth_ ? auth_->client_ip(c) : std::string{c.peer};
  }

  // GET /oauth2/callback?state&code (outside /api/v1, no token: the random single-use state is
  // the proof): the provider's redirect after consent. Answers a small HTML page.
  WebhookReply oauth2_callback(std::string_view query);

  // Boot: registers the scheduleTriggers (honouring missedRuns since each workflow's last cron
  // run) and webhookTriggers of every active workflow, and polls its polling triggers once.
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
  ApiResponse mcp_tools(const Req& rq);
  ApiResponse update_credential(const Req& rq);
  const security::MasterKey& vault_key() const;  // 503 without one
  ApiResponse oauth2_auth_url(const Req& rq);
  // api_settings.cpp: the email sender (#71).
  ApiResponse get_email_settings(const Req& rq);
  ApiResponse put_email_settings(const Req& rq);
  ApiResponse test_email(const Req& rq);
  // /settings/alerts (#87): server/alerts; 503 without an Alerts.
  ApiResponse get_alert_settings(const Req& rq);
  ApiResponse put_alert_settings(const Req& rq);
  ApiResponse test_alert(const Req& rq);
  Alerts& alerts() const;
  // api_mcp.cpp (#96): /settings/mcp, its tokens (scope "mcp") and the read-only tools switch.
  ApiResponse get_mcp_settings(const Req& rq);
  ApiResponse put_mcp_settings(const Req& rq);
  ApiResponse create_mcp_token(const Req& rq);
  ApiResponse delete_mcp_token(const Req& rq);
  bool mcp_read_tools();
  // api_assistant.cpp (#104): the editor's chat assistant.
  ApiResponse get_assistant_settings(const Req& rq);
  ApiResponse put_assistant_settings(const Req& rq);
  ApiResponse ask_assistant(const Req& rq);
  nlohmann::json assistant_settings();  // {credentialId, model, baseUrl}; "" when unset
  // /data-tables (#86): core/data_tables over REST.
  ApiResponse list_data_tables(const Req& rq);
  ApiResponse create_data_table(const Req& rq);
  ApiResponse read_data_table(const Req& rq);
  ApiResponse update_data_table(const Req& rq);
  ApiResponse delete_data_table(const Req& rq);
  ApiResponse list_data_rows(const Req& rq);
  ApiResponse create_data_rows(const Req& rq);
  ApiResponse update_data_row(const Req& rq);
  ApiResponse delete_data_row(const Req& rq);
  nlohmann::json email_settings();  // {credentialId, from, baseUrl}; "" when unset
  void send_email(const std::string& to, const std::string& subject, const std::string& text);
  ApiResponse forgot_password(std::string_view body, const Caller& caller);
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
  ApiResponse list_versions(const Req& rq);
  ApiResponse read_version(const Req& rq);
  ApiResponse restore_version(const Req& rq);
  // Stores wf as the next version of workflow id if `version` is still current (else 409), keeps
  // it in the version history, and re-registers an active workflow's triggers.
  nlohmann::json save_workflow(const std::string& id, std::int64_t version, const Workflow& wf,
                               std::string_view note);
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
  // Polling triggers (gmailTrigger, imapTrigger, rssTrigger, fileTrigger): fire_cron queues them
  // here, off the scheduler thread. Each poll reads and stores its cursor in settings
  // ("poll:<workflow>:<node>") and starts a run only when it found new items.
  void poll_loop(std::stop_token stop);
  void poll(const std::string& workflow_id, const std::string& trigger_id);
  void queue_poll(const std::string& workflow_id, const std::string& trigger_id);
  // Every enabled polling trigger of `wf`, now: on activation, edit and boot. A trigger's first
  // poll only records where the source is, so without this whatever arrived before the first
  // scheduled poll (pollMinutes later) would never fire.
  void poll_now(const std::string& workflow_id, const Workflow& wf);
  // A context for a trigger's own service calls (poll, webhook registration): its parameters and
  // the vault's credentials.
  NodeContext service_ctx(const Node& n);
  // node id -> the secret of its remote webhook, derived from the key; empty without a key.
  std::function<std::string(const std::string&)> secrets(const std::string& workflow_id) const;
  // Registers (on) or removes the service's webhook of one githubTrigger / telegramTrigger, at
  // $SUTRA_PUBLIC_URL/webhook/<workflow>/github|telegram/<node id>. Throws on failure.
  void remote_hook(bool on, const std::string& workflow_id, const Node& n);
  // Activation, edits and deletion: removes the remote webhooks of `before` that `after` lacks
  // (failures only logged), then registers the ones `after` adds (same id, type and parameters
  // count as kept). A failed registration removes those this call added and is a 502.
  void sync_remote(const std::string& workflow_id, const Workflow* before, const Workflow* after);

  // Queues the trigger of `m` with one item. Answers per its responseMode: now(execution id) at
  // once (immediately); else the first respondToWebhook, or end(result) when the execution ends.
  // False when the queue is full (nothing was answered).
  bool fire(const std::string& workflow_id, const WebhookRouter::Match& m, bool test, Item item,
            const WebhookDone& done, const std::function<WebhookReply(const std::string&)>& now,
            std::function<WebhookReply(const ExecutionResult&)> end);
  void form(const std::string& workflow_id, const WebhookRouter::Match& m, bool test,
            std::string_view method, const nlohmann::json& headers, std::string_view body,
            std::string_view ip, const WebhookDone& done);
  void chat(const std::string& workflow_id, const WebhookRouter::Match& m, bool test,
            std::string_view method, std::string_view query, const nlohmann::json& headers,
            std::string_view body, std::string_view ip, const WebhookDone& done);
  void mcp(std::string_view method, const nlohmann::json& headers, std::string_view body,
           const WebhookDone& done);
  // Counts one post from `key` (a client IP, prefixed per page kind) in its current minute; true
  // once it is over `per_minute`.
  bool over_limit(const std::string& key, int per_minute);

  // Registers (or with an empty list removes) the workflow's live webhook routes.
  void set_webhooks(const std::string& workflow_id, const Workflow& wf,
                    std::vector<std::pair<std::string, Webhook>> hooks);

  storage::Database& db_;
  storage::Writer& writer_;
  ExecutionQueue& queue_;
  Auth* auth_;
  const security::MasterKey* key_;
  security::OAuth2* oauth_;
  Alerts* alerts_;
  DataTables tables_;
  WebhookRouter router_;
  std::mutex form_mu_;  // form and chat posts per client IP: {window start, count}
  std::map<std::string, std::pair<std::chrono::steady_clock::time_point, int>> form_posts_;
  std::mutex poll_mu_;
  std::condition_variable_any poll_cv_;
  std::deque<std::pair<std::string, std::string>> polls_;  // (workflow, trigger)
  MqttHub mqtt_;         // mqttTrigger connections; its thread submits runs
  std::jthread poller_;  // before scheduler_, which feeds it
  Scheduler scheduler_;  // last: its thread calls fire_cron, so it stops first
};

}  // namespace sutra::server
