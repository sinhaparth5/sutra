#include "server/api.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

#include "api_internal.hpp"
#include "core/nodes.hpp"
#include "core/validate.hpp"
#include "core/workflow.hpp"
#include "storage/codec.hpp"

namespace sutra::server {

namespace detail {
using json = nlohmann::json;

std::string now_iso() {
  return std::format(
      "{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
}

std::string iso(SysMs t) { return std::format("{:%FT%TZ}", t); }

std::optional<SysMs> parse_iso(const std::string& s) {
  std::istringstream in{s};
  SysMs t;
  in >> std::chrono::parse("%FT%TZ", t);
  if (!in || in.peek() != std::char_traits<char>::eof()) return std::nullopt;
  return t;
}

const Node* find_node(const Workflow& wf, const std::string& id) {
  const auto it = std::ranges::find_if(wf.nodes, [&](const Node& n) { return n.id == id; });
  return it == wf.nodes.end() ? nullptr : &*it;
}

bool is_polled(std::string_view type) {
  return type == "gmailTrigger" || type == "rssTrigger" || type == "fileTrigger" ||
         type == "imapTrigger";
}
bool is_remote(std::string_view type) {
  return type == "githubTrigger" || type == "telegramTrigger";
}

std::vector<std::pair<std::string, Schedule>> schedules_of(const Workflow& wf) {
  std::vector<std::pair<std::string, Schedule>> out;
  for (std::size_t i = 0; i < wf.nodes.size(); ++i) {
    const auto& n = wf.nodes[i];
    if ((n.type != "scheduleTrigger" && !is_polled(n.type)) || n.disabled) continue;
    try {
      out.emplace_back(
          n.id,
          is_polled(n.type)
              ? parse_schedule({{"interval", n.type == "fileTrigger"
                                                 ? n.parameters.value("pollSeconds", 5)
                                                 : 60 * n.parameters.value("pollMinutes", 1)}})
              : parse_schedule(n.parameters));
    } catch (const std::invalid_argument& e) {
      throw HttpError{400,
                      "invalid_workflow",
                      "\"" + n.name + "\": " + e.what(),
                      {{"path", std::format("nodes[{}].parameters", i)}}};
    }
  }
  return out;
}

std::vector<std::pair<std::string, Webhook>> webhooks_of(
    const Workflow& wf, const std::function<std::string(const std::string&)>& secret) {
  std::vector<std::pair<std::string, Webhook>> out;
  std::vector<std::size_t> index;
  for (std::size_t i = 0; i < wf.nodes.size(); ++i) {
    const auto& n = wf.nodes[i];
    if (n.disabled) continue;
    const bool github = n.type == "githubTrigger";
    if (is_remote(n.type) && secret) {
      Webhook h;
      h.methods = {"POST"};
      h.path = {github ? "github" : "telegram", n.id};
      h.response_mode = "immediately";
      (github ? h.hmac_header : h.auth_header) =
          github ? "x-hub-signature-256" : "x-telegram-bot-api-secret-token";
      (github ? h.hmac_secret : h.auth_value) = secret(n.id);
      out.emplace_back(n.id, std::move(h));
    } else if (n.type == "webhookTrigger" || n.type == "formTrigger" || n.type == "chatTrigger") {
      try {
        out.emplace_back(n.id, n.type == "formTrigger"   ? parse_form(n.parameters)
                               : n.type == "chatTrigger" ? parse_chat(n.parameters)
                                                         : parse_webhook(n.parameters));
      } catch (const std::invalid_argument& e) {
        throw HttpError{400,
                        "invalid_workflow",
                        "\"" + n.name + "\": " + e.what(),
                        {{"path", std::format("nodes[{}].parameters", i)}}};
      }
    } else {
      continue;
    }
    for (std::size_t j = 0; j + 1 < out.size(); ++j)
      if (webhooks_clash(out[j].second, out.back().second))
        throw HttpError{409,
                        "webhook_conflict",
                        "\"" + n.name + "\" and \"" + wf.nodes[index[j]].name +
                            "\" answer the same method and path",
                        {{"path", std::format("nodes[{}].parameters.path", i)}}};
    index.push_back(i);
  }
  return out;
}

bool same(std::string_view a, std::string_view b) {  // constant time for equal lengths
  if (a.size() != b.size()) return false;
  unsigned char d = 0;
  for (std::size_t i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
  return d == 0;
}

std::string url_decode(std::string_view s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    unsigned char c = 0;
    if (s[i] == '%' && i + 2 < s.size() &&
        std::from_chars(s.data() + i + 1, s.data() + i + 3, c, 16).ptr == s.data() + i + 3) {
      out += static_cast<char>(c);
      i += 2;
    } else {
      out += s[i] == '+' ? ' ' : s[i];
    }
  }
  return out;
}

std::string param(std::string_view query, std::string_view name) {
  while (!query.empty()) {
    const auto amp = query.find('&');
    const auto kv = query.substr(0, amp);
    const auto eq = kv.find('=');
    if (kv.substr(0, eq) == name) return eq == kv.npos ? "" : url_decode(kv.substr(eq + 1));
    query = amp == query.npos ? "" : query.substr(amp + 1);
  }
  return "";
}

std::int64_t limit_param(std::string_view query) {
  const auto s = param(query, "limit");
  std::int64_t n = 50;
  if (!s.empty() && std::from_chars(s.data(), s.data() + s.size(), n).ptr != s.data() + s.size())
    throw HttpError{400, "bad_request", "limit must be an integer"};
  return std::clamp<std::int64_t>(n, 1, 200);
}

json parse_body(std::string_view body) {
  auto j = json::parse(body, nullptr, false);
  if (j.is_discarded()) throw HttpError{400, "invalid_json", "request body is not valid JSON"};
  if (!j.is_object()) throw HttpError{400, "bad_request", "request body must be a JSON object"};
  return j;
}

Workflow parse_definition(const json& body) {
  if (!body.contains("definition")) throw HttpError{400, "bad_request", "missing \"definition\""};
  try {
    return parse_workflow(body["definition"].dump());
  } catch (const WorkflowError& e) {
    throw HttpError{400, "invalid_workflow", e.what(), {{"path", e.path()}}};
  }
}

void require_valid(const Workflow& wf) {
  const auto diags = validate(wf);
  if (has_errors(diags))
    throw HttpError{400, "invalid_workflow", "workflow has errors", diagnostics_json(diags)};
}

json text_or_null(const storage::Stmt& s, int col) {  // NULL and "" (no error) both read as null
  return s.text(col).empty() ? json(nullptr) : json(std::string{s.text(col)});
}

json items_blob(std::span<const unsigned char> blob) {
  return blob.empty() ? json::array() : json::parse(storage::decompress(blob));
}

json workflow_row(const storage::Stmt& s, bool definition) {
  json j{{"id", s.text(0)},       {"name", s.text(1)},      {"active", s.int64(2) != 0},
         {"version", s.int64(3)}, {"createdAt", s.text(4)}, {"updatedAt", s.text(5)}};
  if (definition) j["definition"] = json::parse(s.text(6));
  return j;
}

json execution_row(const storage::Stmt& s) {
  return {{"id", s.text(0)},
          {"workflowId", text_or_null(s, 1)},
          {"mode", s.text(2)},
          {"status", s.text(3)},
          {"startedAt", s.text(4)},
          {"finishedAt", text_or_null(s, 5)},
          {"error", text_or_null(s, 6)},
          {"retryOf", text_or_null(s, 7)},
          {"workflowVersion", s.is_null(8) ? json(nullptr) : json(s.int64(8))}};
}

}  // namespace detail

using namespace detail;

namespace {
constexpr std::string_view kPrefix = "/api/v1";
}  // namespace

Api::Api(storage::Database& db, storage::Writer& writer, ExecutionQueue& queue, Auth* auth,
         const security::MasterKey* key, security::OAuth2* oauth, Alerts* alerts)
    : db_(db),
      writer_(writer),
      queue_(queue),
      auth_(auth),
      key_(key),
      oauth_(oauth),
      alerts_(alerts),
      tables_(db, writer),
      mqtt_(
          [this](const std::string& id) {
            if (!oauth_) throw std::runtime_error("the credential vault is not available");
            return oauth_->credential(id);
          },
          [this](const std::string& workflow_id, const std::shared_ptr<const Workflow>& wf,
                 const std::string& node_id, Item item) {
            ExecutionRequest req{.info = {.id = "",
                                          .workflow_id = workflow_id,
                                          .mode = "webhook",
                                          .workflow_name = ""},
                                 .start = node_id,
                                 .trigger_items = Items{std::move(item)},
                                 .pinned = {},
                                 .respond = {}};
            if (!queue_.submit(Workflow{*wf}, req)) {
              log::warn("mqtt {} MISSED: execution queue is full", workflow_id);
              if (alerts_) alerts_->missed(workflow_id, wf.get(), "the execution queue is full");
            }
          }),
      poller_([this](std::stop_token st) { poll_loop(st); }),
      scheduler_([this](const std::string& w, const std::string& t) { fire_cron(w, t); }) {}

void Api::load_triggers() {
  auto r = db_.read();
  auto s = r->query(
      "SELECT w.id, w.definition_json, COALESCE((SELECT MAX(started_at) FROM executions e "
      "WHERE e.workflow_id = w.id AND e.mode = 'cron'), w.updated_at) FROM workflows w "
      "WHERE w.active = 1");
  while (s.step()) {
    const std::string id{s.text(0)};
    try {
      const auto wf = parse_workflow(s.text(1));
      set_webhooks(id, wf, webhooks_of(wf, secrets(id)));
      scheduler_.set(id, schedules_of(wf), parse_iso(std::string{s.text(2)}));
      poll_now(id, wf);  // catch up on what arrived while the server was down
      mqtt_.set(id, std::make_shared<const Workflow>(wf));
    } catch (const std::exception& e) {
      log::warn("workflow {} not scheduled: {}", id, e.what());
    }
  }
}

void Api::set_webhooks(const std::string& workflow_id, const Workflow& wf,
                       std::vector<std::pair<std::string, Webhook>> hooks) {
  router_.set(false, workflow_id,
              hooks.empty() ? nullptr
                            : std::make_shared<const WebhookRouter::Flow>(
                                  WebhookRouter::Flow{.wf = std::make_shared<const Workflow>(wf),
                                                      .hooks = std::move(hooks),
                                                      .expires = WebhookRouter::Time::max()}));
}

void Api::fire_cron(const std::string& workflow_id, const std::string& trigger_id) {
  try {
    auto r = db_.read();
    auto s = r->query("SELECT definition_json FROM workflows WHERE id = ? AND active = 1");
    s.bind(workflow_id);
    if (!s.step()) return;  // deactivated or deleted while the fire was due
    auto wf = parse_workflow(s.text(0));
    if (const auto* n = find_node(wf, trigger_id); n && is_polled(n->type)) {
      queue_poll(workflow_id, trigger_id);
      return;
    }
    Item tick;
    tick.json = {{"timestamp", now_iso()}};
    ExecutionRequest req{
        .info = {.id = "", .workflow_id = workflow_id, .mode = "cron", .workflow_name = ""},
        .start = trigger_id,
        .trigger_items = Items{std::move(tick)},
        .pinned = {},
        .respond = {}};
    if (!queue_.submit(Workflow{wf}, req)) {
      log::warn("cron {} MISSED: execution queue is full", workflow_id);
      if (alerts_) alerts_->missed(workflow_id, &wf, "the execution queue is full");
    }
  } catch (const std::exception& e) {
    log::warn("cron {} MISSED: {}", workflow_id, e.what());
    if (alerts_) alerts_->missed(workflow_id, nullptr, e.what());
  }
}

void Api::queue_poll(const std::string& workflow_id, const std::string& trigger_id) {
  {
    std::lock_guard l{poll_mu_};
    if (std::ranges::find(polls_, std::pair{workflow_id, trigger_id}) == polls_.end())
      polls_.emplace_back(workflow_id, trigger_id);
  }
  poll_cv_.notify_one();
}

void Api::poll_now(const std::string& workflow_id, const Workflow& wf) {
  for (const auto& n : wf.nodes)
    if (is_polled(n.type) && !n.disabled) queue_poll(workflow_id, n.id);
}

void Api::poll_loop(std::stop_token stop) {
  while (true) {
    std::pair<std::string, std::string> job;
    {
      std::unique_lock l{poll_mu_};
      if (!poll_cv_.wait(l, stop, [&] { return !polls_.empty(); })) return;
      job = polls_.front();
    }
    poll(job.first, job.second);
    std::lock_guard l{poll_mu_};
    polls_.pop_front();
  }
}

void Api::poll(const std::string& workflow_id, const std::string& trigger_id) {
  try {
    const auto key = "poll:" + workflow_id + ":" + trigger_id;
    std::string definition, cursor;
    {
      auto r = db_.read();
      auto s = r->query("SELECT definition_json FROM workflows WHERE id = ? AND active = 1");
      s.bind(workflow_id);
      if (!s.step()) return;
      definition = s.text(0);
      auto c = r->query("SELECT value FROM settings WHERE key = ?");
      c.bind(key);
      if (c.step()) cursor = c.text(0);
    }
    auto wf = parse_workflow(definition);
    const auto* n = find_node(wf, trigger_id);
    if (!n) return;
    auto ctx = service_ctx(*n);
    auto [items, next] = n->type == "fileTrigger" ? file_poll(n->parameters, cursor)
                         : n->type == "imapTrigger"
                             ? imap_poll(n->parameters, cursor, ctx, poller_.get_stop_token())
                         : n->type == "rssTrigger"
                             ? rss_poll(n->parameters, cursor, poller_.get_stop_token())
                             : gmail_poll(n->parameters, cursor, ctx, poller_.get_stop_token());
    if (!items.empty()) {
      ExecutionRequest req{
          .info = {.id = "", .workflow_id = workflow_id, .mode = "cron", .workflow_name = ""},
          .start = trigger_id,
          .trigger_items = std::move(items),
          .pinned = {},
          .respond = {}};
      // ponytail: a full queue drops these messages; the cursor still moves on.
      if (!queue_.submit(Workflow{wf}, req)) {
        log::warn("poll {} MISSED: execution queue is full", workflow_id);
        if (alerts_) alerts_->missed(workflow_id, &wf, "the execution queue is full");
      }
    }
    writer_
        .submit([&](storage::Connection& w) {
          w.query(
               "INSERT INTO settings(key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET "
               "value = excluded.value")
              .bind(key, next)
              .run();
        })
        .get();
  } catch (const std::exception& e) {
    log::warn("poll {} failed: {}", workflow_id, e.what());
  }
}

NodeContext Api::service_ctx(const Node& n) {
  return {.node = n,
          .inputs = {},
          .parameters = n.parameters,
          .execution = {},
          .upstream = {},
          .log = {},
          .emit = {},
          .respond = {},
          .credential =
              [this](const std::string& id, std::string_view rejected) {
                if (!oauth_) throw std::runtime_error("the credential vault is not available");
                return oauth_->credential(id, rejected);
              },
          .run_workflow = {},
          .workflow = {},
          .tables = {}};
}

std::function<std::string(const std::string&)> Api::secrets(const std::string& workflow_id) const {
  if (!key_) return {};
  return [this, workflow_id](const std::string& node_id) {
    const auto& dek = key_->dek();
    return hmac_sha256_hex({reinterpret_cast<const char*>(dek.data()), dek.size()},
                           "webhook:" + workflow_id + ":" + node_id);
  };
}

void Api::remote_hook(bool on, const std::string& workflow_id, const Node& n) {
  const char* base = std::getenv("SUTRA_PUBLIC_URL");
  if (!base || !*base)
    throw std::runtime_error("set SUTRA_PUBLIC_URL to the address the service can reach sutra at");
  std::string url = base;
  while (url.ends_with('/')) url.pop_back();
  url += "/webhook/" + workflow_id + (n.type == "githubTrigger" ? "/github/" : "/telegram/") + n.id;
  const auto secret = secrets(workflow_id);
  if (!secret) throw std::runtime_error("the credential vault is not available");
  auto ctx = service_ctx(n);
  (n.type == "githubTrigger" ? github_hook : telegram_hook)(on, n.parameters, url, secret(n.id),
                                                            ctx, {});
}

void Api::sync_remote(const std::string& workflow_id, const Workflow* before,
                      const Workflow* after) {
  const auto remote = [](const Workflow* wf) {
    std::vector<const Node*> out;
    if (wf)
      for (const auto& n : wf->nodes)
        if (is_remote(n.type) && !n.disabled) out.push_back(&n);
    return out;
  };
  const auto in = [](const std::vector<const Node*>& v, const Node* n) {
    return std::ranges::any_of(v, [&](const Node* m) {
      return m->id == n->id && m->type == n->type && m->parameters == n->parameters;
    });
  };
  const auto was = remote(before), now = remote(after);
  for (const auto* n : was)
    if (!in(now, n)) try {
        remote_hook(false, workflow_id, *n);
      } catch (const std::exception& e) {
        log::warn("workflow {}: removing the webhook of {} failed: {}", workflow_id, n->name,
                  e.what());
      }
  std::vector<const Node*> done;
  for (const auto* n : now) {
    if (in(was, n)) continue;
    try {
      remote_hook(true, workflow_id, *n);
      done.push_back(n);
    } catch (const std::exception& e) {
      for (const auto* d : done) try {
          remote_hook(false, workflow_id, *d);
        } catch (const std::exception&) {
        }
      throw HttpError{502, "webhook_registration", "\"" + n->name + "\": " + e.what()};
    }
  }
}

ApiResponse Api::handle(std::string_view method, std::string_view target, std::string_view body,
                        const Caller& caller) {
  const auto q = target.find('?');
  const auto path = target.substr(0, q);
  const auto query = q == target.npos ? std::string_view{} : target.substr(q + 1);
  try {
    // Public: what the login and setup pages need before there is a session.
    if (method == "GET" && path == "/api/v1/auth/status")
      return reply({{"setupRequired", auth_ && !auth_->setup_code().empty()},
                    {"emailReset", auth_ && email_settings()["credentialId"] != ""}});
    if (method == "POST" && path == "/api/v1/auth/forgot") return forgot_password(body, caller);
    if (method == "POST" && path.starts_with("/api/v1/auth/") &&
        (path.ends_with("/login") || path.ends_with("/logout") || path.ends_with("/setup") ||
         path.ends_with("/reset"))) {
      if (!auth_) return no_content();
      const auto b = path.ends_with("/logout") ? json::object() : parse_body(body);
      const auto str = [&](const char* k) { return b.value(k, std::string{}); };
      Auth::Result a;
      try {
        a = path.ends_with("/login")    ? auth_->login(caller, str("username"), str("password"))
            : path.ends_with("/logout") ? auth_->logout(caller)
            : path.ends_with("/reset")
                ? auth_->reset(caller, str("token"), str("password"))
                : auth_->setup(caller, str("username"), str("email"), str("password"), str("code"));
      } catch (const std::invalid_argument& e) {
        throw HttpError{400, "invalid", e.what()};
      }
      if (a.status) return denied(a);
      auto r = no_content();
      r.set_cookie = a.set_cookie;
      return r;
    }
    std::string set_cookie;
    if (auth_) {
      auto a = auth_->check(caller, method != "GET" && method != "HEAD");
      if (a.status) return denied(a);
      set_cookie = std::move(a.set_cookie);
    }
    if (method == "PATCH" && path == "/api/v1/auth/me" && auth_) {
      const auto b = parse_body(body);
      const auto str = [&](const char* k) { return b.value(k, std::string{}); };
      Auth::Result a;
      try {
        a = auth_->update_account(caller, str("username"), str("email"), str("currentPassword"),
                                  str("newPassword"));
      } catch (const std::invalid_argument& e) {
        throw HttpError{400, "invalid", e.what()};
      }
      if (a.status) return denied(a);
      auto r = no_content();
      r.set_cookie = a.set_cookie.empty() ? std::move(set_cookie) : a.set_cookie;
      return r;
    }
    if (method == "GET" && path == "/api/v1/auth/me") {
      const auto [name, email] = auth_ ? auth_->me() : std::pair<std::string, std::string>{};
      auto r = reply({{"name", name}, {"email", email}});
      r.set_cookie = std::move(set_cookie);
      return r;
    }
    if (!path.starts_with(kPrefix)) throw not_found("route");
    auto r = route(method, path.substr(kPrefix.size()), query, body);
    r.set_cookie = std::move(set_cookie);
    return r;
  } catch (const HttpError& e) {
    return reply({{"error", {{"code", e.code}, {"message", e.what()}, {"details", e.details}}}},
                 e.status);
  } catch (const storage::Backpressure& e) {
    return reply({{"error", {{"code", "busy"}, {"message", e.what()}, {"details", nullptr}}}}, 503);
  } catch (const DataTableError& e) {
    const auto code = e.status == 404 ? "not_found" : e.status == 409 ? "conflict" : "bad_request";
    return reply({{"error", {{"code", code}, {"message", e.what()}, {"details", nullptr}}}},
                 e.status);
  } catch (const std::exception& e) {
    log::error("api {} {}: {}", method, path, e.what());
    return reply({{"error", {{"code", "internal"}, {"message", e.what()}, {"details", nullptr}}}},
                 500);
  }
}

std::span<const Api::Route> Api::routes() {
  // Paths as in docs/api/openapi.yaml; a {param} matches any one segment.
  static const Route table[] = {
      {"GET", "/node-types", &Api::get_node_types},
      {"POST", "/expressions/preview", &Api::preview_expression},
      {"GET", "/workflows", &Api::list_workflows},
      {"POST", "/workflows/validate", &Api::check_workflow},
      {"POST", "/workflows", &Api::create_workflow},
      {"GET", "/workflows/{id}", &Api::read_workflow},
      {"PUT", "/workflows/{id}", &Api::update_workflow},
      {"DELETE", "/workflows/{id}", &Api::delete_workflow},
      {"POST", "/workflows/{id}/activate", &Api::toggle_workflow},
      {"POST", "/workflows/{id}/deactivate", &Api::toggle_workflow},
      {"POST", "/workflows/{id}/webhook-test", &Api::listen_webhook_test},
      {"POST", "/workflows/{id}/run", &Api::run_workflow},
      {"GET", "/workflows/{id}/pins", &Api::list_pins},
      {"GET", "/workflows/{id}/versions", &Api::list_versions},
      {"GET", "/workflows/{id}/versions/{version}", &Api::read_version},
      {"POST", "/workflows/{id}/versions/{version}/restore", &Api::restore_version},
      {"PUT", "/workflows/{id}/pins/{nodeId}", &Api::put_pin},
      {"DELETE", "/workflows/{id}/pins/{nodeId}", &Api::delete_pin},
      {"GET", "/schedules", &Api::list_schedules},
      {"GET", "/stats", &Api::get_stats},
      {"GET", "/executions", &Api::list_executions},
      {"GET", "/executions/{id}", &Api::read_execution},
      {"GET", "/executions/{id}/nodes/{nodeId}", &Api::read_node_run},
      {"POST", "/executions/{id}/cancel", &Api::cancel_execution},
      {"POST", "/executions/{id}/retry", &Api::retry_execution},
      {"DELETE", "/executions/{id}", &Api::delete_execution},
      {"GET", "/credential-types", &Api::list_credential_types},
      {"GET", "/credentials", &Api::list_credentials},
      {"POST", "/credentials", &Api::create_credential},
      {"GET", "/credentials/{id}", &Api::read_credential},
      {"PUT", "/credentials/{id}", &Api::update_credential},
      {"DELETE", "/credentials/{id}", &Api::delete_credential},
      {"POST", "/credentials/{id}/test", &Api::test_credential},
      {"GET", "/credentials/{id}/mcp-tools", &Api::mcp_tools},
      {"GET", "/oauth2/auth-url", &Api::oauth2_auth_url},
      {"GET", "/settings/email", &Api::get_email_settings},
      {"PUT", "/settings/email", &Api::put_email_settings},
      {"POST", "/settings/email/test", &Api::test_email},
      {"GET", "/settings/alerts", &Api::get_alert_settings},
      {"PUT", "/settings/alerts", &Api::put_alert_settings},
      {"POST", "/settings/alerts/test", &Api::test_alert},
      {"GET", "/settings/mcp", &Api::get_mcp_settings},
      {"PUT", "/settings/mcp", &Api::put_mcp_settings},
      {"POST", "/settings/mcp/tokens", &Api::create_mcp_token},
      {"DELETE", "/settings/mcp/tokens/{id}", &Api::delete_mcp_token},
      {"GET", "/settings/assistant", &Api::get_assistant_settings},
      {"PUT", "/settings/assistant", &Api::put_assistant_settings},
      {"POST", "/assistant", &Api::ask_assistant},
      {"GET", "/data-tables", &Api::list_data_tables},
      {"POST", "/data-tables", &Api::create_data_table},
      {"GET", "/data-tables/{id}", &Api::read_data_table},
      {"PATCH", "/data-tables/{id}", &Api::update_data_table},
      {"DELETE", "/data-tables/{id}", &Api::delete_data_table},
      {"GET", "/data-tables/{id}/rows", &Api::list_data_rows},
      {"POST", "/data-tables/{id}/rows", &Api::create_data_rows},
      {"PATCH", "/data-tables/{id}/rows/{rowId}", &Api::update_data_row},
      {"DELETE", "/data-tables/{id}/rows/{rowId}", &Api::delete_data_row},
  };
  return table;
}

std::vector<std::string> Api::route_list() {
  std::vector<std::string> out{"GET /auth/status",  "POST /auth/setup", "POST /auth/login",
                               "POST /auth/logout", "GET /auth/me",     "PATCH /auth/me",
                               "POST /auth/forgot", "POST /auth/reset"};  // handled in handle()
  for (const auto& r : routes()) out.push_back(std::string{r.method} + " " + std::string{r.path});
  return out;
}

ApiResponse Api::route(std::string_view method, std::string_view path, std::string_view query,
                       std::string_view body) {
  Req rq{.seg = {}, .query = query, .body = body};  // "/workflows/42/run" -> {workflows, 42, run}
  for (std::size_t i = 1; i <= path.size();) {
    const auto j = std::min(path.find('/', i), path.size());
    rq.seg.push_back(url_decode(path.substr(i, j - i)));
    i = j + 1;
  }
  for (const auto& r : routes()) {
    if (r.method != method) continue;
    std::size_t n = 0;
    bool hit = true;
    for (std::size_t i = 1; hit && i <= r.path.size(); ++n) {
      const auto j = std::min(r.path.find('/', i), r.path.size());
      const auto p = r.path.substr(i, j - i);
      hit = n < rq.seg.size() && (p.starts_with('{') || p == rq.seg[n]);
      i = j + 1;
    }
    if (hit && n == rq.seg.size()) return (this->*r.fn)(rq);
  }
  throw not_found("route");
}

json Api::get_workflow(const std::string& id) {
  auto r = db_.read();
  auto s = r->query(std::string{kWorkflowSelect} + "WHERE id = ?");
  s.bind(id);
  if (!s.step()) throw not_found("workflow");
  return workflow_row(s, true);
}

std::string Api::start(const std::string& workflow_id, Workflow wf) {
  const auto trigger = std::ranges::find_if(wf.nodes, [](const Node& n) {
    const auto* t = builtin_node_type(n.type);
    return t && t->trigger;
  });
  std::map<std::string, Items> pinned;  // manual runs only: the executor ignores pins otherwise
  auto r = db_.read();
  auto s = r->query("SELECT node_id, data_zst FROM pinned_data WHERE workflow_id = ?");
  s.bind(workflow_id);
  while (s.step()) {
    auto& items = pinned[std::string{s.text(0)}];
    for (auto& j : json::parse(storage::decompress(s.blob(1))))
      items.push_back({.json = std::move(j["json"]), .binary = {}, .paired = {}});
  }
  ExecutionRequest req{
      .info = {.id = "", .workflow_id = workflow_id, .mode = "manual", .workflow_name = ""},
      .start = trigger->id,
      .trigger_items = Items{Item{}},
      .pinned = std::move(pinned),
      .respond = {}};
  if (!queue_.submit(std::move(wf), req))
    throw HttpError{429, "queue_full", "execution queue is full, retry later"};
  return req.info.id;
}

}  // namespace sutra::server
