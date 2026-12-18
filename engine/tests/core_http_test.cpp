#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include "core/nodes.hpp"

using namespace sutra;
using namespace std::chrono_literals;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
namespace asio = boost::asio;
namespace http = boost::beast::http;
using tcp = asio::ip::tcp;

namespace {

// In-process HTTP/1.1 server, one thread per connection, one request per connection.
struct Server {
  asio::io_context io;
  tcp::acceptor acceptor{io, {asio::ip::make_address("127.0.0.1"), 0}};
  std::atomic<bool> stopping = false;
  std::mutex mu;
  std::map<std::string, int> hits;  // by path
  std::vector<std::jthread> conns;
  std::jthread loop{[this] { accept(); }};

  ~Server() {
    stopping = true;
    boost::system::error_code ec;
    tcp::socket poke{io};
    poke.connect(acceptor.local_endpoint(), ec);  // wakes accept()
    loop.join();
    conns.clear();
  }

  std::string url(const std::string& path) const {
    return "http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + path;
  }
  int hit(const std::string& path) {
    std::lock_guard lock{mu};
    return hits[path];
  }

  void accept() {
    for (;;) {
      tcp::socket s{io};
      boost::system::error_code ec;
      acceptor.accept(s, ec);
      if (stopping || ec) return;
      std::lock_guard lock{mu};
      conns.emplace_back([this](tcp::socket s) { serve(s); }, std::move(s));
    }
  }

