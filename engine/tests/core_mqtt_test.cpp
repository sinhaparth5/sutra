#include <sys/socket.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <nlohmann/json.hpp>

#include "core/mqtt.hpp"

using namespace sutra;
using json = nlohmann::json;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace {

std::string str16(std::string_view s) {
  return std::string{static_cast<char>(s.size() >> 8), static_cast<char>(s.size() & 255)}.append(s);
}

std::string frame(unsigned head, const std::string& body) {
  std::string out(1, static_cast<char>(head));
  std::size_t n = body.size();
  do {
    const auto b = n % 128;
    n /= 128;
    out += static_cast<char>(n ? b | 128 : b);
  } while (n);
  return out + body;
}

std::uint16_t u16(const std::string& s, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<unsigned char>(s[at]) << 8) |
                                    static_cast<unsigned char>(s[at + 1]));
}

template <class F>
bool eventually(F f) {
  for (int i = 0; i < 500; ++i) {
    if (f()) return true;
    std::this_thread::sleep_for(10ms);
  }
  return f();
}

// Just enough of an MQTT 3.1.1 broker: CONNECT (password must be "secret"), SUBSCRIBE, PUBLISH
// forwarded to matching subscribers at min(qos), PUBACK, PINGREQ. A thread per connection.
struct FakeBroker {
  struct Publish {
    std::string topic, payload;
    int qos;
    bool retain;
  };
  struct Session {
    asio::ip::tcp::socket s;
    std::vector<std::pair<std::string, int>> filters;
    std::uint16_t next_id = 0;
  };

  FakeBroker() {
    accept_ = std::jthread{[this] {
      for (;;) {
        auto session = std::make_shared<Session>(Session{asio::ip::tcp::socket{io_}, {}, 0});
        boost::system::error_code ec;
        acceptor_.accept(session->s, ec);
        if (ec || stopping_) return;
        const std::scoped_lock l{mu};
        sessions_.push_back(session);
        threads_.emplace_back([this, session] { serve(*session); });
      }
    }};
  }
  ~FakeBroker() {
    stopping_ = true;
    boost::system::error_code ec;
    asio::ip::tcp::socket poke{io_};
    poke.connect(acceptor_.local_endpoint(), ec);
    accept_.join();
    kick();
    std::vector<std::jthread> threads;
    {
      const std::scoped_lock l{mu};
      threads.swap(threads_);
    }
  }
  std::string url() const {
    return "mqtt://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port());
  }
  // Hangs up every connection.
  void kick() {
    const std::scoped_lock l{mu};
    for (const auto& s : sessions_) ::shutdown(s->s.native_handle(), SHUT_RDWR);
  }

  std::mutex mu;
  std::vector<std::string> clients;  // client id of each accepted CONNECT
  std::vector<std::vector<std::pair<std::string, int>>> subscribes;
  std::vector<Publish> published;
  int pubacks = 0;    // PUBACKs from subscribers
  int connected = 0;  // open connections that sent CONNECT

 private:
  static void send(Session& s, const std::string& data) {  // ::send: no asio state shared
    (void)::send(s.s.native_handle(), data.data(), data.size(), MSG_NOSIGNAL);
  }

  void serve(Session& self) {
    boost::system::error_code ec;
    bool counted = false;
    for (;;) {
      unsigned char head = 0, b = 0;
      std::size_t len = 0;
      asio::read(self.s, asio::buffer(&head, 1), ec);
      for (unsigned shift = 0; !ec; shift += 7) {
        asio::read(self.s, asio::buffer(&b, 1), ec);
        len |= std::size_t{b & 127u} << shift;
        if (!(b & 128)) break;
      }
      std::string body(len, '\0');
      if (!ec && len) asio::read(self.s, asio::buffer(body), ec);
      if (ec) break;
      const std::scoped_lock l{mu};
      switch (head >> 4) {
        case 1: {  // CONNECT: "MQTT" 4 flags keepalive client [user] [password]
          std::size_t at = 10;
          const auto client = body.substr(at + 2, u16(body, at));
          at += 2 + client.size();
          std::string user, password;
          if (body[7] & 0x80) {
            user = body.substr(at + 2, u16(body, at));
            at += 2 + user.size();
          }
          if (body[7] & 0x40) password = body.substr(at + 2, u16(body, at));
          const bool ok = password == "secret";
          send(self, std::string{"\x20\x02\x00", 3} + static_cast<char>(ok ? 0 : 5));
          if (!ok) return;
          clients.push_back(client);
          counted = true;
          ++connected;
          break;
        }
        case 8: {  // SUBSCRIBE
          std::vector<std::pair<std::string, int>> f;
          std::string granted;
          for (std::size_t at = 2; at < body.size();) {
            const auto n = u16(body, at);
            f.emplace_back(body.substr(at + 2, n), body[at + 2 + n]);
            granted += body[at + 2 + n];
            at += 3 + n;
          }
          self.filters = f;
          subscribes.push_back(std::move(f));
          send(self, frame(0x90, body.substr(0, 2) + granted));
          break;
        }
        case 3: {  // PUBLISH
          const int qos = (head >> 1) & 3;
          const auto n = u16(body, 0);
          const auto topic = body.substr(2, n);
          std::size_t at = 2 + n;
          if (qos) {
            send(self, frame(0x40, body.substr(at, 2)));
            at += 2;
          }
          const auto payload = body.substr(at);
          published.push_back({topic, payload, qos, (head & 1) != 0});
          for (const auto& other : sessions_) {
            int best = -1;  // once per session, at the highest qos of its matching filters
            for (const auto& [filter, max] : other->filters)
              if (mqtt_match(filter, topic)) best = std::max(best, max);
            if (best < 0) continue;
            const int q = std::min(qos, best);
            std::string out = str16(topic);
            if (q) {
              const auto id = ++other->next_id;
              out += {static_cast<char>(id >> 8), static_cast<char>(id & 255)};
            }
            send(*other, frame(0x30u | (static_cast<unsigned>(q) << 1), out + payload));
          }
          break;
        }
        case 4:
          ++pubacks;
          break;
        case 12:
          send(self, std::string{"\xD0\x00", 2});
          break;
        default:
          break;
      }
    }
    const std::scoped_lock l{mu};
    self.filters.clear();
    if (counted) --connected;
  }

