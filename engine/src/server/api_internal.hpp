#pragma once
// Helpers shared by the api_*.cpp files; not part of the public API.

#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/log.hpp"
#include "core/workflow.hpp"
#include "scheduler/scheduler.hpp"
#include "scheduler/webhooks.hpp"
#include "server/api.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::server::detail {

using json = nlohmann::json;

struct HttpError : std::runtime_error {
  HttpError(unsigned status, std::string code, const std::string& message, json details = nullptr)
      : std::runtime_error(message),
        status(status),
        code(std::move(code)),
        details(std::move(details)) {}
  unsigned status;
  std::string code;
  json details;
};

inline HttpError not_found(std::string_view what) {
  return {404, "not_found", std::string{what} + " not found"};
}

inline ApiResponse reply(const json& j, unsigned status = 200) {
  ApiResponse r;
  r.status = status;
  r.body = j.dump();
  return r;
}
// An Auth::Result with a status, as the error body.
inline ApiResponse denied(const Auth::Result& a) {
  const auto code = a.status == 401   ? "unauthorized"
                    : a.status == 403 ? "forbidden"
                    : a.status == 404 ? "not_found"
                    : a.status == 409 ? "conflict"
                                      : "rate_limited";
  auto r =
      reply({{"error", {{"code", code}, {"message", a.message}, {"details", nullptr}}}}, a.status);
  r.retry_after = a.retry_after;
  return r;
}
inline ApiResponse no_content() {
  ApiResponse r;
  r.status = 204;
  return r;
}

std::string now_iso();
std::string iso(SysMs t);
std::optional<SysMs> parse_iso(const std::string& s);
const Node* find_node(const Workflow& wf, const std::string& id);
// Triggers the server polls every pollMinutes (Api::poll): gmailTrigger, imapTrigger,
// rssTrigger; and fileTrigger, every pollSeconds.
bool is_polled(std::string_view type);
// Triggers whose webhook activation registers with the service: githubTrigger, telegramTrigger.
bool is_remote(std::string_view type);
// The workflow's enabled scheduleTriggers and polled triggers, parsed; a bad one is a 400 naming
// its parameters.
std::vector<std::pair<std::string, Schedule>> schedules_of(const Workflow& wf);
// The workflow's enabled webhookTriggers, parsed: a bad one is a 400, two that would answer the
// same request a 409. With `secret` (node id -> its webhook secret) also the remote triggers, at
// github/<node id> or telegram/<node id>, checked by X-Hub-Signature-256 or
// X-Telegram-Bot-Api-Secret-Token.
std::vector<std::pair<std::string, Webhook>> webhooks_of(
    const Workflow& wf, const std::function<std::string(const std::string&)>& secret = {});
std::string hmac_sha256_hex(std::string_view key, std::string_view data);
bool same(std::string_view a, std::string_view b);  // constant time for equal lengths
std::string url_decode(std::string_view s);
// "a=1&b=x%20y" -> {"a": "1", "b": "x y"}. ponytail: a repeated key keeps its last value.
nlohmann::json url_form(std::string_view s);
std::string param(std::string_view query, std::string_view name);
std::int64_t limit_param(std::string_view query);
json parse_body(std::string_view body);
Workflow parse_definition(const json& body);
void require_valid(const Workflow& wf);
json text_or_null(const storage::Stmt& s, int col);  // NULL and "" (no error) both read as null
json items_blob(std::span<const unsigned char> blob);

inline constexpr std::string_view kWorkflowSelect =
    "SELECT id, name, active, version, created_at, updated_at, definition_json FROM workflows ";
json workflow_row(const storage::Stmt& s, bool definition);

inline constexpr std::string_view kExecutionSelect =
    "SELECT id, workflow_id, mode, status, started_at, finished_at, error, retry_of, "
    "workflow_version FROM "
    "executions ";
json execution_row(const storage::Stmt& s);

// Runs a write on the writer thread and waits for its commit. f returns 0, or an HTTP status that
// is turned into an error after the transaction (so a 404 does not roll back the whole batch).
void write(storage::Writer& w, std::string_view what, auto f) {
  switch (w.submit(std::move(f)).get()) {
    case 0:
      return;
    case 404:
      throw not_found(what);
    default:
      throw HttpError{409, "version_conflict", std::string{what}};
  }
}

}  // namespace sutra::server::detail
