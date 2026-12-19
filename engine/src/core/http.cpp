#include <curl/curl.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <format>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;
using std::chrono::milliseconds;

// ponytail: process-wide, set once at startup (`--ca-file`) before any execution runs.
std::string g_ca_file;

constexpr std::int64_t kDefaultMaxBytes = 50 << 20;
constexpr milliseconds kMaxRetryAfter{60'000};

template <auto F>
struct Free {
  void operator()(auto* p) const { F(p); }
};
using Easy = std::unique_ptr<CURL, Free<curl_easy_cleanup>>;
using Multi = std::unique_ptr<CURLM, Free<curl_multi_cleanup>>;
using Url = std::unique_ptr<CURLU, Free<curl_url_cleanup>>;
using Headers = std::unique_ptr<curl_slist, Free<curl_slist_free_all>>;
using Mime = std::unique_ptr<curl_mime, Free<curl_mime_free>>;
using CurlStr = std::unique_ptr<char, Free<curl_free>>;

// One multi handle per worker thread: its connection cache gives keep-alive reuse across
// requests, and curl_multi_poll + curl_multi_wakeup give prompt cancellation.
CURLM* multi() {
  thread_local Multi m{curl_multi_init()};
  if (!m) throw std::runtime_error("curl_multi_init failed");
  return m.get();
}

struct Response {
  CURLcode code = CURLE_OK;
  long status = 0;
  json headers = json::object();  // lower-case name -> value of the final response
  std::string body;
  std::size_t cap = 0;
  bool too_big = false;
};

std::size_t on_body(char* p, std::size_t, std::size_t n, void* ud) {
  auto& r = *static_cast<Response*>(ud);
  if (r.body.size() + n > r.cap) {
    r.too_big = true;
    return 0;  // aborts with CURLE_WRITE_ERROR
  }
  r.body.append(p, n);
  return n;
}

std::string_view trim(std::string_view s) {
  const auto b = s.find_first_not_of(" \t\r\n");
  if (b == std::string_view::npos) return {};
  return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::size_t on_header(char* p, std::size_t, std::size_t n, void* ud) {
  auto& r = *static_cast<Response*>(ud);
  const std::string_view line{p, n};
  if (line.starts_with("HTTP/")) {
    r.headers = json::object();  // a new response: redirect hop or 100 Continue
  } else if (const auto c = line.find(':'); c != std::string_view::npos) {
    std::string name{trim(line.substr(0, c))};
    std::ranges::transform(name, name.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    const std::string value{trim(line.substr(c + 1))};
    auto& slot = r.headers[name];
    slot = slot.is_string() ? slot.get<std::string>() + ", " + value : value;
  }
  return n;
}

std::string text(const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); }

std::string escape(CURL* e, const std::string& s) {
  const CurlStr out{curl_easy_escape(e, s.data(), static_cast<int>(s.size()))};
  if (!out) throw std::runtime_error("curl_easy_escape failed");
  return out.get();
}

bool has_header(const json& headers, std::string_view name) {
  return std::ranges::any_of(headers.items(), [&](const auto& kv) {
    return std::ranges::equal(kv.key(), name, [](unsigned char a, unsigned char b) {
      return std::tolower(a) == std::tolower(b);
    });
  });
}

// Runs one transfer on this thread's multi handle; returns early when `stop` fires.
CURLcode transfer(CURL* e, std::stop_token stop) {
  CURLM* m = multi();
  if (curl_multi_add_handle(m, e) != CURLM_OK) throw std::runtime_error("curl_multi_add_handle");
  CURLcode code = CURLE_ABORTED_BY_CALLBACK;
  {
    std::stop_callback wake{stop, [m] { curl_multi_wakeup(m); }};
    int running = 1;
    while (running && !stop.stop_requested()) {
      if (curl_multi_perform(m, &running) != CURLM_OK) break;
      if (running) curl_multi_poll(m, nullptr, 0, 1000, nullptr);
    }
    int left = 0;
    while (const CURLMsg* msg = curl_multi_info_read(m, &left))
      if (msg->msg == CURLMSG_DONE && msg->easy_handle == e) code = msg->data.result;
  }
  curl_multi_remove_handle(m, e);
  return code;
}

// One HTTP request built from resolved parameters `p`.
Response send(const json& p, std::stop_token stop) {
  Response r;
  r.cap = static_cast<std::size_t>(
      std::max<std::int64_t>(0, p.value("maxResponseBytes", kDefaultMaxBytes)));
  const Easy easy{curl_easy_init()};
  if (!easy) throw std::runtime_error("curl_easy_init failed");
  CURL* e = easy.get();

  std::string method = p.value("method", "GET");
  std::ranges::transform(method, method.begin(),
                         [](unsigned char c) { return static_cast<char>(std::toupper(c)); });

  const auto url = p.value("url", "");
  const Url u{curl_url()};
  if (!u || curl_url_set(u.get(), CURLUPART_URL, url.c_str(), 0) != CURLUE_OK)
    throw std::runtime_error("invalid url \"" + url + "\"");
  for (const json obj = p.value("query", json::object()); const auto& [k, v] : obj.items()) {
    const auto kv = k + "=" + text(v);
    if (curl_url_set(u.get(), CURLUPART_QUERY, kv.c_str(), CURLU_APPENDQUERY | CURLU_URLENCODE) !=
        CURLUE_OK)
      throw std::runtime_error("bad query parameter \"" + k + "\"");
  }
  curl_easy_setopt(e, CURLOPT_CURLU, u.get());

  const auto user_headers = p.value("headers", json::object());
  Headers headers;
  const auto add_header = [&](const std::string& h) {
    curl_slist* next = curl_slist_append(headers.get(), h.c_str());
    if (!next) throw std::runtime_error("curl_slist_append failed");
    (void)headers.release();
    headers.reset(next);
  };
  for (const auto& [k, v] : user_headers.items()) add_header(k + ": " + text(v));

  std::string body;
  bool has_body = true;
  Mime mime;
  const auto content_type = [&](const std::string& t) {
    if (!has_header(user_headers, "content-type")) add_header("Content-Type: " + t);
  };
  const auto type = p.value("bodyType", "none");
  if (type == "none") {
    has_body = false;
  } else if (type == "json") {
    body = p.value("body", json{}).dump();
    content_type("application/json");
  } else if (type == "form-urlencoded") {
    for (const json obj = p.value("body", json::object()); const auto& [k, v] : obj.items())
      body += (body.empty() ? "" : "&") + escape(e, k) + "=" + escape(e, text(v));
    content_type("application/x-www-form-urlencoded");
  } else if (type == "multipart") {
    // ponytail: string fields only; file parts wait for binary item storage.
    mime.reset(curl_mime_init(e));
    for (const json obj = p.value("body", json::object()); const auto& [k, v] : obj.items()) {
      curl_mimepart* part = curl_mime_addpart(mime.get());
      const auto s = text(v);
      curl_mime_name(part, k.c_str());
      curl_mime_data(part, s.data(), s.size());
    }
    curl_easy_setopt(e, CURLOPT_MIMEPOST, mime.get());
    has_body = false;  // MIMEPOST carries it
  } else if (type == "raw" || type == "binary") {
    // binary: the body is base64, sent decoded
    body = text(p.value("body", json("")));
    if (type == "binary") body = unbase64(std::move(body));
    if (p.contains("contentType")) content_type(p.at("contentType").get<std::string>());
  } else {
    throw std::runtime_error(
        "bodyType must be none, json, form-urlencoded, multipart, raw or binary");
  }
  if (!has_body && type == "none" && (method == "POST" || method == "PUT" || method == "PATCH"))
    has_body = true;  // empty body, Content-Length: 0
  if (has_body) {
    curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    curl_easy_setopt(e, CURLOPT_POSTFIELDS, body.c_str());
  }
  if (method == "HEAD")
    curl_easy_setopt(e, CURLOPT_NOBODY, 1L);
  else
    curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, method.c_str());

  const auto auth = p.value("auth", json::object());
  const auto auth_type = auth.value("type", "none");
  if (auth_type == "basic") {
    const auto user = auth.value("user", ""), password = auth.value("password", "");
    curl_easy_setopt(e, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
    curl_easy_setopt(e, CURLOPT_USERNAME, user.c_str());
    curl_easy_setopt(e, CURLOPT_PASSWORD, password.c_str());
  } else if (auth_type == "bearer") {
    add_header("Authorization: Bearer " + auth.value("token", ""));
  } else if (auth_type == "aws") {  // SigV4, signed by curl (S3 also gets x-amz-content-sha256)
    const auto sigv4 =
        "aws:amz:" + auth.value("region", "us-east-1") + ":" + auth.value("service", "s3");
    const auto user = auth.value("accessKeyId", ""), password = auth.value("secretAccessKey", "");
    curl_easy_setopt(e, CURLOPT_AWS_SIGV4, sigv4.c_str());
    curl_easy_setopt(e, CURLOPT_USERNAME, user.c_str());
    curl_easy_setopt(e, CURLOPT_PASSWORD, password.c_str());
  } else if (auth_type != "none") {
    throw std::runtime_error("auth.type must be none, basic, bearer or aws");
  }
  curl_easy_setopt(e, CURLOPT_HTTPHEADER, headers.get());

  curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(e, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, p.value("followRedirects", true) ? 1L : 0L);
  curl_easy_setopt(e, CURLOPT_MAXREDIRS, 10L);
  curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, static_cast<long>(p.value("timeoutMs", 0)));
  curl_easy_setopt(e, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(r.cap));
  curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "");
  curl_easy_setopt(e, CURLOPT_USERAGENT, "sutra");
  curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
  if (!g_ca_file.empty()) curl_easy_setopt(e, CURLOPT_CAINFO, g_ca_file.c_str());
  curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(e, CURLOPT_WRITEDATA, &r);
  curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_header);
  curl_easy_setopt(e, CURLOPT_HEADERDATA, &r);

  r.code = transfer(e, stop);
  if (stop.stop_requested()) throw std::runtime_error("cancelled");
  curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &r.status);
  return r;
}

