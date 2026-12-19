// MQTT 3.1.1 (#100): the mqtt publish node and MqttHub, the connections behind mqttTrigger.
#include "core/mqtt.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <exception>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/ssl.hpp>

#include "core/log.hpp"
#include "core/nodes.hpp"
#include "core/uuid.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

namespace asio = boost::asio;
using asio::awaitable;
using asio::use_awaitable;
using asio::ip::tcp;
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using namespace asio::experimental::awaitable_operators;

constexpr std::size_t kMaxPacket = 16 << 20;  // a bigger packet from the broker ends the connection
constexpr std::uint16_t kKeepAlive = 60;      // seconds

struct Broker {
  std::string host, port, client_id, user, password;
  bool tls = false;
  std::string where() const { return host + ":" + port; }
};

Broker broker(const json& cred) {
  if (cred.value("type", "") != "mqtt") throw std::runtime_error("the credential is not mqtt");
  const json d = cred.value("data", json::object());
  Broker b{.host = "",
           .port = "",
           .client_id = d.value("clientId", ""),
           .user = d.value("user", ""),
           .password = d.value("password", ""),
           .tls = false};
  const auto url = d.value("url", "");
  std::string_view rest = url;
  if (rest.starts_with("mqtts://")) {
    b.tls = true;
    rest.remove_prefix(8);
  } else if (rest.starts_with("mqtt://")) {
    rest.remove_prefix(7);
  } else {
    throw std::runtime_error("the broker url must start with mqtt:// or mqtts://");
  }
  rest = rest.substr(0, rest.find('/'));
  const auto bracket = rest.starts_with('[') ? rest.find(']') : 0;  // [v6 address]:port
  const auto colon = rest.find(':', bracket == std::string_view::npos ? 0 : bracket);
  b.host = rest.substr(0, colon);
  b.port = colon == std::string_view::npos ? (b.tls ? "8883" : "1883") : rest.substr(colon + 1);
  if (b.host.starts_with('[') && b.host.ends_with(']'))
    b.host = b.host.substr(1, b.host.size() - 2);
  if (b.host.empty()) throw std::runtime_error("the broker url has no host");
  return b;
}

std::string str16(std::string_view s) {
  if (s.size() > 65535) throw std::runtime_error("an MQTT string is limited to 65535 bytes");
  std::string out{static_cast<char>(s.size() >> 8), static_cast<char>(s.size() & 255)};
  return out.append(s);
}

std::string u16(std::uint16_t n) { return {static_cast<char>(n >> 8), static_cast<char>(n & 255)}; }

std::uint16_t u16(std::string_view s, std::size_t at) {
  if (at + 2 > s.size()) throw std::runtime_error("malformed packet from the broker");
  return static_cast<std::uint16_t>((static_cast<unsigned char>(s[at]) << 8) |
                                    static_cast<unsigned char>(s[at + 1]));
}

// Fixed header (type and flags, remaining length) + body.
std::string frame(unsigned head, std::string_view body) {
  std::string out(1, static_cast<char>(head));
  std::size_t n = body.size();
  do {
    const auto b = n % 128;
    n /= 128;
    out += static_cast<char>(n ? b | 128 : b);
  } while (n);
  return out.append(body);
}

std::string utf8(std::string_view s) {
  return json::parse(json(std::string{s}).dump(-1, ' ', false, json::error_handler_t::replace))
      .get<std::string>();
}

bool valid_filter(std::string_view f) {
  if (f.empty()) return false;
  for (std::size_t at = 0;;) {
    const auto end = f.find('/', at);
    const auto level = f.substr(at, end == std::string_view::npos ? end : end - at);
    if (level.find_first_of("+#") != std::string_view::npos && level.size() != 1) return false;
    if (level == "#" && end != std::string_view::npos) return false;
    if (end == std::string_view::npos) return true;
    at = end + 1;
  }
}

// A plain or TLS connection to the broker, read and written a whole MQTT packet at a time.
class Stream {
 public:
  Stream(const asio::any_io_executor& ex, bool tls)
      : ctx_{asio::ssl::context::tls_client}, s_{ex, ctx_}, tls_{tls} {}