  asio::io_context io_;
  asio::ip::tcp::acceptor acceptor_{io_, {asio::ip::make_address("127.0.0.1"), 0}};
  std::atomic<bool> stopping_ = false;
  std::vector<std::shared_ptr<Session>> sessions_;
  std::vector<std::jthread> threads_;
  std::jthread accept_;
};

Outputs publish(const std::string& url, const json& params, const Items& in = {}) {
  Node node;
  const json cred = {
      {"type", "mqtt"},
      {"data", {{"url", url}, {"clientId", "pub"}, {"user", "u"}, {"password", "secret"}}}};
  NodeContext ctx{.node = node,
                  .inputs = {in},
                  .parameters = params,
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = [&](const std::string&, std::string_view) { return cred; },
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  return mqtt_publish(ctx, {});
}

std::shared_ptr<const Workflow> triggers(std::vector<std::pair<std::string, json>> nodes) {
  auto wf = std::make_shared<Workflow>();
  for (auto& [id, params] : nodes) {
    Node n;
    n.id = id;
    n.name = id;
    n.type = "mqttTrigger";
    n.disabled = params.value("disabled", false);
    n.parameters = std::move(params);
    wf->nodes.push_back(std::move(n));
  }
  return wf;
}

}  // namespace

TEST_CASE("mqtt: topic filters match + and # by level", "[mqtt]") {
  CHECK(mqtt_match("a/b", "a/b"));
  CHECK_FALSE(mqtt_match("a/b", "a/c"));
  CHECK(mqtt_match("a/+/c", "a/x/c"));
  CHECK_FALSE(mqtt_match("a/+/c", "a/x/y/c"));
  CHECK(mqtt_match("a/+", "a/"));
  CHECK(mqtt_match("a/#", "a"));
  CHECK(mqtt_match("a/#", "a/b/c"));
  CHECK(mqtt_match("#", "a/b"));
  CHECK_FALSE(mqtt_match("#", "$SYS/load"));
  CHECK_FALSE(mqtt_match("+/load", "$SYS/load"));
  CHECK(mqtt_match("$SYS/#", "$SYS/load"));
  CHECK_FALSE(mqtt_match("a/b", "a/b/c"));
  CHECK_FALSE(mqtt_match("a/b/c", "a/b"));
}

TEST_CASE("mqtt: publish sends each item with its qos and retain flag", "[mqtt]") {
  FakeBroker broker;
  const auto out =
      publish(broker.url(),
              {{"credential", "c"},
               {"topic", "home/{{ $json.room }}/set"},
               {"payload", "{{ $json.state }}"},
               {"qos", 1},
               {"retain", true}},
              {Item{.json = {{"room", "hall"}, {"state", "on"}}, .binary = {}, .paired = {}},
               Item{.json = {{"room", "attic"}, {"state", "off"}}, .binary = {}, .paired = {}}});
  REQUIRE(out.at("main").size() == 2);
  CHECK(out.at("main")[1].json ==
        json{{"topic", "home/attic/set"}, {"qos", 1}, {"retain", true}, {"bytes", 3}});
  const std::scoped_lock l{broker.mu};
  REQUIRE(broker.published.size() == 2);
  CHECK(broker.published[0].topic == "home/hall/set");
  CHECK(broker.published[0].payload == "on");
  CHECK(broker.published[0].qos == 1);
  CHECK(broker.published[0].retain);
  REQUIRE(broker.clients.size() == 1);
  CHECK(broker.clients[0].starts_with("pub-"));  // never the trigger's own client id

  CHECK_THROWS_WITH(publish(broker.url(), {{"credential", "c"}, {"topic", "a/#"}}),
                    "topic must be set and cannot contain + or #");
  CHECK_THROWS_WITH(publish("mqtt://127.0.0.1:1", {{"credential", "c"}, {"topic", "a"}}),
                    "mqtt 127.0.0.1:1: Connection refused");
}

