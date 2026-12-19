#include "server/http_server.hpp"

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include <algorithm>
#include <cctype>
#include <csignal>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "core/log.hpp"
#include "core/metrics.hpp"
#include "core/queue.hpp"
#include "server/api.hpp"
#include "server/assets.hpp"
#include "server/health.hpp"
#include "server/telemetry.hpp"

namespace sutra::server {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;
using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;

// Hashed build output dir; matches build.assetsDir in ui/vite.config.ts.
constexpr std::string_view kStaticPrefix = "/_sutra/";
// How long a webhook waits for its response (responseMode lastNode / responseNode) before 504;
// the execution itself runs on.
// ponytail: fixed; make it a webhookTrigger parameter if workflows legitimately run longer.
constexpr auto kWebhookWait = std::chrono::seconds{30};
constexpr auto kChatWait =
    std::chrono::seconds{120};  // chat and MCP: an agent's tool calls take a while

bool is_webhook(std::string_view path) {
  return path.starts_with("/webhook/") || path.starts_with("/webhook-test/") ||
         path.starts_with("/form/") || path.starts_with("/form-test/") ||
         path.starts_with("/chat/") || path.starts_with("/chat-test/") || path == "/mcp";
}

Response text(const Request& req, http::status status, std::string_view type, std::string body) {
  Response res{status, req.version()};
  res.set(http::field::server, "sutra");
  res.set(http::field::content_type, type);
  res.keep_alive(req.keep_alive());
  res.body() = std::move(body);
  return res;
}

bool accepts(const Request& req, std::string_view coding) {
  return req[http::field::accept_encoding].find(coding) != std::string_view::npos;
}

Response serve_asset(const Request& req, const Asset& a) {
  if (req[http::field::if_none_match] == a.etag) {
    Response res{http::status::not_modified, req.version()};
    res.set(http::field::etag, a.etag);
    res.keep_alive(req.keep_alive());
    return res;
  }

  Response res{http::status::ok, req.version()};
  res.set(http::field::server, "sutra");
  res.set(http::field::content_type, a.mime);
  res.set(http::field::etag, a.etag);
  res.set(http::field::vary, "Accept-Encoding");
  // Vite fingerprints everything under kStaticPrefix; everything else must revalidate.
  res.set(http::field::cache_control,
          a.path.starts_with(kStaticPrefix) ? "public, max-age=31536000, immutable" : "no-cache");
  res.keep_alive(req.keep_alive());
  // Browsers only advertise zstd over HTTPS, so plain-HTTP clients take the gzip path.
  if (accepts(req, "zstd")) {
    res.set(http::field::content_encoding, "zstd");
    res.body().assign(reinterpret_cast<const char*>(a.zst.data()), a.zst.size());
  } else if (accepts(req, "gzip")) {
    res.set(http::field::content_encoding, "gzip");
    res.body() = gzipped(a);
  } else {
    res.body() = raw_bytes(a);
  }
  return res;
}

// The views point into req, which must outlive the Caller.
Caller caller(const Request& req, const tcp::socket& socket, std::string_view proxy_header) {
  beast::error_code ec;
  const auto peer = socket.remote_endpoint(ec);
  return {.authorization = req[http::field::authorization],
          .cookie = req[http::field::cookie],
          .origin = req[http::field::origin],
          .host = req[http::field::host],
          .peer = ec ? "" : peer.address().to_string(),
          .forwarded_for = req["X-Forwarded-For"],
          .proxy_user =
              proxy_header.empty() ? std::string_view{} : std::string_view{req[proxy_header]}};
}

Response handle(const Request& req, const ServerOptions& opts, const tcp::socket& socket) {
  std::string_view path = req.target();
  path = path.substr(0, path.find('?'));

  if (path.starts_with("/api/")) {
    Api* api = opts.api;
    if (!api)
      return text(req, http::status::not_found, "application/json",
                  R"({"error":{"code":"not_found","message":"no API","details":null}})");
    auto r = api->handle(req.method_string(), req.target(), req.body(),
                         caller(req, socket, api->proxy_header()));
    auto res =
        text(req, static_cast<http::status>(r.status), "application/json", std::move(r.body));
    if (r.status == 401) res.set(http::field::www_authenticate, "Bearer");
    if (r.status == 429 || r.status == 503)
      res.set(http::field::retry_after, r.retry_after ? std::to_string(r.retry_after) : "1");
    if (!r.set_cookie.empty()) res.set(http::field::set_cookie, r.set_cookie);
    return res;
  }

  if (req.method() != http::verb::get && req.method() != http::verb::head)
    return text(req, http::status::method_not_allowed, "text/plain", "method not allowed");
  if (path == "/oauth2/callback" && opts.api) {
    // ponytail: the token exchange blocks this io thread, like the API handlers.
    auto r = opts.api->oauth2_callback(req.target().substr(req.target().find('?') + 1));
    return text(req, static_cast<http::status>(r.status), r.content_type, std::move(r.body));
  }
  if (path == "/healthz") return text(req, http::status::ok, "text/plain", "ok");
  if (path == "/readyz" || path == "/metrics") {
    const Probes probes{.writer = opts.writer,
                        .db = opts.db,
                        .queue = opts.queue,
                        .scheduler_heartbeat = opts.api
                                                   ? std::optional{opts.api->scheduler_heartbeat()}
                                                   : std::nullopt};
    if (path == "/metrics")
      return text(req, http::status::ok, "text/plain; version=0.0.4; charset=utf-8",
                  metrics_text(probes));
    const auto r = readiness(probes);
    const bool ready = r["ready"];
    auto res = text(req, ready ? http::status::ok : http::status::service_unavailable,
                    "application/json", r.dump());
    if (!ready) res.set(http::field::retry_after, "1");
    return res;
  }
  if (path.starts_with("/webhook")) {  // no API, or not a /webhook/<id>/<path> shape
    metrics().webhook(404);
    return text(
        req, http::status::not_found, "application/json",
        R"({"error":{"code":"not_found","message":"no webhook at this method and path","details":null}})");
  }

  if (path == "/") path = "/index.html";
  const Asset* a = find_asset(path);
  if (!a && !path.starts_with(kStaticPrefix)) a = find_asset("/index.html");  // SPA fallback
  if (!a) return text(req, http::status::not_found, "text/plain", "not found");
  return serve_asset(req, *a);
}

// /api/v1/ws: telemetry frames out, subscribe/unsubscribe messages in. Frames wait in a bounded
// queue; when it is full they are dropped and a RESYNC frame follows once it drains, so a slow
// client never blocks the executor threads that publish.
class WsSession : public std::enable_shared_from_this<WsSession> {
 public:
  static constexpr std::size_t kMaxQueued = 256;
  static constexpr auto kHeartbeat = std::chrono::seconds{20};

