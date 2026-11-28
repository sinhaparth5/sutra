#include "server/http_server.hpp"

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

#include "server/assets.hpp"

namespace sutra::server {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;
using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;

// Hashed build output dir; matches build.assetsDir in ui/vite.config.ts.
constexpr std::string_view kStaticPrefix = "/_sutra/";

Response text(const Request& req, http::status status, std::string_view type, std::string body) {
  Response res{status, req.version()};
  res.set(http::field::server, "sutra");
  res.set(http::field::content_type, type);
  res.keep_alive(req.keep_alive());
  res.body() = std::move(body);
  return res;
}

bool accepts_gzip(const Request& req) {
  return req[http::field::accept_encoding].find("gzip") != std::string_view::npos;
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
  if (accepts_gzip(req)) {
    res.set(http::field::content_encoding, "gzip");
    res.body().assign(reinterpret_cast<const char*>(a.gz.data()), a.gz.size());
  } else {
    res.body() = gunzip(a.gz).value_or("");
  }
  return res;
}

Response handle(const Request& req) {
  if (req.method() != http::verb::get && req.method() != http::verb::head)
    return text(req, http::status::method_not_allowed, "application/json",
                R"({"error":"method_not_allowed"})");

  std::string_view path = req.target();
  path = path.substr(0, path.find('?'));

  if (path == "/healthz") return text(req, http::status::ok, "text/plain", "ok");
  if (path.starts_with("/api/") || path.starts_with("/webhook"))
    return text(req, http::status::not_found, "application/json", R"({"error":"not_found"})");

  if (path == "/") path = "/index.html";
  const Asset* a = find_asset(path);
  if (!a && !path.starts_with(kStaticPrefix)) a = find_asset("/index.html");  // SPA fallback
  if (!a) return text(req, http::status::not_found, "text/plain", "not found");
  return serve_asset(req, *a);
}

class Session : public std::enable_shared_from_this<Session> {
 public:
  explicit Session(tcp::socket socket) : stream_(std::move(socket)) {}

  void read() {
    req_ = {};
    stream_.expires_after(std::chrono::seconds(30));
    http::async_read(stream_, buf_, req_,
                     beast::bind_front_handler(&Session::on_read, shared_from_this()));
  }

 private:
  void on_read(beast::error_code ec, std::size_t) {
    if (ec) return close();
    auto res = std::make_shared<Response>(handle(req_));
    res->prepare_payload();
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
  beast::flat_buffer buf_;
  Request req_;
};

void accept(tcp::acceptor& acceptor, asio::io_context& ioc) {
  acceptor.async_accept(asio::make_strand(ioc), [&](beast::error_code ec, tcp::socket socket) {
    if (!ec) std::make_shared<Session>(std::move(socket))->read();
    if (acceptor.is_open()) accept(acceptor, ioc);
  });
}

}  // namespace

int run_server(const ServerOptions& opts) {
  const unsigned threads =
      opts.threads ? opts.threads : std::max(1u, std::thread::hardware_concurrency());
  asio::io_context ioc{static_cast<int>(threads)};

  tcp::acceptor acceptor{ioc};
  try {
    const tcp::endpoint ep{asio::ip::make_address(opts.host), opts.port};
    acceptor.open(ep.protocol());
    acceptor.set_option(asio::socket_base::reuse_address(true));
    acceptor.bind(ep);
    acceptor.listen();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra: cannot listen on %s:%u: %s\n", opts.host.c_str(), opts.port,
                 e.what());
    return 1;
  }
  accept(acceptor, ioc);

  asio::signal_set signals{ioc, SIGINT, SIGTERM};
  signals.async_wait([&](beast::error_code, int) {
    std::fprintf(stderr, "\nsutra: shutting down\n");
    acceptor.close();
    ioc.stop();
  });

  std::fprintf(stderr, "sutra: listening on http://%s:%u\n", opts.host.c_str(), opts.port);
  std::vector<std::jthread> pool;
  for (unsigned i = 1; i < threads; ++i) pool.emplace_back([&] { ioc.run(); });
  ioc.run();
  return 0;
}

}  // namespace sutra::server