TEST_CASE("mqtt: triggers share a connection, fire on matches and survive reconnects", "[mqtt]") {
  FakeBroker broker;
  std::mutex mu;
  std::vector<std::pair<std::string, json>> fired;  // (node, item)
  json cred = {{"type", "mqtt"},
               {"data", {{"url", broker.url()}, {"user", "u"}, {"password", "secret"}}}};
  MqttHub hub{[&](const std::string& id) {
                const std::scoped_lock l{mu};
                if (id != "c1") throw std::runtime_error("no such credential");
                return cred;
              },
              [&](const std::string& wf, const std::shared_ptr<const Workflow>&,
                  const std::string& node, Item item) {
                const std::scoped_lock l{mu};  // no CHECK here: Catch2 asserts on one thread
                fired.emplace_back(wf == "w1" ? node : "wrong workflow", std::move(item.json));
              }};
  const auto count = [&] {
    const std::scoped_lock l{mu};
    return fired.size();
  };
  const auto subscribes = [&] {
    const std::scoped_lock l{broker.mu};
    return broker.subscribes.size();
  };

  hub.set("w1", triggers({{"temp", {{"credential", "c1"}, {"topic", "home/+/temp"}, {"qos", 1}}},
                          {"all", {{"credential", "c1"}, {"topic", "home/#"}}},
                          {"off", {{"credential", "c1"}, {"topic", "x"}, {"disabled", true}}},
                          {"bad", {{"credential", "c1"}, {"topic", "home/#/x"}}}}));
  REQUIRE(eventually([&] { return subscribes() == 1; }));
  {
    const std::scoped_lock l{broker.mu};
    CHECK(broker.clients[0].starts_with("sutra-"));
    CHECK(broker.subscribes[0] ==
          std::vector<std::pair<std::string, int>>{{"home/#", 0}, {"home/+/temp", 1}});
  }

  publish(broker.url(), {{"credential", "c"},
                         {"topic", "home/kitchen/temp"},
                         {"payload", json{{"c", 30}}},
                         {"qos", 1}});
  REQUIRE(eventually([&] { return count() == 2; }));
  publish(broker.url(), {{"credential", "c"}, {"topic", "home/door"}, {"payload", "open"}});
  REQUIRE(eventually([&] { return count() == 3; }));
  {
    const std::scoped_lock l{mu};
    std::ranges::sort(fired.begin(), fired.begin() + 2);
    CHECK(fired[0] == std::pair<std::string, json>{"all",
                                                   {{"topic", "home/kitchen/temp"},
                                                    {"payload", {{"c", 30}}},
                                                    {"qos", 1},
                                                    {"retain", false}}});
    CHECK(fired[1].first == "temp");
    CHECK(fired[2] ==
          std::pair<std::string, json>{
              "all", {{"topic", "home/door"}, {"payload", "open"}, {"qos", 0}, {"retain", false}}});
  }
  CHECK(eventually([&] {
    const std::scoped_lock l{broker.mu};
    return broker.pubacks == 1;  // the QoS 1 delivery was acknowledged
  }));

  SECTION("a dropped connection reconnects and resubscribes") {
    broker.kick();
    REQUIRE(eventually([&] { return subscribes() == 2; }));
    publish(broker.url(), {{"credential", "c"}, {"topic", "home/door"}, {"payload", "shut"}});
    REQUIRE(eventually([&] { return count() == 4; }));
  }

  SECTION("new filters reconnect; removing the workflow disconnects") {
    hub.set("w1", triggers({{"door", {{"credential", "c1"}, {"topic", "home/door"}}}}));
    REQUIRE(eventually([&] { return subscribes() == 2; }));
    {
      const std::scoped_lock l{broker.mu};
      CHECK(broker.subscribes[1] == std::vector<std::pair<std::string, int>>{{"home/door", 0}});
    }
    publish(broker.url(), {{"credential", "c"}, {"topic", "home/hall/temp"}, {"payload", "1"}});
    publish(broker.url(), {{"credential", "c"}, {"topic", "home/door"}, {"payload", "2"}});
    REQUIRE(eventually([&] { return count() == 4; }));
    {
      const std::scoped_lock l{mu};
      CHECK(fired[3] ==
            std::pair<std::string, json>{
                "door", {{"topic", "home/door"}, {"payload", 2}, {"qos", 0}, {"retain", false}}});
    }
    hub.set("w1", nullptr);
    CHECK(eventually([&] {
      const std::scoped_lock l{broker.mu};
      return broker.connected == 0;
    }));
  }

  SECTION("a refused login keeps retrying until the credential is fixed") {
    {
      const std::scoped_lock l{mu};
      cred["data"]["password"] = "wrong";
    }
    broker.kick();
    std::this_thread::sleep_for(1500ms);  // one refused attempt after the 1 s backoff
    CHECK(subscribes() == 1);
    {
      const std::scoped_lock l{mu};
      cred["data"]["password"] = "secret";
    }
    CHECK(eventually([&] { return subscribes() == 2; }));  // 2 s backoff, then in
  }
}
