// Webhook calls (/webhook, /webhook-test) and the 120 s test listener.
#include "server/api.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <format>
#include <memory>
#include <vector>

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include "api_internal.hpp"

namespace sutra::server {

using namespace detail;

std::string detail::hmac_sha256_hex(std::string_view key, std::string_view data) {
  unsigned char md[EVP_MAX_MD_SIZE];
  unsigned len = 0;
  HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
       reinterpret_cast<const unsigned char*>(data.data()), data.size(), md, &len);
  std::string out;
  for (unsigned i = 0; i < len; ++i) out += std::format("{:02x}", md[i]);
  return out;
}

using json = nlohmann::json;

json detail::url_form(std::string_view s) {
  json out = json::object();
  while (!s.empty()) {
    const auto amp = s.find('&');
    const auto kv = s.substr(0, amp);
    const auto eq = kv.find('=');
    if (!kv.empty())
      out[url_decode(kv.substr(0, eq))] = eq == kv.npos ? "" : url_decode(kv.substr(eq + 1));
    s = amp == s.npos ? "" : s.substr(amp + 1);
  }
  return out;
}

namespace {

WebhookReply webhook_error(unsigned status, std::string_view code, std::string_view message,
                           json details = nullptr) {
  return {
      .status = status,
      .content_type = "application/json",
      .headers = {},
      .body = json{{"error", {{"code", code}, {"message", message}, {"details", details}}}}.dump()};
}

// The reply when the execution ends without a respondToWebhook having answered: the first item
// of the node that finished last (responseMode lastNode, and the responseNode fallback).
// Execution errors stay in the execution log: the caller only learns its id.
WebhookReply result_reply(const ExecutionResult& r) {
  if (r.status != "SUCCESS")
    return webhook_error(500, "execution_failed", "workflow execution did not succeed",
                         {{"executionId", r.id}, {"status", r.status}});
  const NodeRun* pick = nullptr;
  for (const auto& [_, n] : r.nodes)
    if (n.status == "SUCCESS" && (!pick || n.finished > pick->finished)) pick = &n;
  json body = json::object();
  if (pick)
    for (const auto& [_, items] : pick->outputs)
      if (!items.empty()) {
        body = items.front().json;
        break;
      }
  return {.status = 200, .content_type = "application/json", .headers = {}, .body = body.dump()};
}

// {status, headers, body, contentType} from respond_to_webhook -> the HTTP reply.
WebhookReply response_reply(const json& j) {
  WebhookReply out{.status = j["status"].get<unsigned>(),
                   .content_type = j["contentType"].get<std::string>(),
                   .headers = {},
                   .body = j["body"].is_string() ? j["body"].get<std::string>() : j["body"].dump()};
  for (const auto& [k, v] : j["headers"].items())
    out.headers[k] = v.is_string() ? v.get<std::string>() : v.dump();
  return out;
}

}  // namespace

ApiResponse Api::listen_webhook_test(const Req& rq) {
  auto wf = parse_workflow(get_workflow(rq.seg[1])["definition"].dump());
  require_valid(wf);
  auto hooks = webhooks_of(wf);
  if (hooks.empty())
    throw HttpError{400, "no_webhook",
                    "workflow has no enabled webhookTrigger, formTrigger or chatTrigger"};
  constexpr auto kListen = std::chrono::seconds{120};
  json urls = json::array();
  for (const auto& [tid, h] : hooks) {
    std::string path = "/" + (h.page.empty() ? "webhook" : h.page) + "-test/" + rq.seg[1];
    for (const auto& p : h.path) path += "/" + p;
    urls.push_back({{"triggerId", tid}, {"methods", h.methods}, {"path", path}});
  }
  router_.set(true, rq.seg[1],
              std::make_shared<const WebhookRouter::Flow>(
                  WebhookRouter::Flow{.wf = std::make_shared<const Workflow>(std::move(wf)),
                                      .hooks = std::move(hooks),
                                      .expires = router_.now() + kListen}));
  const auto until =
      std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now() + kListen);
  return reply({{"expiresAt", iso(until)}, {"webhooks", std::move(urls)}});
}

bool Api::fire(const std::string& workflow_id, const WebhookRouter::Match& m, bool test, Item item,
               const WebhookDone& done, const std::function<WebhookReply(const std::string&)>& now,
               std::function<WebhookReply(const ExecutionResult&)> end) {
  const auto& [trigger_id, hook] = m.flow->hooks[m.hook];
  ExecutionRequest req{.info = {.id = "",
                                .workflow_id = workflow_id,
                                .mode = test ? "test" : "webhook",
                                .workflow_name = ""},
                       .start = trigger_id,
                       .trigger_items = Items{std::move(item)},
                       .pinned = {},
                       .respond = {}};
  const bool wait = hook.response_mode != "immediately";
  ExecutionQueue::Done on_end;
  if (wait) {
    // The first respondToWebhook answers at once and the execution runs on; the end of the
    // execution answers only if none did.
    auto answered = std::make_shared<std::atomic<bool>>(false);
    if (hook.response_mode == "responseNode")
      req.respond = [done, answered](const json& j) {
        if (answered->exchange(true)) return false;
        done(response_reply(j));
        return true;
      };
    on_end = [done, answered, end = std::move(end)](const ExecutionResult& r) {
      if (!answered->exchange(true)) done(end(r));
    };
  }
  if (!queue_.submit(*m.flow->wf, req, std::move(on_end))) return false;
  if (!wait) done(now(req.info.id));
  return true;
}

