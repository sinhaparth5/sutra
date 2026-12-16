// Phase 5 exit gate: 10 executions started through the API share one OAuth2 credential whose
// token is stale; the token endpoint sees exactly one refresh. Run with `ctest -L gate-phase5`.
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <latch>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "../mock_server.hpp"
#include "core/node_types.hpp"
#include "core/queue.hpp"
#include "security/oauth2.hpp"
#include "server/api.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using json = nlohmann::json;
namespace fs = std::filesystem;
namespace http = boost::beast::http;
using sutra::test::MockServer;

namespace {

// A manifest node on the oauth2 credential type: GET {baseUrl}/me.
void load_gate_node() {
  static const bool once = [] {
    const auto dir = fs::temp_directory_path() / ("sutra-gate5-" + std::to_string(::getpid()));
    fs::create_directories(dir);
    std::ofstream{dir / "gate.me.json"}
        << json{{"type", "gate.me"},
                {"displayName", "Gate: me"},
                {"credentialType", "oauth2"},
                {"parameters", {{{"name", "baseUrl"}, {"type", "string"}, {"required", true}}}},
                {"request", {{"method", "GET"}, {"url", "{{ $parameter.baseUrl }}/me"}}}};
    sutra::load_custom_nodes(dir);
    fs::remove_all(dir);
    return true;
  }();
  (void)once;
}

struct Server {
  fs::path dir =
      fs::temp_directory_path() / ("sutra-gate5-" + std::to_string(std::random_device{}()));
  sutra::security::MasterKey key = [] {
    std::array<unsigned char, 32> k{};
    k.fill(5);
    return sutra::security::MasterKey{k};
  }();
  sutra::storage::Database db{dir};
  sutra::storage::Writer writer{db.writer()};
  sutra::security::OAuth2 oauth{db, writer, key};
  sutra::WorkerPool pool{10};
  sutra::Executor executor{pool, sutra::builtin_registry(), &writer};
  sutra::ExecutionQueue queue{executor, &writer, {.capacity = 1024, .runners = 10}};
  sutra::server::Api api{db, writer, queue, nullptr, &key, &oauth};
  Server() {
    executor.credentials = [this](const std::string& id, std::string_view rejected) {
      return oauth.credential(id, rejected);
    };
  }
  ~Server() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  json call(std::string_view method, std::string_view target, const json& body = nullptr) {
    auto r = api.handle(method, target, body.is_null() ? "" : body.dump());
    INFO(method << " " << target << " -> " << r.status << " " << r.body);
    REQUIRE(r.status < 300);
    return json::parse(r.body);
  }
};

// expiresAt "1": the token is known to be expired. Far future: it looks fresh, and only the API's
// 401 for it gives it away.
void gate(const std::string& expires_at) {
  load_gate_node();
  std::atomic<int> refreshes{0};
  MockServer idp{[&](const MockServer::Request&, MockServer::Response& res) {
    ++refreshes;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // let all 10 pile up
    res.body() = R"({"access_token":"new","refresh_token":"r2","expires_in":3600})";
  }};
  MockServer api{[](const MockServer::Request& req, MockServer::Response& res) {
    if (req[http::field::authorization] != "Bearer new") {
      res.result(http::status::unauthorized);
      res.body() = R"({"error":"invalid_token"})";
    } else {
      res.body() = R"({"login":"gate"})";
    }
  }};

  Server s;
  const auto cred = s.call("POST", "/api/v1/credentials",
                           {{"name", "idp"},
                            {"type", "oauth2"},
                            {"data",
                             {{"clientId", "cid"},
                              {"clientSecret", "csec"},
                              {"tokenUrl", idp.url("/token")},
                              {"accessToken", "old"},
                              {"refreshToken", "r1"},
                              {"expiresAt", expires_at}}}})["id"]
                        .get<std::string>();
  const auto wf = s.call("POST", "/api/v1/workflows",
                         {{"definition",
                           {{"version", 1},
                            {"name", "gate5"},
                            {"nodes",
                             {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}},
                              {{"id", "m"},
                               {"name", "Me"},
                               {"type", "gate.me"},
                               {"parameters", {{"credential", cred}, {"baseUrl", api.url()}}}}}},
                            {"edges", {{{"source", "t"}, {"target", "m"}}}}}}})["id"]
                      .get<std::string>();

  std::vector<std::string> ids(10);
  {
    std::latch go{10};
    std::vector<std::jthread> ts;
    for (std::size_t i = 0; i < ids.size(); ++i)
      ts.emplace_back([&, i] {
        go.arrive_and_wait();
        ids[i] = s.api.handle("POST", "/api/v1/workflows/" + wf + "/run", "").body;
      });
  }  // Catch2 assertions are not thread-safe: check the replies here
  for (auto& id : ids) id = json::parse(id).value("executionId", "");
  for (const auto& id : ids) {
    REQUIRE(!id.empty());
    json e;
    for (int i = 0; i < 500; ++i) {  // 404 until the runner writes the row
      const auto r = s.api.handle("GET", "/api/v1/executions/" + id, "");
      e = r.status == 200 ? json::parse(r.body) : json::object();
      if (r.status == 200 && e["status"] != "QUEUED" && e["status"] != "RUNNING") break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    INFO(e.dump());
    CHECK(e["status"] == "SUCCESS");
  }
  CHECK(refreshes == 1);
  CHECK(idp.seen().size() == 1);
}

}  // namespace

TEST_CASE("phase 5 gate: 10 executions on an expired token make one refresh",
          "[oauth2][gate][gate-phase5]") {
  gate("1");
}

TEST_CASE("phase 5 gate: 10 executions answered 401 make one refresh",
          "[oauth2][gate][gate-phase5]") {
  gate("4102444800");  // 2100-01-01
}