  WsSession(beast::tcp_stream stream, Telemetry& hub) : ws_(std::move(stream)), hub_(hub) {}

  void start(Request req) {
    beast::get_lowest_layer(ws_).expires_never();
    websocket::stream_base::timeout t{};
    t.handshake_timeout = std::chrono::seconds{30};
    t.idle_timeout = 2 * kHeartbeat;  // a ping after 20 s of silence; closed if no pong by 40 s
    t.keep_alive_pings = true;
    ws_.set_option(t);
    ws_.async_accept(req, [self = shared_from_this()](beast::error_code ec) {
      if (ec) return;
      self->sub_->send = [w = self->weak_from_this()](Telemetry::Frame f) {
        if (auto s = w.lock()) s->push(std::move(f));
      };
      self->hub_.add(self->sub_);
      self->heartbeat();
      self->read();
    });
  }

 private:
  // Any thread.
  void push(Telemetry::Frame f) {
    std::lock_guard lock{mu_};
    if (queue_.size() >= kMaxQueued) {
      resync_ = true;
      return;
    }
    queue_.push_back(std::move(f));
    if (writing_) return;
    writing_ = true;
    asio::post(ws_.get_executor(), [self = shared_from_this()] { self->write_next(); });
  }

  void write_next() {
    Telemetry::Frame f;
    {
      std::lock_guard lock{mu_};
      if (!queue_.empty()) {
        f = std::move(queue_.front());
        queue_.pop_front();
      } else if (resync_) {
        resync_ = false;
        f = Telemetry::frame("RESYNC");
      } else {
        writing_ = false;
        return;
      }
    }
    ws_.text(true);
    ws_.async_write(
        asio::buffer(*f), [self = shared_from_this(), f](beast::error_code ec, std::size_t) {
          if (!ec)
            self->write_next();  // on error writing_ stays set: the read side ends the session
        });
  }

  void heartbeat() {  // at once, then every 20 s: the UI's clock follows serverTime
    push(Telemetry::frame("HEARTBEAT"));
    timer_.expires_after(kHeartbeat);
    timer_.async_wait([self = shared_from_this()](beast::error_code ec) {
      if (!ec) self->heartbeat();
    });
  }