  void serve(tcp::socket& s) {
    boost::system::error_code ec;
    boost::beast::flat_buffer buf;
    http::request<http::string_body> req;
    http::read(s, buf, req, ec);
    if (ec) return;
    const std::string target{req.target()};
    const auto path = target.substr(0, target.find('?'));
    int n;
    {
      std::lock_guard lock{mu};
      n = ++hits[path];
    }

    if (path == "/slow") {  // promises 10 MB, trickles 1 KB every 5 ms
      asio::write(
          s, asio::buffer(std::string_view{"HTTP/1.1 200 OK\r\nContent-Length: 10000000\r\n\r\n"}),
          ec);
      const std::string chunk(1024, 'x');
      while (!ec && !stopping) {
        asio::write(s, asio::buffer(chunk), ec);
        std::this_thread::sleep_for(5ms);
      }
      return;
    }

    http::response<http::string_body> res{http::status::ok, req.version()};
    res.set(http::field::content_type, "application/json");
    if (path == "/echo") {
      res.body() = json{{"method", std::string{req.method_string()}},
                        {"target", target},
                        {"body", req.body()},
                        {"contentType", std::string{req[http::field::content_type]}},
                        {"authorization", std::string{req[http::field::authorization]}},
                        {"x", std::string{req["X-Test"]}}}
                       .dump();
    } else if (path == "/flaky503") {
      if (n <= 2) res.result(http::status::service_unavailable);
      res.body() = json{{"hits", n}}.dump();
    } else if (path == "/always503") {
      res.result(http::status::service_unavailable);
    } else if (path == "/429") {
      if (n == 1) {
        res.result(http::status::too_many_requests);
        res.set(http::field::retry_after, "1");
      }
      res.body() = json{{"hits", n}}.dump();
    } else if (path == "/only-new") {
      if (req[http::field::authorization] != "Bearer new") res.result(http::status::unauthorized);
      res.body() = json{{"hits", n}}.dump();
    } else if (path == "/text") {
      res.set(http::field::content_type, "text/plain");
      res.body() = "hello";
    } else if (path == "/big") {
      res.body() = std::string(2000, 'x');
    } else {
      res.result(http::status::not_found);
      res.body() = "nope";
    }
    res.keep_alive(false);
    res.prepare_payload();
    http::write(s, res, ec);
    s.shutdown(tcp::socket::shutdown_send, ec);
  }
};

Outputs call(json params, Items in = {Item{}}, std::stop_token stop = {}, CredentialFn cred = {}) {
  Node node;
  NodeContext ctx{.node = node,
                  .inputs = {std::move(in)},
                  .parameters = std::move(params),
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = std::move(cred),
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  return http_request(ctx, stop);
}

json first(const Outputs& out) { return out.at("main").at(0).json; }

}  // namespace

TEST_CASE("http: JSON round-trip with query, headers and bearer auth") {
  Server srv;
  const auto r = first(call({{"method", "post"},
                             {"url", srv.url("/echo")},
                             {"query", {{"q", "a b&c"}, {"n", 1}}},
                             {"headers", {{"X-Test", "yes"}}},
                             {"auth", {{"type", "bearer"}, {"token", "t0k"}}},
                             {"bodyType", "json"},
                             {"body", {{"a", {1, 2}}}}}));
  CHECK(r["method"] == "POST");
  CHECK(r["target"] == "/echo?n=1&q=a+b%26c");  // object keys iterate sorted
  CHECK(json::parse(r["body"].get<std::string>()) == json{{"a", {1, 2}}});
  CHECK(r["contentType"] == "application/json");
  CHECK(r["authorization"] == "Bearer t0k");
  CHECK(r["x"] == "yes");
}

TEST_CASE("http: form-urlencoded, multipart and raw bodies") {
  Server srv;
  auto r = first(call({{"method", "POST"},
                       {"url", srv.url("/echo")},
                       {"bodyType", "form-urlencoded"},
                       {"body", {{"a", "1 2"}, {"b", "x&y"}}}}));
  CHECK(r["body"] == "a=1%202&b=x%26y");
  CHECK(r["contentType"] == "application/x-www-form-urlencoded");

  r = first(call({{"method", "POST"},
                  {"url", srv.url("/echo")},
                  {"bodyType", "multipart"},
                  {"body", {{"field", "value"}}}}));
  CHECK_THAT(r["contentType"].get<std::string>(), ContainsSubstring("multipart/form-data"));
  CHECK_THAT(r["body"].get<std::string>(), ContainsSubstring("name=\"field\""));

  r = first(call({{"method", "PUT"},
                  {"url", srv.url("/echo")},
                  {"bodyType", "raw"},
                  {"contentType", "text/csv"},
                  {"body", "a,b"}}));
  CHECK(r["method"] == "PUT");
  CHECK(r["body"] == "a,b");
  CHECK(r["contentType"] == "text/csv");
}

TEST_CASE("http: 429 honours Retry-After") {
  Server srv;
  const auto t0 = std::chrono::steady_clock::now();
  const auto r = first(call({{"url", srv.url("/429")}, {"maxTries", 2}, {"retryBaseMs", 1}}));
  CHECK(std::chrono::steady_clock::now() - t0 >= 900ms);
  CHECK(r["hits"] == 2);
}

TEST_CASE("http: 503 is retried with backoff; POST is not unless retryNonIdempotent") {
  Server srv;
  CHECK(first(call({{"url", srv.url("/flaky503")}, {"maxTries", 3}, {"retryBaseMs", 1}}))["hits"] ==
        3);

  const json post = {
      {"method", "POST"}, {"url", srv.url("/always503")}, {"maxTries", 3}, {"retryBaseMs", 1}};
  CHECK_THROWS_WITH(call(post), ContainsSubstring("HTTP 503"));
  CHECK(srv.hit("/always503") == 1);

  auto retried = post;
  retried["retryNonIdempotent"] = true;
  CHECK_THROWS(call(retried));
  CHECK(srv.hit("/always503") == 4);
}

TEST_CASE("http: cancel mid-download returns within 100 ms") {
  Server srv;
  std::stop_source stop;
  std::chrono::steady_clock::time_point stopped, returned;
  std::jthread t{[&] {
    CHECK_THROWS_WITH(call({{"url", srv.url("/slow")}}, {Item{}}, stop.get_token()),
                      ContainsSubstring("cancelled"));
    returned = std::chrono::steady_clock::now();
  }};
  while (srv.hit("/slow") == 0) std::this_thread::sleep_for(1ms);
  std::this_thread::sleep_for(100ms);
  stopped = std::chrono::steady_clock::now();
  stop.request_stop();
  t.join();
  CHECK(returned - stopped < 100ms);
}

TEST_CASE("http: response formats, size cap, errors, batch and per-item requests") {
  Server srv;
  CHECK(first(call({{"url", srv.url("/text")}, {"responseFormat", "text"}})) ==
        json{{"data", "hello"}});
  const auto full = first(
      call({{"url", srv.url("/text")}, {"responseFormat", "binary"}, {"fullResponse", true}}));
  CHECK(full["statusCode"] == 200);
  CHECK(full["headers"]["content-type"] == "text/plain");
  CHECK(full["body"]["data"] == "aGVsbG8=");

  CHECK_THROWS_WITH(call({{"url", srv.url("/big")}, {"maxResponseBytes", 100}}),
                    ContainsSubstring("maxResponseBytes"));
  CHECK_THROWS_WITH(call({{"url", srv.url("/text")}}), ContainsSubstring("not valid JSON"));
  CHECK_THROWS_WITH(call({{"url", srv.url("/missing")}}), ContainsSubstring("HTTP 404"));
  CHECK_THROWS_WITH(call({{"url", "file:///etc/passwd"}}), ContainsSubstring("nsupported"));

  Items in(3);
  for (int i = 0; i < 3; ++i) in[static_cast<std::size_t>(i)].json = {{"id", i}};
  const auto per_item =
      call({{"url", srv.url("/echo")}, {"query", {{"id", "{{ $json.id }}"}}}}, in);
  REQUIRE(per_item.at("main").size() == 3);
  CHECK(per_item.at("main")[2].json["target"] == "/echo?id=2");
  CHECK(per_item.at("main")[2].paired->item == 2);

  CHECK(call({{"url", srv.url("/echo")}, {"batch", true}}, in).at("main").size() == 1);
  CHECK(srv.hit("/echo") == 4);
}

TEST_CASE("http: an oauth2 token answered with 401 is refreshed once and retried") {
  Server srv;
  std::vector<std::string> rejected;
  const CredentialFn vault = [&](const std::string&, std::string_view r) {
    rejected.emplace_back(r);
    return json{{"type", "oauth2"}, {"data", {{"accessToken", r.empty() ? "old" : "new"}}}};
  };
  const json p{{"url", srv.url("/only-new")},
               {"auth", {{"type", "credential"}, {"credential", "c"}}}};
  CHECK(first(call(p, {Item{}}, {}, vault))["hits"] == 2);
  CHECK(rejected == std::vector<std::string>{"", "old"});
}
