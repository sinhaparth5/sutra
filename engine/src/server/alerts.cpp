#include "server/alerts.hpp"

#include <format>
#include <stdexcept>

#include "core/log.hpp"
#include "core/nodes.hpp"
#include "server/mail.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::server {

using nlohmann::json;

namespace {

constexpr std::size_t kMaxQueued = 100;  // beyond this, alerts are dropped (and logged)

json defaults() {
  return {{"enabled", false}, {"email", ""},           {"chatType", "slack"}, {"chatUrl", ""},
          {"webhookUrl", ""}, {"throttleMinutes", 10}, {"baseUrl", ""}};
}

// Same JSON kind; 10 parses as unsigned but is written as signed.
bool same_kind(const json& a, const json& b) {
  return a.type() == b.type() || (a.is_number_integer() && b.is_number_integer());
}

bool http_url(const std::string& u) {
  return u.starts_with("http://") || u.starts_with("https://");
}

}  // namespace

Alerts::Alerts(storage::Database& db, security::OAuth2* oauth)
    : db_(db), oauth_(oauth), thread_([this](std::stop_token st) { loop(st); }) {}

json Alerts::settings() {
  auto out = defaults();
  auto r = db_.read();
  auto s = r->query("SELECT value FROM settings WHERE key = 'alerts'");
  if (s.step())
    if (const auto v = json::parse(s.text(0), nullptr, false); v.is_object())
      for (const auto& [k, x] : v.items())
        if (out.contains(k) && same_kind(out[k], x)) out[k] = x;
  return out;
}

void Alerts::save(storage::Writer& writer, const json& body) {
  if (!body.is_object()) throw std::invalid_argument("the body must be an object");
  const auto d = defaults();
  json v = json::object();
  for (const auto& [k, def] : d.items()) {
    if (!body.contains(k) || !same_kind(body[k], def))
      throw std::invalid_argument(std::format("\"{}\" must be a {}", k, def.type_name()));
    v[k] = body[k];
  }
  const auto n = v["throttleMinutes"].get<std::int64_t>();
  if (n < 0 || n > 1440) throw std::invalid_argument("\"throttleMinutes\" must be 0 to 1440");
  const std::string type = v["chatType"], chat = v["chatUrl"], hook = v["webhookUrl"],
                    base = v["baseUrl"], email = v["email"];
  if (type != "slack" && type != "teams" && type != "discord")
    throw std::invalid_argument("\"chatType\" must be slack, teams or discord");
  for (const auto* u : {&chat, &hook, &base})
    if (!u->empty() && !http_url(*u))
      throw std::invalid_argument("URLs must start with http:// or https://");
  for (const auto& a : addresses(email))
    if (a.find('@') == std::string::npos || a.find_first_of(" \r\n") != std::string::npos)
      throw std::invalid_argument("\"" + a + "\" is not an email address");
  if (v["enabled"] == true && email.empty() && chat.empty() && hook.empty())
    throw std::invalid_argument("set at least one channel: email, chat or webhook");
  writer
      .submit([&](storage::Connection& w) {
        w.query(
             "INSERT INTO settings(key, value) VALUES ('alerts', ?) ON CONFLICT(key) DO UPDATE "
             "SET value = excluded.value")
            .bind(v.dump())
            .run();
      })
      .get();
}

void Alerts::finished(const Workflow& wf, const ExecutionInfo& info, const ExecutionResult& res) {
  if (res.status != "FAILED" || !wf.alerts) return;
  if (info.mode != "cron" && info.mode != "webhook" && info.mode != "error") return;
  std::string node;
  for (const auto& [id, n] : res.nodes)
    if (n.status == "FAILED")
      if (const auto* x = wf.node(id)) node = x->name;
  raise({.workflow_id = info.workflow_id,
         .workflow_name = wf.name,
         .execution_id = info.id,
         .status = "FAILED",
         .node = node,
         .error = res.error});
}

