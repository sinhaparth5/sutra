#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/workflow.hpp"

namespace sutra {

// A webhookTrigger's parameters (docs/workflow-format.md).
struct Webhook {
  std::vector<std::string> methods;      // upper case; default {"POST"}
  std::vector<std::string> path;         // slug segments; ":name" captures one segment
  std::string response_mode;             // immediately | lastNode | responseNode
  bool raw_body = false;                 // body as a string, never parsed
  std::string auth_header, auth_value;   // headerAuth: the header must equal the value
  std::string hmac_header, hmac_secret;  // hmac: hex HMAC-SHA256 of the body, "sha256=" allowed
  std::string page;     // "" for webhooks; "form" or "chat": a page served at /form or /chat
  nlohmann::json form;  // a formTrigger's or chatTrigger's parameters; null for webhooks
};

// Throws std::invalid_argument.
Webhook parse_webhook(const nlohmann::json& params);

// A formTrigger: GET shows the form and POST submits it, at /form/<workflow>/<path>. Checks the
// fields (label, type, select options) and maps responseMode onSubmit|lastNode|responseNode to
// the webhook's immediately|lastNode|responseNode. Throws std::invalid_argument.
Webhook parse_form(const nlohmann::json& params);

// A chatTrigger: GET shows the chat page (?widget: the embed script) and POST sends one message,
// at /chat/<workflow>/<path>. Always responseNode: a respondToChat answers, else the last node.
// Checks basicAuth and allowedOrigins. Throws std::invalid_argument.
Webhook parse_chat(const nlohmann::json& params);

// Same kind (webhook, form or chat), same methods overlap and the same path shape ("users/:id" ==
// "users/:x"): ambiguous.
bool webhooks_clash(const Webhook& a, const Webhook& b);

// Webhook routes by namespace (live /webhook, test /webhook-test) and workflow id. A lookup holds
// the lock only to copy the workflow's routes pointer; set() swaps that pointer under it, so
// toggling workflows never stalls requests. A plain mutex, not shared_mutex: glibc's rwlock
// prefers readers, and steady webhook traffic starved set() forever.
// ponytail: map by workflow id, then a linear match over that workflow's few triggers, instead
// of a full radix tree; every path starts with the workflow id, so nothing else shares a level.
class WebhookRouter {
 public:
  using Time = std::chrono::steady_clock::time_point;
  using Clock = std::function<Time()>;

  struct Flow {
    std::shared_ptr<const Workflow> wf;
    std::vector<std::pair<std::string, Webhook>> hooks;  // trigger node id, parameters
    Time expires = Time::max();                          // test listeners: now + 120 s
  };
  struct Match {
    std::shared_ptr<const Flow> flow;
    std::size_t hook;       // index into flow->hooks
    nlohmann::json params;  // ":name" captures
  };

  explicit WebhookRouter(Clock now = {});

  // Replaces the workflow's routes in one namespace; null removes them.
  // ponytail: expired test listeners stay until replaced; they are a few bytes each.
  void set(bool test, const std::string& workflow_id, std::shared_ptr<const Flow> flow);

  // The route for `method` and the slug segments; static segments beat ":params". `page` picks
  // formTriggers ("form") or chatTriggers ("chat") instead of webhooks ("").
  std::optional<Match> find(bool test, std::string_view workflow_id, std::string_view method,
                            const std::vector<std::string>& path, std::string_view page = {}) const;

  Time now() const { return now_(); }

 private:
  Clock now_;
  mutable std::mutex mu_;
  std::map<std::string, std::shared_ptr<const Flow>, std::less<>> flows_[2];  // [test]
};

}  // namespace sutra