  void read() {
    ws_.async_read(buf_, [self = shared_from_this()](beast::error_code ec, std::size_t) {
      if (ec) {
        self->timer_.cancel();  // lets the session go
        return;
      }
      const auto err = self->sub_->apply(beast::buffers_to_string(self->buf_.data()));
      self->buf_.clear();
      self->push(err.empty() ? Telemetry::frame("ACK")
                             : Telemetry::frame("ERROR", {{"message", err}}));
      self->read();
    });
  }

  websocket::stream<beast::tcp_stream> ws_;
  Telemetry& hub_;
  std::shared_ptr<Telemetry::Subscriber> sub_ = std::make_shared<Telemetry::Subscriber>();
  asio::steady_timer timer_{ws_.get_executor()};
  beast::flat_buffer buf_;
  std::mutex mu_;
  std::deque<Telemetry::Frame> queue_;
  bool writing_ = false, resync_ = false;
};

// Scripts without header support can pass an API token as ?token= (browsers send the cookie).
std::string ws_authorization(const Request& req) {
  std::string auth{req[http::field::authorization]};
  std::string_view t = req.target();
  if (!auth.empty() || t.find('?') == t.npos) return auth;
  t.remove_prefix(t.find('?') + 1);
  while (!t.empty()) {
    const auto amp = t.find('&');
    const auto kv = t.substr(0, amp);
    if (kv.starts_with("token=")) return "Bearer " + std::string{kv.substr(6)};
    if (amp == t.npos) break;
    t.remove_prefix(amp + 1);
  }
  return auth;
}

class Session : public std::enable_shared_from_this<Session> {
 public:
  Session(tcp::socket socket, const ServerOptions& opts)
      : stream_(std::move(socket)), opts_(opts) {}

  void read() {
    parser_.emplace();
    parser_->body_limit(opts_.body_limit);
    stream_.expires_after(std::chrono::seconds(30));
    http::async_read(stream_, buf_, *parser_,
                     beast::bind_front_handler(&Session::on_read, shared_from_this()));
  }

 private:
  void on_read(beast::error_code ec, std::size_t) {
    if (ec == http::error::body_limit) {
      auto res = std::make_shared<Response>(text(
          parser_->get(), http::status::payload_too_large, "application/json",
          R"({"error":{"code":"payload_too_large","message":"request body too large","details":null}})"));
      res->keep_alive(false);  // the rest of the body is still on the wire
      res->prepare_payload();
      return http::async_write(
          stream_, *res,
          [self = shared_from_this(), res](beast::error_code, std::size_t) { self->close(); });
    }
    if (ec) return close();
    req_ = parser_->release();
    std::string_view path = req_.target();
    if (opts_.api && is_webhook(path.substr(0, path.find('?')))) return on_webhook();
    if (opts_.api && opts_.telemetry && path.substr(0, path.find('?')) == "/api/v1/ws" &&
        websocket::is_upgrade(req_)) {
      const auto bearer = ws_authorization(req_);
      auto c = caller(req_, stream_.socket(), opts_.api->proxy_header());
      c.authorization = bearer;
      if (const auto a = opts_.api->authorize(c); a.status) {
        auto res = text(req_, static_cast<http::status>(a.status), "application/json",
                        nlohmann::json{{"error",
                                        {{"code", a.status == 401 ? "unauthorized" : "forbidden"},
                                         {"message", a.message},
                                         {"details", nullptr}}}}
                            .dump());
        if (a.status == 401) res.set(http::field::www_authenticate, "Bearer");
        return send(std::make_shared<Response>(std::move(res)));
      }
      return std::make_shared<WsSession>(std::move(stream_), *opts_.telemetry)
          ->start(std::move(req_));
    }
    send(std::make_shared<Response>(handle(req_, opts_, stream_.socket())));
  }

