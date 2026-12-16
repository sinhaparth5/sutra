#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast.hpp>

namespace sutra::test {

// HTTP/1.1 mock on 127.0.0.1: one connection at a time, one request per connection. `handle`
// fills the response (200, empty body by default); every request is kept in `requests`.
struct MockServer {
  using Request = boost::beast::http::request<boost::beast::http::string_body>;
  using Response = boost::beast::http::response<boost::beast::http::string_body>;

  explicit MockServer(std::function<void(const Request&, Response&)> handle)
      : handle_(std::move(handle)) {}
  ~MockServer() {
    stopping_ = true;
    boost::system::error_code ec;
    boost::asio::ip::tcp::socket poke{io_};
    poke.connect(acceptor_.local_endpoint(), ec);  // wakes accept()
  }

  std::string url(const std::string& path = "") const {
    return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + path;
  }
  std::vector<Request> seen() {
    const std::scoped_lock lock{mu_};
    return requests_;
  }

 private:
  void loop() {
    namespace http = boost::beast::http;
    for (;;) {
      boost::asio::ip::tcp::socket s{io_};
      boost::system::error_code ec;
      acceptor_.accept(s, ec);
      if (ec || stopping_) return;
      boost::beast::flat_buffer buf;
      Request req;
      http::read(s, buf, req, ec);
      if (ec) continue;
      {
        const std::scoped_lock lock{mu_};
        requests_.push_back(req);
      }
      Response res{http::status::ok, req.version()};
      res.set(http::field::content_type, "application/json");
      handle_(req, res);
      res.keep_alive(false);
      res.prepare_payload();
      http::write(s, res, ec);
      s.shutdown(boost::asio::ip::tcp::socket::shutdown_send, ec);
    }
  }

  std::function<void(const Request&, Response&)> handle_;
  std::mutex mu_;
  std::vector<Request> requests_;
  std::atomic<bool> stopping_{false};
  boost::asio::io_context io_;
  boost::asio::ip::tcp::acceptor acceptor_{io_, {boost::asio::ip::make_address("127.0.0.1"), 0}};
  std::jthread thread_{[this] { loop(); }};  // last: starts once everything above exists
};

}  // namespace sutra::test
