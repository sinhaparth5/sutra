#include "scheduler/webhooks.hpp"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <string_view>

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

namespace {

std::vector<std::string> segments(const std::string& path) {
  std::vector<std::string> out;
  for (std::size_t i = 0; i < path.size();) {
    const auto j = std::min(path.find('/', i), path.size());
    if (j > i) out.push_back(path.substr(i, j - i));
    i = j + 1;
  }
  if (out.empty()) throw std::invalid_argument("path must not be empty");
  if (std::ranges::find(out, ":") != out.end())
    throw std::invalid_argument("path parameter needs a name after ':'");
  return out;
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

  w.path = segments(string_param(p, "path", ""));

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

Webhook parse_form(const json& p) {
  static constexpr std::string_view kTypes[] = {"text",   "email",    "number", "textarea",
                                                "select", "checkbox", "date",   "file"};
  Webhook w;
  w.methods = {"GET", "POST"};
  w.path = segments(string_param(p, "path", ""));
  const auto mode = string_param(p, "responseMode", "onSubmit");
  if (mode != "onSubmit" && mode != "lastNode" && mode != "responseNode")
    throw std::invalid_argument("responseMode must be onSubmit, lastNode or responseNode");
  w.response_mode = mode == "onSubmit" ? "immediately" : mode;
  const auto fields = p.value("fields", json::array());
  if (!fields.is_array() || fields.empty())
    throw std::invalid_argument("fields must list at least one field");
  std::vector<std::string> keys;
  for (const auto& f : fields) {
    if (!f.is_object()) throw std::invalid_argument("each field must be an object");
    const auto label = string_param(f, "label", "");
    if (label.empty()) throw std::invalid_argument("each field needs a label");
    const auto type = string_param(f, "type", "text");
    if (std::ranges::find(kTypes, type) == std::end(kTypes))
      throw std::invalid_argument("field \"" + label + "\": unknown type \"" + type + "\"");
    if (type == "select" &&
        (!f.contains("options") || !f["options"].is_array() || f["options"].empty() ||
         !std::ranges::all_of(f["options"], &json::is_string)))
      throw std::invalid_argument("field \"" + label + "\": a select needs a list of options");
    auto key = string_param(f, "name", label);
    if (std::ranges::find(keys, key) != keys.end())
      throw std::invalid_argument("two fields are named \"" + key + "\"");
    keys.push_back(std::move(key));
  }
  if (p.contains("basicAuth")) {
    const auto& a = p["basicAuth"];
    if (!a.is_object() || string_param(a, "user", "").empty() ||
        string_param(a, "password", "").empty())
      throw std::invalid_argument("basicAuth needs user and password");
  }
  if (string_param(p, "respondWith", "message") == "redirect" &&
      !string_param(p, "redirectUrl", "").starts_with("http"))
    throw std::invalid_argument("redirectUrl must be an http(s) URL");
  w.page = "form";
  w.form = p;
  return w;
}

Webhook parse_chat(const json& p) {
  Webhook w;
  w.methods = {"GET", "POST"};
  w.path = segments(string_param(p, "path", ""));
  w.response_mode = "responseNode";
  if (p.contains("basicAuth")) {
    const auto& a = p["basicAuth"];
    if (!a.is_object() || string_param(a, "user", "").empty() ||
        string_param(a, "password", "").empty())
      throw std::invalid_argument("basicAuth needs user and password");
  }
  // Goes into the page's Content-Security-Policy: whole origins only, nothing that could end it.
  for (const auto o : string_param(p, "allowedOrigins", "") | std::views::split(' '))
    if (const std::string_view v{o}; !v.empty() && v != "*" &&
                                     (!(v.starts_with("https://") || v.starts_with("http://")) ||
                                      v.find_first_of(";,'\"\\\r\n\t") != v.npos))
      throw std::invalid_argument("allowedOrigins: \"" + std::string{v} +
                                  "\" is not an origin like https://example.com");
  w.page = "chat";
  w.form = p;
  return w;
}

bool webhooks_clash(const Webhook& a, const Webhook& b) {
  if (a.page != b.page) return false;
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
  std::lock_guard lock{mu_};
  auto& m = flows_[test];
  if (flow)
    m.insert_or_assign(workflow_id, std::move(flow));
  else
    m.erase(workflow_id);
}

std::optional<WebhookRouter::Match> WebhookRouter::find(bool test, std::string_view workflow_id,
                                                        std::string_view method,
                                                        const std::vector<std::string>& path,
                                                        std::string_view page) const {
  std::shared_ptr<const Flow> flow;
  {
    std::lock_guard lock{mu_};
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
    if (w.page != page || w.path.size() != path.size() ||
        std::ranges::find(w.methods, method) == w.methods.end())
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