  awaitable<void> open(const Broker& b) {
    tcp::resolver resolver{s_.get_executor()};
    co_await asio::async_connect(s_.next_layer(),
                                 co_await resolver.async_resolve(b.host, b.port, use_awaitable),
                                 use_awaitable);
    s_.next_layer().set_option(tcp::no_delay(true));
    if (!tls_) co_return;
    if (const auto& ca = http_ca_file(); !ca.empty()) {
      ctx_.load_verify_file(ca);
    } else {
      ctx_.set_default_verify_paths();  // honours SSL_CERT_FILE / SSL_CERT_DIR
      // ponytail: the static OpenSSL's built-in paths point into the build tree, so try the usual
      // distro bundles too; --ca-file covers anything else.
      for (const char* f : {"/etc/ssl/certs/ca-certificates.crt",
                            "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/cert.pem"})
        if (std::error_code ec; std::filesystem::exists(f, ec)) {
          ctx_.load_verify_file(f);
          break;
        }
    }
    s_.set_verify_mode(asio::ssl::verify_peer);
    s_.set_verify_callback(asio::ssl::host_name_verification(b.host));
    if (!SSL_set_tlsext_host_name(s_.native_handle(), b.host.c_str()))
      throw std::runtime_error("cannot set the TLS server name");
    co_await s_.async_handshake(asio::ssl::stream_base::client, use_awaitable);
  }

  awaitable<void> write(std::string data) {
    co_await (tls_ ? asio::async_write(s_, asio::buffer(data), use_awaitable)
                   : asio::async_write(s_.next_layer(), asio::buffer(data), use_awaitable));
  }

  // {first header byte, body}
  awaitable<std::pair<unsigned, std::string>> packet() {
    unsigned char head = 0;
    co_await read(asio::buffer(&head, 1));
    std::size_t len = 0;
    for (unsigned shift = 0;; shift += 7) {
      unsigned char b = 0;
      co_await read(asio::buffer(&b, 1));
      len |= std::size_t{b & 127u} << shift;
      if (!(b & 128)) break;
      if (shift == 21) throw std::runtime_error("malformed packet from the broker");
    }
    if (len > kMaxPacket) throw std::runtime_error("the broker sent a packet over 16 MiB");
    std::string body(len, '\0');
    if (len) co_await read(asio::buffer(body));
    co_return std::pair{unsigned{head}, std::move(body)};
  }

  void close() {
    boost::system::error_code ec;
    s_.lowest_layer().close(ec);
  }

 private:
  awaitable<std::size_t> read(asio::mutable_buffer b) {
    return tls_ ? asio::async_read(s_, b, use_awaitable)
                : asio::async_read(s_.next_layer(), b, use_awaitable);
  }

  asio::ssl::context ctx_;
  asio::ssl::stream<tcp::socket> s_;
  bool tls_;
};

// Opens the connection and sends CONNECT with a clean session; throws unless CONNACK accepts it.
awaitable<void> connect(Stream& s, const Broker& b, std::string_view client_id) {
  co_await s.open(b);
  const bool user = !b.user.empty(), password = user && !b.password.empty();
  std::string body = str16("MQTT") + '\x04';
  body += static_cast<char>(0x02 | (user ? 0x80 : 0) | (password ? 0x40 : 0));
  body += u16(kKeepAlive);
  body += str16(client_id);
  if (user) body += str16(b.user);
  if (password) body += str16(b.password);
  co_await s.write(frame(0x10, body));
  const auto [head, ack] = co_await s.packet();
  if (head >> 4 != 2 || ack.size() < 2)
    throw std::runtime_error("the broker did not answer CONNECT");
  static constexpr const char* kRefused[] = {"",
                                             "unacceptable protocol version",
                                             "client id rejected",
                                             "server unavailable",
                                             "bad user name or password",
                                             "not authorized"};
  if (const auto code = static_cast<unsigned char>(ack[1]); code != 0)
    throw std::runtime_error(std::string{"connection refused: "} +
                             (code < 6 ? kRefused[code] : "unknown reason"));
}

std::string message(std::exception_ptr e) {
  try {
    std::rethrow_exception(std::move(e));
  } catch (const asio::multiple_exceptions& x) {
    return message(x.first_exception());
  } catch (const boost::system::system_error& x) {
    return x.code().message();
  } catch (const std::exception& x) {
    return x.what();
  }
}

