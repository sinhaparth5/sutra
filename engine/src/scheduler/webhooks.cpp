#include "scheduler/webhooks.hpp"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <stdexcept>

namespace sutra {

using json = nlohmann::json;

namespace {

std::string string_param(const json& p, const char* key, std::string fallback) {
  if (!p.contains(key)) return fallback;
  if (!p[key].is_string()) throw std::invalid_argument(std::string{key} + " must be a string");
  return p[key].get<std::string>();
}

std::pair<std::string, std::string> pair_param(const json& p, const char* key, const char* a,
                                               const char* b) {
  if (!p.contains(key)) return {};
  if (!p[key].is_object()) throw std::invalid_argument(std::string{key} + " must be an object");
  auto first = string_param(p[key], a, ""), second = string_param(p[key], b, "");
  if (first.empty() || second.empty())
    throw std::invalid_argument(std::string{key} + " needs " + a + " and " + b);
  return {std::move(first), std::move(second)};
}

}  // namespace

Webhook parse_webhook(const json& p) {
  Webhook w;
  auto methods = p.value("method", json("POST"));
  if (methods.is_string()) methods = json::array({methods});
  if (!methods.is_array() || methods.empty())
    throw std::invalid_argument("method must be a method name or a list of them");
  for (const auto& m : methods) {
    if (!m.is_string()) throw std::invalid_argument("method must be a method name");
    auto s = m.get<std::string>();
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return std::toupper(c); });
    static constexpr std::string_view kMethods[] = {"GET",    "POST", "PUT",    "PATCH",
                                                    "DELETE", "HEAD", "OPTIONS"};
    if (std::ranges::find(kMethods, s) == std::end(kMethods))
      throw std::invalid_argument("unsupported method \"" + s + "\"");
    w.methods.push_back(std::move(s));
  }

  const auto path = string_param(p, "path", "");
  for (std::size_t i = 0; i < path.size();) {
    const auto j = std::min(path.find('/', i), path.size());
    if (j > i) w.path.push_back(path.substr(i, j - i));
    i = j + 1;
  }
  if (w.path.empty()) throw std::invalid_argument("path must not be empty");
  if (std::ranges::find(w.path, ":") != w.path.end())
    throw std::invalid_argument("path parameter needs a name after ':'");

  w.response_mode = string_param(p, "responseMode", "immediately");
  if (w.response_mode != "immediately" && w.response_mode != "lastNode" &&
      w.response_mode != "responseNode")
    throw std::invalid_argument("responseMode must be immediately, lastNode or responseNode");
  if (p.contains("rawBody") && !p["rawBody"].is_boolean())
    throw std::invalid_argument("rawBody must be a boolean");
  w.raw_body = p.value("rawBody", false);
  std::tie(w.auth_header, w.auth_value) = pair_param(p, "headerAuth", "name", "value");
  std::tie(w.hmac_header, w.hmac_secret) = pair_param(p, "hmac", "header", "secret");
  return w;
}

bool webhooks_clash(const Webhook& a, const Webhook& b) {
  const auto shape = [](const Webhook& w) {
    auto s = w.path;
    for (auto& seg : s)
      if (seg.starts_with(':')) seg = ":";
    return s;
  };
  return shape(a) == shape(b) && std::ranges::any_of(a.methods, [&](const std::string& m) {
           return std::ranges::find(b.methods, m) != b.methods.end();
         });
}

WebhookRouter::WebhookRouter(Clock now)
    : now_(now ? std::move(now) : [] { return std::chrono::steady_clock::now(); }) {}

void WebhookRouter::set(bool test, const std::string& workflow_id,
                        std::shared_ptr<const Flow> flow) {
  std::unique_lock lock{mu_};
  auto& m = flows_[test];
  if (flow)
    m.insert_or_assign(workflow_id, std::move(flow));
  else
    m.erase(workflow_id);
}

std::optional<WebhookRouter::Match> WebhookRouter::find(
    bool test, std::string_view workflow_id, std::string_view method,
    const std::vector<std::string>& path) const {
  std::shared_ptr<const Flow> flow;
  {
    std::shared_lock lock{mu_};
    const auto& m = flows_[test];
    const auto it = m.find(workflow_id);
    if (it == m.end()) return std::nullopt;
    flow = it->second;
  }
  if (now_() >= flow->expires) return std::nullopt;

  std::optional<Match> best;
  std::size_t best_static = 0;
  for (std::size_t i = 0; i < flow->hooks.size(); ++i) {
    const auto& w = flow->hooks[i].second;
    if (w.path.size() != path.size() || std::ranges::find(w.methods, method) == w.methods.end())
      continue;
    json params = json::object();
    std::size_t statics = 0;
    bool ok = true;
    for (std::size_t s = 0; ok && s < path.size(); ++s) {
      if (w.path[s].starts_with(':'))
        params[w.path[s].substr(1)] = path[s];
      else if (w.path[s] == path[s])
        ++statics;
      else
        ok = false;
    }
    if (ok && (!best || statics > best_static)) {
      best = Match{.flow = flow, .hook = i, .params = std::move(params)};
      best_static = statics;
    }
  }
  return best;
}

}  // namespace sutra