void Api::webhook(std::string_view method, std::string_view target, const json& headers,
                  std::string_view body, WebhookDone done, std::string_view ip) {
  try {
    const auto q = target.find('?');
    const auto path = target.substr(0, q);
    std::vector<std::string> seg;
    for (std::size_t i = 1; i <= path.size();) {
      const auto j = std::min(path.find('/', i), path.size());
      if (j > i) seg.push_back(url_decode(path.substr(i, j - i)));
      i = j + 1;
    }
    if (seg.size() == 1 && seg[0] == "mcp") return mcp(method, headers, body, done);
    if (!seg.empty() &&
        (seg[0] == "form" || seg[0] == "form-test" || seg[0] == "chat" || seg[0] == "chat-test")) {
      const bool test = seg[0].ends_with("-test");
      const std::string page = test ? seg[0].substr(0, seg[0].size() - 5) : seg[0];
      const auto m = seg.size() < 3 ? std::nullopt
                                    : router_.find(test, seg[1], method == "HEAD" ? "GET" : method,
                                                   {seg.begin() + 2, seg.end()}, page);
      if (!m)
        return done(
            {.status = 404,
             .content_type = "text/html; charset=utf-8",
             .headers = {},
             .body = "<!doctype html><title>Not found</title><p>No " + page + " here.</p>"});
      if (page == "chat")
        return chat(seg[1], *m, test, method, q == target.npos ? "" : target.substr(q + 1), headers,
                    body, ip, done);
      return form(seg[1], *m, test, method, headers, body, ip, done);
    }
    const auto m =
        seg.size() < 3 || (seg[0] != "webhook" && seg[0] != "webhook-test")
            ? std::nullopt
            : router_.find(seg[0] == "webhook-test", seg[1], method, {seg.begin() + 2, seg.end()});
    if (!m) return done(webhook_error(404, "not_found", "no webhook at this method and path"));
    const bool test = seg[0] == "webhook-test";
    const auto& [trigger_id, hook] = m->flow->hooks[m->hook];
    const auto header = [&](const std::string& name) {
      std::string n = name;
      std::ranges::transform(n, n.begin(), [](unsigned char c) { return std::tolower(c); });
      return headers.contains(n) ? headers[n].get<std::string>() : "";
    };
    if (!hook.auth_header.empty() && !same(header(hook.auth_header), hook.auth_value))
      return done(webhook_error(401, "unauthorized", "missing or wrong webhook secret"));
    if (!hook.hmac_header.empty()) {
      auto sig = header(hook.hmac_header);
      if (sig.starts_with("sha256=")) sig.erase(0, 7);
      std::ranges::transform(sig, sig.begin(), [](unsigned char c) { return std::tolower(c); });
      if (!same(sig, hmac_sha256_hex(hook.hmac_secret, body)))
        return done(webhook_error(401, "unauthorized", "bad webhook signature"));
    }
    if (const auto* n = find_node(*m->flow->wf, trigger_id);
        n && n->type == "githubTrigger" && header("x-github-event") == "ping")
      return done({.status = 200, .content_type = "application/json", .headers = {}, .body = "{}"});

    json parsed = std::string{body};
    const auto type = header("content-type");
    if (!hook.raw_body && type.find("json") != type.npos && !body.empty()) {
      parsed = json::parse(body, nullptr, false);
      if (parsed.is_discarded())
        return done(webhook_error(400, "invalid_json", "request body is not valid JSON"));
    } else if (!hook.raw_body && type.starts_with("application/x-www-form-urlencoded")) {
      parsed = url_form(body);
    }
    Item item;
    item.json = {{"headers", headers},
                 {"params", m->params},
                 {"query", url_form(q == target.npos ? "" : target.substr(q + 1))},
                 {"body", std::move(parsed)}};
    // ponytail: non-UTF-8 bytes (binary bodies) become U+FFFD; store them as BinaryRef when the
    // binary store lands.
    item.json = json::parse(item.json.dump(-1, ' ', false, json::error_handler_t::replace));

    if (!fire(
            seg[1], *m, test, std::move(item), done,
            [](const std::string& id) {
              return WebhookReply{.status = 200,
                                  .content_type = "application/json",
                                  .headers = {},
                                  .body = json{{"executionId", id}}.dump()};
            },
            result_reply))
      return done(webhook_error(503, "queue_full", "execution queue is full, retry later"));
  } catch (const storage::Backpressure& e) {
    done(webhook_error(503, "busy", e.what()));
  } catch (const std::exception& e) {
    log::error("webhook {}: {}", target, e.what());
    done(webhook_error(500, "internal", e.what()));
  }
}

}  // namespace sutra::server