std::string random_id() { return uuid_v7().substr(24); }

// Outgoing packets of one connection, written in order by writer().
struct Out {
  explicit Out(const asio::any_io_executor& ex) : wake{ex} {}
  std::deque<std::string> q;
  asio::steady_timer wake;
  void send(std::string p) {
    q.push_back(std::move(p));
    wake.cancel();
  }
};

awaitable<void> writer(Stream& s, Out& out) {
  while (true) {
    while (!out.q.empty()) {
      auto p = std::move(out.q.front());
      out.q.pop_front();
      co_await s.write(std::move(p));
    }
    out.wake.expires_at(asio::steady_timer::time_point::max());
    boost::system::error_code ec;
    co_await out.wake.async_wait(asio::redirect_error(use_awaitable, ec));
    if ((co_await asio::this_coro::cancellation_state).cancelled() != asio::cancellation_type::none)
      co_return;
  }
}

awaitable<void> pinger(Out& out, const Clock::time_point& last) {
  asio::steady_timer t{co_await asio::this_coro::executor};
  while (true) {
    t.expires_after(std::chrono::seconds{kKeepAlive / 2});
    co_await t.async_wait(use_awaitable);
    if (Clock::now() - last > std::chrono::seconds{kKeepAlive * 3 / 2})
      throw std::runtime_error("the broker stopped answering");
    out.send(std::string{"\xC0\x00", 2});
  }
}

}  // namespace

bool mqtt_match(std::string_view filter, std::string_view topic) {
  if (topic.starts_with('$') && (filter.starts_with('+') || filter.starts_with('#'))) return false;
  while (true) {
    const auto fi = filter.find('/'), ti = topic.find('/');
    const auto level = filter.substr(0, fi);
    if (level == "#") return true;
    if (level != "+" && level != topic.substr(0, ti)) return false;
    if (fi == std::string_view::npos) return ti == std::string_view::npos;
    if (ti == std::string_view::npos) return filter.substr(fi + 1) == "#";  // a/# matches a
    filter.remove_prefix(fi + 1);
    topic.remove_prefix(ti + 1);
  }
}

Outputs mqtt_publish(NodeContext& ctx, std::stop_token stop) {
  static const Items kOne{Item{}};
  const auto& in = ctx.inputs.empty() || ctx.inputs[0].empty() ? kOne : ctx.inputs[0];
  expr::Resolver r{ctx};
  std::vector<json> ps;
  for (std::size_t i = 0; i < in.size(); ++i) {
    ps.push_back(r.resolve(ctx.parameters, in[i], i));
    const auto topic = ps.back().value("topic", "");
    if (topic.empty() || topic.find_first_of("+#") != std::string::npos)
      throw std::runtime_error("topic must be set and cannot contain + or #");
    if (const auto q = ps.back().value("qos", 0); q != 0 && q != 1)
      throw std::runtime_error("qos must be 0 or 1");
  }
  // ponytail: one connection for the run, with the first item's credential.
  const auto b = broker(ctx.credential(ps[0].value("credential", ""), ""));
  Items out;
  asio::io_context ioc;
  std::exception_ptr err;
  bool done = false;
  Stream s{ioc.get_executor(), b.tls};
  asio::co_spawn(
      ioc,
      [&]() -> awaitable<void> {
        // A broker drops the older of two connections with one client id, so never reuse the
        // trigger's.
        co_await connect(s, b, b.client_id.empty() ? "" : b.client_id + "-" + random_id());
        std::uint16_t id = 0;
        for (std::size_t i = 0; i < ps.size(); ++i) {
          const auto& p = ps[i];
          const auto topic = p.value("topic", "");
          const auto qos = p.value("qos", 0);
          const bool retain = p.value("retain", false);
          const json& v = p.contains("payload") ? p["payload"] : json("");
          const auto payload = v.is_string() ? v.get<std::string>() : v.dump();
          std::string body = str16(topic);
          if (qos) body += u16(++id);
          body += payload;
          co_await s.write(
              frame(0x30u | (static_cast<unsigned>(qos) << 1) | (retain ? 1u : 0u), body));
          if (qos)
            while (true) {
              const auto [head, ack] = co_await s.packet();
              if (head >> 4 == 4 && u16(ack, 0) == id) break;
            }
          out.push_back({.json = {{"topic", topic},
                                  {"qos", qos},
                                  {"retain", retain},
                                  {"bytes", payload.size()}},
                         .binary = {},
                         .paired = PairedItem{.item = static_cast<int>(i), .input = 0}});
        }
        co_await s.write(std::string{"\xE0\x00", 2});  // DISCONNECT
      },
      [&](std::exception_ptr e) {
        err = std::move(e);
        done = true;
      });
  // Hanging up ends the coroutine; destroying it suspended can crash (see ~MqttHub).
  const auto hang_up = [&] { asio::post(ioc, [&] { s.close(); }); };
  bool timed_out = false;
  {
    std::stop_callback cancel{stop, hang_up};
    ioc.run_for(30s);
    if (!done) {
      timed_out = true;
      hang_up();
      ioc.run_for(5s);
    }
  }
  if (stop.stop_requested()) throw std::runtime_error("cancelled");
  if (timed_out) throw std::runtime_error("mqtt " + b.where() + ": timed out after 30 s");
  if (err) throw std::runtime_error("mqtt " + b.where() + ": " + message(err));
  return {{"main", std::move(out)}};
}