void Alerts::missed(const std::string& workflow_id, const Workflow* wf, const std::string& error) {
  if (wf && !wf->alerts) return;
  raise({.workflow_id = workflow_id,
         .workflow_name = wf ? wf->name : workflow_id,
         .execution_id = "",
         .status = "MISSED",
         .node = "",
         .error = error});
}

void Alerts::raise(Alert a) {
  auto cfg = settings();
  if (cfg["enabled"] != true) return;
  {
    std::lock_guard l{mu_};
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::minutes throttle{cfg["throttleMinutes"].get<std::int64_t>()};
    const auto [it, fresh] = last_.try_emplace(a.workflow_id, now);
    if (!fresh && now - it->second < throttle) return;
    it->second = now;
    if (q_.size() >= kMaxQueued) {
      log::warn("alert for workflow {} dropped: {} alerts are waiting", a.workflow_id, q_.size());
      return;
    }
    q_.emplace_back(std::move(cfg), std::move(a));
  }
  cv_.notify_one();
}

std::vector<std::string> Alerts::test() {
  return deliver(settings(), {.workflow_id = "test",
                              .workflow_name = "Test alert",
                              .execution_id = "",
                              .status = "FAILED",
                              .node = "Example node",
                              .error = "This is a test alert from sutra."});
}

std::vector<std::string> Alerts::deliver(const json& cfg, const Alert& a) {
  std::string base = cfg["baseUrl"], link;
  while (base.ends_with('/')) base.pop_back();
  if (!base.empty() && !a.execution_id.empty()) link = base + "/executions/" + a.execution_id;
  const auto subject = a.status == "MISSED"
                           ? std::format("sutra: workflow \"{}\" missed a run", a.workflow_name)
                           : std::format("sutra: workflow \"{}\" failed", a.workflow_name);
  auto text = subject + (a.node.empty() ? "" : " at node \"" + a.node + "\"") + "\n" + a.error;
  if (!link.empty()) text += "\n" + link;

  std::vector<std::string> errors;
  const auto post = [&](const char* channel, const std::string& url, json body) {
    try {
      http_fetch({{"method", "POST"},
                  {"url", url},
                  {"bodyType", "json"},
                  {"body", std::move(body)},
                  {"timeoutMs", 10'000}});
    } catch (const std::exception& e) {
      errors.push_back(std::string{channel} + ": " + e.what());
    }
  };
  if (const std::string to = cfg["email"]; !to.empty()) try {
      send_configured_mail(db_, oauth_, to, subject, text);
    } catch (const std::exception& e) {
      errors.push_back(std::string{"email: "} + e.what());
    }
  // ponytail: {text} is what Slack and the classic Teams connector take; Teams Workflows webhooks
  // want an Adaptive Card, add that shape if people ask for it.
  if (const std::string url = cfg["chatUrl"]; !url.empty())
    post(cfg["chatType"].get<std::string>().c_str(), url,
         cfg["chatType"] == "discord" ? json{{"content", text}} : json{{"text", text}});
  if (const std::string url = cfg["webhookUrl"]; !url.empty())
    post("webhook", url,
         {{"event", a.status == "MISSED" ? "execution.missed" : "execution.failed"},
          {"workflow", {{"id", a.workflow_id}, {"name", a.workflow_name}}},
          {"execution",
           {{"id", a.execution_id},
            {"status", a.status},
            {"node", a.node},
            {"error", a.error},
            {"url", link}}},
          {"text", text}});
  return errors;
}

void Alerts::loop(std::stop_token stop) {
  for (;;) {
    std::pair<json, Alert> job;
    {
      std::unique_lock l{mu_};
      if (!cv_.wait(l, stop, [&] { return !q_.empty(); })) return;
      job = std::move(q_.front());
      q_.pop_front();
    }
    for (const auto& e : deliver(job.first, job.second))
      log::warn("alert for workflow {} not sent: {}", job.second.workflow_id, e);
  }
}

}  // namespace sutra::server
