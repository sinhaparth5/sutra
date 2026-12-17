#include <sys/socket.h>

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/node_types.hpp"
#include "core/queue.hpp"
#include "server/api.hpp"
#include "server/http_server.hpp"
#include "server/telemetry.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using json = nlohmann::json;
namespace fs = std::filesystem;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

namespace {

// The daemon's pieces with run_server on an ephemeral port.
struct Daemon {
  fs::path dir = fs::temp_directory_path() / ("sutra-ws-" + std::to_string(std::random_device{}()));
  sutra::storage::Database db{dir};
  sutra::storage::Writer writer{db.writer()};
  sutra::WorkerPool pool{2};
  sutra::server::Telemetry telemetry;
  sutra::Executor executor{pool, sutra::builtin_registry(), &writer,
                           [this](const sutra::Event& e) { telemetry.publish(e); }};
  sutra::ExecutionQueue queue{executor, &writer, {}};
  sutra::server::Auth auth{db, writer};
  sutra::server::Api api;  // unlocked: no Auth at all, so the API is open
  std::string token;       // with a password: an API token
  std::stop_source stop;
  sutra::server::ServerOptions opts;
  std::uint16_t port = 0;
  std::jthread server;

  explicit Daemon(bool locked = false) : api{db, writer, queue, locked ? &auth : nullptr} {
    if (locked) {
      auth.set_password("correct horse");
      token = writer
                  .submit([](sutra::storage::Connection& c) {
                    return sutra::server::Auth::create_token(c, "test").second;
                  })
                  .get();
    }
    opts.port = 0;
    opts.threads = 2;
    opts.api = &api;
    opts.queue = &queue;
    opts.telemetry = &telemetry;
    opts.stop = stop.get_token();
    std::promise<std::uint16_t> bound;
    opts.on_listening = [&](std::uint16_t p) { bound.set_value(p); };
    server = std::jthread{[this] { sutra::server::run_server(opts); }};
    port = bound.get_future().get();
  }
  ~Daemon() {
    stop.request_stop();
    server.join();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

struct Client {
  asio::io_context ioc;
  websocket::stream<tcp::socket> ws{ioc};

  explicit Client(std::uint16_t port, const std::string& target = "/api/v1/ws", int rcvbuf = 0) {
    auto& s = ws.next_layer();
    s.open(tcp::v4());
    if (rcvbuf) s.set_option(asio::socket_base::receive_buffer_size(rcvbuf));
    s.connect({asio::ip::make_address("127.0.0.1"), port});
    ws.handshake("127.0.0.1", target);
  }
  json next() {
    beast::flat_buffer b;
    ws.read(b);
    return json::parse(beast::buffers_to_string(b.data()));
  }
  json send(const json& m) {  // returns the server's ACK / ERROR, skipping heartbeats
    ws.write(asio::buffer(m.dump()));
    for (;;)
      if (auto f = next(); f["type"] != "HEARTBEAT") return f;
  }
};

std::string create(sutra::server::Api& api, const json& def) {
  const auto r = api.handle("POST", "/api/v1/workflows", json{{"definition", def}}.dump());
  return json::parse(r.body)["id"];
}

json two_nodes() {
  return {{"version", 1},
          {"name", "ws"},
          {"nodes",
           {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}},
            {{"id", "c"},
             {"name", "Code"},
             {"type", "code"},
             {"parameters", {{"code", "return [{n: 1}, {n: 2}]"}}}}}},
          {"edges", {{{"source", "t"}, {"target", "c"}}}}};
}

}  // namespace