// One connection per credential, everything on the hub's single io thread.
struct MqttHub::Impl {
  struct Sub {
    std::string workflow, node, credential, filter;
    int qos;
    std::shared_ptr<const Workflow> wf;
  };
  using Filters = std::vector<std::pair<std::string, int>>;  // sorted
  struct Link {
    explicit Link(const asio::any_io_executor& ex) : backoff{ex} {}
    std::string credential;
    Filters filters;
    bool stopped = false;
    Stream* stream = nullptr;  // the open connection, if any
    asio::steady_timer backoff;
    void stop() {
      stopped = true;
      if (stream) stream->close();
      backoff.cancel();
    }
  };

  Impl(Credential c, Fire f) : credential{std::move(c)}, fire{std::move(f)} {}

  void reconcile() {
    std::map<std::string, Filters> want;
    for (const auto& [w, list] : subs)
      for (const auto& s : list) {
        auto& f = want[s.credential];
        const auto it = std::ranges::find(f, s.filter, &Filters::value_type::first);
        if (it == f.end())
          f.emplace_back(s.filter, s.qos);
        else
          it->second = std::max(it->second, s.qos);
      }
    for (auto& [c, f] : want) std::ranges::sort(f);
    for (auto it = links.begin(); it != links.end();) {
      if (const auto w = want.find(it->first);
          w != want.end() && w->second == it->second->filters) {
        want.erase(w);
        ++it;
      } else {
        it->second->stop();
        it = links.erase(it);
      }
    }
    for (auto& [c, f] : want) {
      auto link = std::make_shared<Link>(ioc.get_executor());
      link->credential = c;
      link->filters = std::move(f);
      links[c] = link;
      asio::co_spawn(ioc, run(link), asio::detached);
    }
  }

  void dispatch(const std::string& cred, const std::string& topic, std::string_view payload,
                int qos, bool retain) {
    json value;
    try {
      value = json::parse(payload);
    } catch (const json::exception&) {
      value = utf8(payload);
    }
    for (const auto& [w, list] : subs)
      for (const auto& s : list)
        if (s.credential == cred && mqtt_match(s.filter, topic)) try {
            fire(s.workflow, s.wf, s.node,
                 {.json = {{"topic", utf8(topic)},
                           {"payload", value},
                           {"qos", qos},
                           {"retain", retain}},
                  .binary = {},
                  .paired = {}});
          } catch (const std::exception& e) {
            log::warn("mqtt trigger {} of workflow {}: {}", s.node, s.workflow, e.what());
          }
  }