bool transient(const Response& r) {
  switch (r.code) {
    case CURLE_OK:
      return r.status == 429 || r.status >= 500;
    case CURLE_COULDNT_CONNECT:
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
      return true;
    default:
      return false;
  }
}

// Retry-After: delay-seconds or an HTTP-date.
std::optional<milliseconds> retry_after(const Response& r) {
  if (!r.headers.contains("retry-after")) return std::nullopt;
  const auto v = r.headers["retry-after"].get<std::string>();
  if (!v.empty() && std::ranges::all_of(v, [](unsigned char c) { return std::isdigit(c); }))
    return std::min(milliseconds{std::stoll(v.substr(0, 9)) * 1000}, kMaxRetryAfter);
  const std::time_t at = curl_getdate(v.c_str(), nullptr);
  if (at < 0) return std::nullopt;
  return std::clamp(milliseconds{(at - std::time(nullptr)) * 1000}, milliseconds{0},
                    kMaxRetryAfter);
}

// Sends with retries: connect errors, 429 and 5xx, exponential backoff with full jitter;
// 429/503 honour Retry-After. POST/PATCH retry only with retryNonIdempotent.
Response call(const json& p, std::stop_token stop) {
  const auto tries = std::max<std::int64_t>(1, p.value("maxTries", 1));
  const auto base = std::max<std::int64_t>(0, p.value("retryBaseMs", 1000));
  auto method = p.value("method", "GET");
  std::ranges::transform(method, method.begin(),
                         [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  const bool retryable =
      (method != "POST" && method != "PATCH") || p.value("retryNonIdempotent", false);
  thread_local std::mt19937_64 rng{std::random_device{}()};
  for (std::int64_t n = 1;; ++n) {
    Response r = send(p, stop);
    if (!retryable || n >= tries || !transient(r)) return r;
    const auto cap = std::min<std::int64_t>(base << std::min<std::int64_t>(n - 1, 20), 30'000);
    auto delay = milliseconds{std::uniform_int_distribution<std::int64_t>{0, cap}(rng)};
    if (r.status == 429 || r.status == 503) delay = retry_after(r).value_or(delay);
    if (interrupted(stop, delay)) throw std::runtime_error("cancelled");
  }
}

json result(const json& p, const Response& r) {
  if (r.too_big || r.code == CURLE_FILESIZE_EXCEEDED)
    throw std::runtime_error("response exceeds maxResponseBytes (" + std::to_string(r.cap) + ")");
  if (r.code != CURLE_OK) throw std::runtime_error(curl_easy_strerror(r.code));
  if (r.status >= 400)
    throw std::runtime_error("HTTP " + std::to_string(r.status) + ": " + r.body.substr(0, 200));

  const auto format = p.value("responseFormat", "json");
  json body;
  if (format == "json") {
    if (!r.body.empty()) {
      body = json::parse(r.body, nullptr, false);
      if (body.is_discarded()) throw std::runtime_error("response is not valid JSON");
    }
  } else if (format == "text") {
    body = r.body;
  } else if (format == "xml") {
    if (!r.body.empty()) body = xml_to_json(r.body);
  } else if (format == "binary") {
    // ponytail: base64 inline until items get binary storage.
    body = {{"data", base64(r.body)},
            {"mimeType", r.headers.value("content-type", "application/octet-stream")},
            {"size", r.body.size()}};
  } else {
    throw std::runtime_error("responseFormat must be json, text, xml or binary");
  }
  if (p.value("fullResponse", false))
    return {{"statusCode", r.status}, {"headers", r.headers}, {"body", std::move(body)}};
  return body.is_object() ? body : json{{"data", std::move(body)}};
}

// auth {type: credential, credential: id} -> the plain auth (or header) it stands for, in place.
// The secret lives only in this resolved copy of the parameters, never in items. Returns the
// access token of an oauth2 credential ("" for other types), so a 401 can reject it.
std::string apply_credential(json& p, NodeContext& ctx, std::string_view rejected) {
  auto& auth = p["auth"];
  if (!ctx.credential)
    throw std::runtime_error("credentials need the vault: run under sutra serve");
  const auto c = ctx.credential(auth.value("credential", ""), rejected);
  const auto& d = c["data"];
  const auto field = [&](const char* k) { return d.value(k, ""); };
  const auto type = c["type"].get<std::string>();
  if (type == "bearerToken" || type == "githubToken") {
    auth = {{"type", "bearer"}, {"token", field("token")}};
  } else if (type == "oauth2" ||
             type == "google") {  // ctx.credential refreshed it if it was about to expire
    auth = {{"type", "bearer"}, {"token", field("accessToken")}};
    return field("accessToken");
  } else if (type == "httpBasic") {
    auth = {{"type", "basic"}, {"user", field("user")}, {"password", field("password")}};
  } else if (type == "httpHeader") {
    p["headers"][field("name")] = field("value");
    auth = {{"type", "none"}};
  } else {
    throw std::runtime_error("credential type " + type + " cannot authenticate an HTTP request");
  }
  return "";
}

}  // namespace

std::string base64(std::string_view s) {
  std::string out(4 * ((s.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                  reinterpret_cast<const unsigned char*>(s.data()), static_cast<int>(s.size()));
  return out;
}

std::string unbase64(std::string s) {
  std::erase_if(s, [](char c) { return std::isspace(static_cast<unsigned char>(c)); });
  std::ranges::replace(s, '-', '+');  // base64url too
  std::ranges::replace(s, '_', '/');
  while (s.size() % 4) s += '=';
  std::string out(s.size() / 4 * 3, '\0');
  const int n =
      EVP_DecodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                      reinterpret_cast<const unsigned char*>(s.data()), static_cast<int>(s.size()));
  if (n < 0) throw std::runtime_error("data is not base64");
  out.resize(static_cast<std::size_t>(n) - (s.ends_with("==") ? 2 : s.ends_with('=') ? 1 : 0));
  return out;
}

void set_http_ca_file(std::string path) { g_ca_file = std::move(path); }
const std::string& http_ca_file() { return g_ca_file; }

json http_fetch(const json& params, std::stop_token stop) {
  return result(params, call(params, stop));
}

json http_send(json p, NodeContext& ctx, std::stop_token stop) {
  const json auth = p.value("auth", json::object());
  std::string token;
  if (auth.value("type", "") == "credential") token = apply_credential(p, ctx, "");
  Response res = call(p, stop);
  if (!token.empty() && res.code == CURLE_OK && res.status == 401) {
    p["auth"] = auth;  // revoked or expired early: one forced refresh, one retry
    apply_credential(p, ctx, token);
    res = call(p, stop);
  }
  return result(p, res);
}

Outputs http_request(NodeContext& ctx, std::stop_token stop) {
  Outputs out{{"main", {}}};
  const Items none;
  const Items& in = ctx.inputs.empty() ? none : ctx.inputs[0];
  expr::Resolver r{ctx, stop};
  const auto run = [&](const Item& item, std::size_t i) {
    Item o;
    o.json = http_send(r.resolve(ctx.parameters, item, i), ctx, stop);
    o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
    out["main"].push_back(std::move(o));
  };
  if (ctx.parameters.value("batch", false)) {
    run(in.empty() ? Item{} : in[0], 0);
  } else {
    for (std::size_t i = 0; i < in.size(); ++i) run(in[i], i);
  }
  return out;
}

Outputs bluesky_post(NodeContext& ctx, std::stop_token stop) {
  static const Items kOne{Item{}};
  const auto& in = ctx.inputs.empty() || ctx.inputs[0].empty() ? kOne : ctx.inputs[0];
  if (!ctx.credential)
    throw std::runtime_error("credentials need the vault: run under sutra serve");
  expr::Resolver r{ctx, stop};
  Outputs out{{"main", {}}};
  json session;  // ponytail: one session per run, with the first item's credential and server
  std::string xrpc;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    if (session.is_null()) {
      xrpc = p.value("baseUrl", "https://bsky.social") + "/xrpc/";
      const auto c = ctx.credential(p.value("credential", ""), "")["data"];
      session = http_fetch(
          {{"method", "POST"},
           {"url", xrpc + "com.atproto.server.createSession"},
           {"bodyType", "json"},
           {"body",
            {{"identifier", c.value("identifier", "")}, {"password", c.value("appPassword", "")}}}},
          stop);
    }
    // ponytail: plain text, so links and mentions are not clickable (no facets).
    json record = {
        {"$type", "app.bsky.feed.post"},
        {"text", p.value("text", "")},
        {"createdAt", std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(
                                                   std::chrono::system_clock::now()))}};
    if (p.contains("langs")) record["langs"] = p["langs"];
    Item o;
    o.json = http_fetch({{"method", "POST"},
                         {"url", xrpc + "com.atproto.repo.createRecord"},
                         {"auth", {{"type", "bearer"}, {"token", session.value("accessJwt", "")}}},
                         {"bodyType", "json"},
                         {"body",
                          {{"repo", session.value("did", "")},
                           {"collection", "app.bsky.feed.post"},
                           {"record", std::move(record)}}}},
                        stop);
    o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
    out["main"].push_back(std::move(o));
  }
  return out;
}

}  // namespace sutra