TEST_CASE("ws: a subscriber sees a run's frames in order", "[api][ws]") {
  Daemon d;
  const auto wid = create(d.api, two_nodes());
  Client c{d.port};
  const auto hello = c.next();
  CHECK(hello["type"] == "HEARTBEAT");
  CHECK(hello["serverTime"].get<std::string>().ends_with("Z"));
  CHECK(c.send({{"type", "subscribe"}, {"workflowId", wid}})["type"] == "ACK");
  CHECK(c.send({{"type", "subscribe"}})["type"] == "ERROR");

  const auto r = d.api.handle("POST", "/api/v1/workflows/" + wid + "/run", "");
  REQUIRE(r.status == 202);
  const std::string eid = json::parse(r.body)["executionId"];

  std::vector<std::string> seq;
  json done_c;
  for (;;) {
    const auto f = c.next();
    if (f["type"] == "HEARTBEAT") continue;
    CHECK(f["executionId"] == eid);
    CHECK(f["workflowId"] == wid);
    CHECK(f["serverTime"].is_string());
    seq.push_back(f["type"].get<std::string>() +
                  (f.contains("nodeId") ? ":" + f["nodeId"].get<std::string>() : ""));
    if (f["type"] == "NODE_COMPLETED" && f["nodeId"] == "c") done_c = f;
    if (f["type"] == "EXECUTION_FINISHED") {
      CHECK(f["status"] == "SUCCESS");
      break;
    }
  }
  CHECK(seq == std::vector<std::string>{"EXECUTION_STARTED", "NODE_RUNNING:t", "NODE_COMPLETED:t",
                                        "NODE_RUNNING:c", "NODE_COMPLETED:c",
                                        "EXECUTION_FINISHED"});
  CHECK(done_c["itemCount"] == json{{"main", 2}});
  CHECK(done_c["durationMs"].is_number_integer());
  CHECK_FALSE(done_c.contains("items"));  // counts only; the UI fetches payloads

  // Unsubscribed: the next run sends nothing (an ACK to a later message comes first).
  CHECK(c.send({{"type", "unsubscribe"}, {"workflowId", wid}})["type"] == "ACK");
  const auto r2 = d.api.handle("POST", "/api/v1/workflows/" + wid + "/run", "");
  const std::string eid2 = json::parse(r2.body)["executionId"];
  for (int i = 0; i < 100 && d.queue.active(eid2); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(c.send({{"type", "subscribe"}, {"executionId", "x"}})["type"] == "ACK");
}

TEST_CASE("ws: a stalled client drops frames, never blocks the publisher", "[api][ws]") {
  Daemon d;
  Client stalled{d.port, "/api/v1/ws", 4096};
  CHECK(stalled.send({{"type", "subscribe"}, {"workflowId", "*"}})["type"] == "ACK");
  // From here the client reads nothing: its socket buffers fill, then the session's queue.

  sutra::Event e{.type = "NODE_COMPLETED",
                 .execution_id = "e",
                 .workflow_id = "w",
                 .node_id = "n",
                 .data = {{"status", "SUCCESS"}, {"error", std::string(400, 'x')}}};
  constexpr int kEvents = 20000;
  std::vector<std::chrono::nanoseconds> cost;
  cost.reserve(kEvents);
  for (int i = 0; i < kEvents; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    d.telemetry.publish(e);
    cost.push_back(std::chrono::steady_clock::now() - t0);
  }
  // An executor thread's cost per event: a blocking send would stall nearly every call once the
  // socket fills. Median, not max or p99: on a loaded machine preemption spikes a few percent.
  std::ranges::sort(cost);
  CHECK(cost[kEvents / 2] < std::chrono::milliseconds{1});

  // A run is unaffected by the stalled subscriber.
  const auto wid = create(d.api, two_nodes());
  const auto r = d.api.handle("POST", "/api/v1/workflows/" + wid + "/run", "");
  const std::string eid = json::parse(r.body)["executionId"];
  for (int i = 0; i < 1000 && d.queue.active(eid); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK_FALSE(d.queue.active(eid));

  // Reading again: what was buffered, then RESYNC because frames were dropped.
  int frames = 0;
  for (;;) {
    const auto f = stalled.next();
    if (f["type"] == "RESYNC") break;
    ++frames;
  }
  CHECK(frames < kEvents);
}

TEST_CASE("ws: auth guards the socket; an API token also works as ?token=", "[api][ws]") {
  Daemon d{true};
  CHECK_THROWS(Client{d.port});
  CHECK_THROWS(Client{d.port, "/api/v1/ws?token=wrong"});
  Client ok{d.port, "/api/v1/ws?x=1&token=" + d.token};
  CHECK(ok.next()["type"] == "HEARTBEAT");
}