  // The Api replies once, possibly from a runner thread: hop back onto this session's strand. A
  // pending timer keeps the session alive meanwhile, so the reply callback only holds a weak_ptr
  // and a session torn down with the io_context is never touched.
  // ponytail: a reply racing the io_context's destruction can still post into it; #41 drains the
  // queue before stopping the server.
  void on_webhook() {
    nlohmann::json headers = nlohmann::json::object();
    for (const auto& f : req_) {  // ponytail: a repeated header keeps its last value
      std::string name{f.name_string()};
      std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::tolower(c); });
      headers[name] = std::string{f.value()};
    }
    replied_ = false;
    const auto t = req_.target();
    wait_.expires_after(t.starts_with("/chat") || t.starts_with("/mcp") ? kChatWait : kWebhookWait);
    wait_.async_wait([self = shared_from_this()](beast::error_code ec) {
      if (!ec)
        self->reply_webhook(
            {.status = 504,
             .content_type = "application/json",
             .headers = {},
             .body =
                 R"({"error":{"code":"timeout","message":"workflow still running","details":null}})"});
    });
    opts_.api->webhook(
        req_.method_string(), req_.target(), headers, req_.body(),
        [weak = weak_from_this()](WebhookReply r) {
          if (auto self = weak.lock())
            asio::post(self->stream_.get_executor(),
                       [self, r = std::move(r)]() mutable { self->reply_webhook(std::move(r)); });
        },
        opts_.api->client_ip(caller(req_, stream_.socket(), opts_.api->proxy_header())));
  }

  void reply_webhook(WebhookReply r) {
    if (replied_) return;
    replied_ = true;
    wait_.cancel();
    metrics().webhook(r.status);
    auto res = std::make_shared<Response>(
        text(req_, static_cast<http::status>(r.status), r.content_type, std::move(r.body)));
    for (const auto& [k, v] : r.headers) res->set(k, v);
    if (r.status == 503) res->set(http::field::retry_after, "1");
    if (r.status == 504) res->keep_alive(false);  // the late reply must not answer a later request
    send(std::move(res));
  }

  void send(std::shared_ptr<Response> res) {
    res->prepare_payload();
    stream_.expires_after(std::chrono::seconds(30));  // the read's deadline may be long gone
    if (req_.method() == http::verb::head) {
      const auto len = res->body().size();
      res->body().clear();
      res->content_length(len);
    }
    http::async_write(stream_, *res,
                      [self = shared_from_this(), res](beast::error_code ec, std::size_t) {
                        if (ec || !res->keep_alive()) return self->close();
                        self->read();
                      });
  }

  void close() {
    beast::error_code ignored;
    stream_.socket().shutdown(tcp::socket::shutdown_send, ignored);
  }

  beast::tcp_stream stream_;
  asio::steady_timer wait_{stream_.get_executor()};
  bool replied_ = false;
  const ServerOptions& opts_;
  beast::flat_buffer buf_;
  std::optional<http::request_parser<http::string_body>> parser_;
  Request req_;
};

void accept(tcp::acceptor& acceptor, asio::io_context& ioc, const ServerOptions& opts) {
  acceptor.async_accept(asio::make_strand(ioc), [&](beast::error_code ec, tcp::socket socket) {
    if (!ec) std::make_shared<Session>(std::move(socket), opts)->read();
    if (acceptor.is_open()) accept(acceptor, ioc, opts);
  });
}

}  // namespace

int run_server(const ServerOptions& opts) {
  const unsigned threads =
      opts.threads ? opts.threads : std::max(1u, std::thread::hardware_concurrency());
  asio::io_context ioc{static_cast<int>(threads)};

  // On a strand: accept handlers and close() run on different pool threads otherwise.
  tcp::acceptor acceptor{asio::make_strand(ioc)};
  try {
    const tcp::endpoint ep{asio::ip::make_address(opts.host), opts.port};
    acceptor.open(ep.protocol());
    acceptor.set_option(asio::socket_base::reuse_address(true));
    acceptor.bind(ep);
    acceptor.listen();
  } catch (const std::exception& e) {
    log::error("cannot listen on {}:{}: {}", opts.host, opts.port, e.what());
    return 1;
  }
  accept(acceptor, ioc, opts);
  const auto port = acceptor.local_endpoint().port();

  std::stop_callback on_stop{opts.stop, [&] {
                               asio::post(acceptor.get_executor(), [&] {
                                 acceptor.close();
                                 ioc.stop();
                               });
                             }};
  asio::signal_set signals{ioc, SIGINT, SIGTERM};
  signals.async_wait([&](beast::error_code, int) {
    log::info("shutting down");
    asio::post(acceptor.get_executor(), [&] {
      acceptor.close();
      ioc.stop();
    });
  });

  log::info(
      "listening on http://{}:{} (cold start {:.1f} ms)", opts.host, port,
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - opts.started)
          .count());
  if (opts.on_listening) opts.on_listening(port);
  std::vector<std::jthread> pool;
  for (unsigned i = 1; i < threads; ++i) pool.emplace_back([&] { ioc.run(); });
  ioc.run();
  return 0;
}

}  // namespace sutra::server
