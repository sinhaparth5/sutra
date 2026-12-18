#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <string>
#include <vector>

#include "core/assistant.hpp"
#include "mock_server.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;

namespace {

// A provider that answers with `replies` in order (the last one repeats).
struct Provider {
  std::vector<json> replies;
  std::atomic<std::size_t> n{0};
  test::MockServer server{[this](const auto&, auto& res) {
    const auto i = n.fetch_add(1);
    res.body() = replies[std::min(i, replies.size() - 1)].dump();
  }};
  json body(std::size_t i) { return json::parse(server.seen().at(i).body()); }
};

const json kGood = {{"name", "Hourly ping"},
                    {"nodes",
                     {{{"id", "t"},
                       {"name", "Every hour"},
                       {"type", "scheduleTrigger"},
                       {"parameters", {{"cron", "0 * * * *"}}}},
                      {{"id", "h"},
                       {"name", "Ping"},
                       {"type", "httpRequest"},
                       {"parameters", {{"url", "https://example.com"}}}}}},
                    {"edges", {{{"source", "t"}, {"target", "h"}}}}};

// Edge into a node that does not exist.
const json kBad = {{"name", "Broken"},
                   {"nodes", {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}}}},
                   {"edges", {{{"source", "t"}, {"target", "nowhere"}}}}};

json propose(const json& def) {
  return {{"summary", "Pings example.com every hour."}, {"definition", def}};
}

json anthropic_call(const json& def) {
  return {{"content",
           {{{"type", "tool_use"},
             {"id", "tu_1"},
             {"name", "propose_workflow"},
             {"input", propose(def)}}}},
          {"usage", {{"input_tokens", 100}, {"output_tokens", 50}}}};
}
json openai_call(const json& def) {
  return {{"choices",
           {{{"message",
              {{"role", "assistant"},
               {"content", nullptr},
               {"tool_calls",
                {{{"id", "c1"},
                  {"type", "function"},
                  {"function",
                   {{"name", "propose_workflow"}, {"arguments", propose(def).dump()}}}}}}}}}}},
          {"usage", {{"prompt_tokens", 10}, {"completion_tokens", 5}}}};
}
json ollama_call(const json& def) {
  return {{"message",
           {{"role", "assistant"},
            {"content", ""},
            {"tool_calls",
             {{{"function", {{"name", "propose_workflow"}, {"arguments", propose(def)}}}}}}}}};
}

llm::Config cfg(const std::string& provider, const std::string& url) {
  return {.provider = provider,
          .base_url = url,
          .api_key = "sk-test",
          .model = "m",
          .system = "",
          .max_tokens = 1024,
          .temperature = std::nullopt,
          .timeout_ms = 5000};
}

const json kAsk = {{{"role", "user"}, {"content", "ping example.com every hour"}}};
const json kCreds = {{{"id", "cr1"}, {"name", "Team Slack"}, {"type", "slackToken"}}};

}  // namespace

TEST_CASE("assistant: a valid proposal comes back canonical", "[assistant]") {
  Provider p{.replies = {anthropic_call(kGood)}};
  const auto out = assistant::ask(cfg("anthropic", p.server.url()), json::object(), kAsk, kCreds);

  REQUIRE(out["proposal"].is_object());
  CHECK(out["reply"] == "Pings example.com every hour.");
  const auto& def = out["proposal"]["definition"];
  CHECK(def["version"] == 1);
  CHECK(def["nodes"][1]["onError"] == "stop");  // defaults filled in
  CHECK(def["edges"][0]["sourcePort"] == "main");
  CHECK(out["usage"] == json{{"inputTokens", 100}, {"outputTokens", 50}});

  const auto sent = p.body(0);
  CHECK(sent["tools"][0]["name"] == "propose_workflow");
  const std::string system = sent["system"];
  CHECK_THAT(system, ContainsSubstring("- slack.postMessage"));
  CHECK_THAT(system, ContainsSubstring("cr1: \"Team Slack\" (slackToken)"));
  CHECK_THAT(system, ContainsSubstring("(empty)"));
  CHECK(system.size() < 40'000);  // the catalog stays short
}

TEST_CASE("assistant: an invalid proposal is fixed on retry", "[assistant]") {
  Provider p{.replies = {openai_call(kBad), openai_call(kGood)}};
  const auto out = assistant::ask(cfg("openai", p.server.url()), kGood, kAsk, kCreds);

  REQUIRE(out["proposal"].is_object());
  CHECK(out["proposal"]["definition"]["name"] == "Hourly ping");
  CHECK(p.server.seen().size() == 2);
  CHECK_THAT(p.body(0)["messages"][0]["content"].get<std::string>(),
             ContainsSubstring("\"Hourly ping\""));  // the canvas is in the prompt
  const auto msgs = p.body(1)["messages"];
  REQUIRE(msgs.size() == 4);  // system, user, assistant, tool
  CHECK(msgs[3]["tool_call_id"] == "c1");
  CHECK_THAT(msgs[3]["content"].get<std::string>(), ContainsSubstring("nowhere"));
}

TEST_CASE("assistant: gives up after three invalid proposals", "[assistant]") {
  Provider p{.replies = {ollama_call(kBad)}};
  try {
    assistant::ask(cfg("ollama", p.server.url()), json::object(), kAsk, kCreds);
    FAIL("no throw");
  } catch (const assistant::Invalid& e) {
    CHECK_THAT(std::string{e.what()}, ContainsSubstring("after 3 tries"));
    CHECK_THAT(e.diagnostics.dump(), ContainsSubstring("nowhere"));
  }
  CHECK(p.server.seen().size() == 3);
}

TEST_CASE("assistant: a plain-text answer has no proposal", "[assistant]") {
  Provider p{.replies = {{{"content", {{{"type", "text"}, {"text", "Which Slack channel?"}}}},
                          {"usage", {{"input_tokens", 1}, {"output_tokens", 1}}}}}};
  const auto out = assistant::ask(cfg("anthropic", p.server.url()), json::object(), kAsk, kCreds);
  CHECK(out["reply"] == "Which Slack channel?");
  CHECK(out["proposal"].is_null());

  CHECK_THROWS_AS(
      assistant::ask(cfg("anthropic", p.server.url()), json::object(), json::array(), kCreds),
      std::invalid_argument);
  CHECK_THROWS_AS(assistant::ask(cfg("anthropic", p.server.url()), json::object(),
                                 json{{{"role", "assistant"}, {"content", "hi"}}}, kCreds),
                  std::invalid_argument);
}
