#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <thread>

#include "core/manifest.hpp"
#include "core/runner.hpp"

using namespace sutra;
using namespace std::chrono_literals;

namespace {
struct Fake : NodeRunner {
  std::function<NodeResult(std::stop_token)> fn;
  int calls = 0;
  NodeResult run(NodeContext&, std::stop_token stop) override {
    ++calls;
    return fn(stop);
  }
};

const NodeType& type(std::string_view t) { return *builtin_node_type(t); }

NodeContext ctx(const Node& n, std::vector<Items> inputs = {}) {
  return NodeContext{n, std::move(inputs), {}, {}, {}, {}, {}, {}, {}, {}, {}};
}

Node node(std::int64_t timeout_ms, bool retry, std::int64_t tries, OnError on_error) {
  Node n;
  n.timeout_ms = timeout_ms;
  n.retry_on_fail = retry;
  n.max_tries = tries;
  n.on_error = on_error;
  return n;
}

Item item(int a) {
  Item i;
  i.json = {{"a", a}};
  return i;
}

constexpr Backoff kFast{.base = 1ms, .cap = 2ms};

NodeResult fail(std::stop_token) { return std::unexpected(NodeError{"boom"}); }
}  // namespace

TEST_CASE("timeout fires the stop_token and fails the attempt") {
  Node n = node(30, false, 1, OnError::Stop);
  bool saw_stop = false;
  Fake f;
  f.fn = [&](std::stop_token stop) -> NodeResult {
    while (!stop.stop_requested()) std::this_thread::sleep_for(1ms);
    saw_stop = true;
    return Outputs{};
  };
  auto c = ctx(n);
  const auto res = run_node(f, c, type("httpRequest"), {});
  CHECK(saw_stop);
  REQUIRE_FALSE(res);
  CHECK(res.error().message == "timed out after 30 ms");
  CHECK_FALSE(res.error().cancelled);
}

TEST_CASE("retryOnFail runs maxTries attempts; success stops retrying") {
  Node n = node(0, true, 4, OnError::Stop);
  Fake f;
  f.fn = fail;
  auto c = ctx(n);
  CHECK_FALSE(run_node(f, c, type("httpRequest"), {}, kFast));
  CHECK(f.calls == 4);

  Fake g;
  g.fn = [&](std::stop_token) -> NodeResult {
    if (g.calls < 2) throw std::runtime_error{"flaky"};
    return Outputs{{"main", {Item{}}}};
  };
  CHECK(run_node(g, c, type("httpRequest"), {}, kFast));
  CHECK(g.calls == 2);

  n.retry_on_fail = false;
  Fake h;
  h.fn = fail;
  CHECK_FALSE(run_node(h, c, type("httpRequest"), {}, kFast));
  CHECK(h.calls == 1);
}

TEST_CASE("onError=errorPort routes the failed items out of the error port") {
  Node n = node(0, false, 1, OnError::ErrorPort);
  Fake f;
  f.fn = fail;
  auto c = ctx(n, {{item(1), item(2)}});
  const auto res = run_node(f, c, type("httpRequest"), {});
  REQUIRE(res);
  REQUIRE(res->size() == 1);
  const auto& items = res->at("error");
  REQUIRE(items.size() == 2);
  CHECK(items[1].json == nlohmann::json{{"a", 2}, {"error", "boom"}});
  CHECK(items[1].paired->item == 1);

  auto trigger = ctx(n);
  CHECK(run_node(f, trigger, type("manualTrigger"), {})->at("error")[0].json["error"] == "boom");
}

TEST_CASE("onError=continue passes the input on through the first output port") {
  Node n = node(0, false, 1, OnError::Continue);
  Fake f;
  f.fn = fail;
  auto c = ctx(n, {{item(1)}});
  const auto res = run_node(f, c, type("if"), {});
  REQUIRE(res);
  CHECK(res->at("true")[0].json == nlohmann::json{{"a", 1}});
}

TEST_CASE("cancellation is not retried or routed") {
  Node n = node(0, true, 5, OnError::ErrorPort);
  std::stop_source cancel;
  Fake f;
  f.fn = [&](std::stop_token) -> NodeResult {
    cancel.request_stop();
    return std::unexpected(NodeError{"boom"});
  };
  auto c = ctx(n);
  const auto res = run_node(f, c, type("httpRequest"), cancel.get_token(), kFast);
  REQUIRE_FALSE(res);
  CHECK(res.error().cancelled);
  CHECK(f.calls == 1);
}

TEST_CASE("registry exposes every schema and accepts new types") {
  const auto all = builtin_registry().schemas();
  CHECK(all.size() >= 11 + embedded_manifests().size());  // + custom nodes another test loaded
  const auto http =
      std::ranges::find_if(all, [](const auto& s) { return s["type"] == "httpRequest"; });
  REQUIRE(http != all.end());
  CHECK((*http)["parameters"]["required"] == nlohmann::json{"url"});
  CHECK(builtin_node_type("nope") == nullptr);

  NodeRegistry r;
  std::string name = "custom";
  r.add({.type = {.type = name, .outputs = {"main"}}, .schema = {{"type", "object"}}, .make = [] {
           return std::make_unique<Fake>();
         }});
  name = "changed";  // the registry keeps its own copy of the type name
  const auto* s = r.find("custom");
  REQUIRE(s);
  CHECK(s->type.type == "custom");
  CHECK(s->make() != nullptr);
}