  awaitable<void> reader(Link& link, Stream& s, Out& out, Clock::time_point& last) {
    while (true) {
      const auto [head, body] = co_await s.packet();
      last = Clock::now();
      if (head >> 4 == 3) {  // PUBLISH
        const auto qos = static_cast<int>((head >> 1) & 3);
        const std::size_t n = u16(body, 0);
        std::size_t at = 2 + n;
        if (at > body.size()) throw std::runtime_error("malformed PUBLISH from the broker");
        std::uint16_t id = 0;
        if (qos) {
          id = u16(body, at);
          at += 2;
        }
        dispatch(link.credential, body.substr(2, n), std::string_view{body}.substr(at), qos,
                 (head & 1) != 0);
        if (qos == 1) out.send(frame(0x40, u16(id)));
      } else if (head >> 4 == 9 && body.find('\x80', 2) != std::string::npos) {  // SUBACK
        log::warn("mqtt {}: the broker refused a topic filter", link.credential);
      }
    }
  }

  awaitable<void> run(std::shared_ptr<Link> link) {
    auto delay = 1s;
    const auto client = "sutra-" + random_id();
    while (!link->stopped) {
      std::string where = "credential " + link->credential;
      try {
        const auto b = broker(credential(link->credential));
        where = b.where();
        Stream s{ioc.get_executor(), b.tls};
        link->stream = &s;
        co_await connect(s, b, b.client_id.empty() ? client : b.client_id);
        if (link->stopped) break;  // stopped while resolving, before the socket was open
        std::string sub = u16(1);
        for (const auto& [f, q] : link->filters) sub += str16(f) + static_cast<char>(q);
        co_await s.write(frame(0x82, sub));
        log::info("mqtt {}: connected, {} topic filter(s)", where, link->filters.size());
        delay = 1s;
        Out out{ioc.get_executor()};
        auto last = Clock::now();
        co_await (reader(*link, s, out, last) && writer(s, out) && pinger(out, last));
      } catch (...) {
        link->stream = nullptr;
        if (!link->stopped)
          log::warn("mqtt {}: {}; reconnecting in {}", where, message(std::current_exception()),
                    delay);
      }
      link->stream = nullptr;
      if (link->stopped) break;
      link->backoff.expires_after(delay);
      boost::system::error_code ec;
      co_await link->backoff.async_wait(asio::redirect_error(use_awaitable, ec));
      delay = std::min(delay * 2, std::chrono::seconds{60});
    }
  }

  Credential credential;
  Fire fire;
  asio::io_context ioc;
  asio::executor_work_guard<asio::io_context::executor_type> work = asio::make_work_guard(ioc);
  std::map<std::string, std::vector<Sub>> subs;        // by workflow
  std::map<std::string, std::shared_ptr<Link>> links;  // by credential id
  std::jthread thread{[this] { ioc.run(); }};          // last: starts once the rest exists
};

MqttHub::MqttHub(Credential credential, Fire fire)
    : impl_{std::make_unique<Impl>(std::move(credential), std::move(fire))} {}

MqttHub::~MqttHub() {
  // Every connection ends by itself, without DISCONNECT (the broker sees it drop), and then run()
  // returns: destroying a coroutine suspended in && crashes with GCC 15.
  asio::post(impl_->ioc, [i = impl_.get()] {
    for (const auto& [c, link] : i->links) link->stop();
    i->links.clear();
    i->work.reset();
  });
  impl_->thread.join();
}

void MqttHub::set(const std::string& workflow_id, std::shared_ptr<const Workflow> wf) {
  std::vector<Impl::Sub> subs;
  if (wf)
    for (const auto& n : wf->nodes) {
      if (n.type != "mqttTrigger" || n.disabled) continue;
      const auto filter = n.parameters.value("topic", "");
      if (!valid_filter(filter)) {
        log::warn("mqtt trigger \"{}\" of workflow {} skipped: invalid topic filter \"{}\"", n.name,
                  workflow_id, filter);
        continue;
      }
      subs.push_back({.workflow = workflow_id,
                      .node = n.id,
                      .credential = n.parameters.value("credential", ""),
                      .filter = filter,
                      .qos = std::clamp(n.parameters.value("qos", 0), 0, 1),
                      .wf = wf});
    }
  asio::post(impl_->ioc, [i = impl_.get(), workflow_id, subs = std::move(subs)]() mutable {
    if (subs.empty())
      i->subs.erase(workflow_id);
    else
      i->subs[workflow_id] = std::move(subs);
    i->reconcile();
  });
}

}  // namespace sutra
