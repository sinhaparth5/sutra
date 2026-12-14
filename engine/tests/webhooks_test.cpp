#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "scheduler/webhooks.hpp"

using json = nlohmann::json;
using sutra::WebhookRouter;

namespace {

std::shared_ptr<const WebhookRouter::Flow> flow(
    std::vector<json> params, WebhookRouter::Time expires = WebhookRouter::Time::max()) {
  WebhookRouter::Flow f{
      .wf = std::make_shared<const sutra::Workflow>(), .hooks = {}, .expires = expires};
  for (std::size_t i = 0; i < params.size(); ++i)
    f.hooks.emplace_back("t" + std::to_string(i), sutra::parse_webhook(params[i]));
  return std::make_shared<const WebhookRouter::Flow>(std::move(f));
}

}  // namespace

TEST_CASE("webhook: parameters", "[webhook]") {
  const auto w = sutra::parse_webhook({{"path", "/a/:id/"}, {"method", {"get", "Post"}}});
  CHECK(w.path == std::vector<std::string>{"a", ":id"});
  CHECK(w.methods == std::vector<std::string>{"GET", "POST"});
  CHECK(w.response_mode == "immediately");
  CHECK(sutra::parse_webhook({{"path", "x"}}).methods == std::vector<std::string>{"POST"});
  for (const auto& bad :
       {json{{"path", "/"}}, json{{"path", "a/:"}}, json{{"path", 3}},
        json{{"path", "a"}, {"method", "BREW"}}, json{{"path", "a"}, {"method", json::array()}},
        json{{"path", "a"}, {"responseMode", "later"}}, json{{"path", "a"}, {"rawBody", "yes"}},
        json{{"path", "a"}, {"hmac", {{"header", "X-Sig"}}}}})
    CHECK_THROWS_AS(sutra::parse_webhook(bad), std::invalid_argument);

  const auto p = [](json j) { return sutra::parse_webhook(j); };
  CHECK(sutra::webhooks_clash(p({{"path", "a/:x"}}),
                              p({{"path", "a/:y"}, {"method", {"GET", "POST"}}})));
  CHECK_FALSE(sutra::webhooks_clash(p({{"path", "a/:x"}}), p({{"path", "a/b"}})));
  CHECK_FALSE(sutra::webhooks_clash(p({{"path", "a"}}), p({{"path", "a"}, {"method", "GET"}})));
}

TEST_CASE("webhook router: matching and the 120 s test listener", "[webhook]") {
  auto now = WebhookRouter::Time{} + std::chrono::hours{1};
  WebhookRouter r{[&] { return now; }};
  r.set(false, "w",
        flow({{{"path", "u/:id"}}, {{"path", "u/me"}}, {{"path", "u/:id/x"}, {"method", "GET"}}}));

  auto m = r.find(false, "w", "POST", {"u", "7"});
  REQUIRE(m);
  CHECK(m->flow->hooks[m->hook].first == "t0");
  CHECK(m->params == json{{"id", "7"}});
  m = r.find(false, "w", "POST", {"u", "me"});
  REQUIRE(m);
  CHECK(m->flow->hooks[m->hook].first == "t1");  // static beats :param
  CHECK(r.find(false, "w", "GET", {"u", "7", "x"}));
  CHECK_FALSE(r.find(false, "w", "GET", {"u", "7"}));       // method
  CHECK_FALSE(r.find(false, "w", "POST", {"u"}));           // length
  CHECK_FALSE(r.find(true, "w", "POST", {"u", "7"}));       // namespace
  CHECK_FALSE(r.find(false, "other", "POST", {"u", "7"}));  // workflow

  r.set(true, "w", flow({{{"path", "u/:id"}}}, now + std::chrono::seconds{120}));
  CHECK(r.find(true, "w", "POST", {"u", "1"}));
  now += std::chrono::seconds{119};
  CHECK(r.find(true, "w", "POST", {"u", "2"}));
  now += std::chrono::seconds{2};
  CHECK_FALSE(r.find(true, "w", "POST", {"u", "3"}));  // expired
  CHECK(r.find(false, "w", "POST", {"u", "3"}));       // live routes unaffected

  r.set(false, "w", nullptr);
  CHECK_FALSE(r.find(false, "w", "POST", {"u", "7"}));
}

// Run under TSan (./tsan.sh): the race detector is the real assertion.
TEST_CASE("webhook router: lookups never miss stable routes while workflows toggle", "[webhook]") {
  WebhookRouter r;
  for (int i = 0; i < 10; ++i)
    r.set(false, "stable" + std::to_string(i), flow({{{"path", "p/:id"}}}));
  std::atomic<bool> stop = false;
  std::atomic<long> misses = 0, hits = 0;
  std::vector<std::jthread> readers;
  for (int t = 0; t < 50; ++t)
    readers.emplace_back([&, t] {
      while (!stop) {
        const auto wid = "stable" + std::to_string(t % 10);
        if (r.find(false, wid, "POST", {"p", "1"}))
          ++hits;
        else
          ++misses;
        r.find(false, "toggle" + std::to_string(t), "POST", {"p", "1"});  // may or may not exist
      }
    });
  for (int round = 0; round < 20; ++round)
    for (int i = 0; i < 100; ++i)
      r.set(false, "toggle" + std::to_string(i), round % 2 ? nullptr : flow({{{"path", "p/:id"}}}));
  stop = true;
  readers.clear();
  CHECK(misses == 0);
  CHECK(hits > 0);
}
