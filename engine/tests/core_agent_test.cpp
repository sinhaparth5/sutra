#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "core/data_tables.hpp"
#include "core/nodes.hpp"
#include "mock_server.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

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

// Tools: "lookup" returns {status: shipped} for the order it gets, "broken" fails, "slow" waits
// for its stop. Every tool call is kept in `ran`.
struct Agent {
  std::vector<std::pair<std::string, json>> ran;
  DataTables* tables = nullptr;

  Outputs run(json params, std::stop_token stop = {}) {
    Node node;
    NodeContext ctx{
        .node = node,
        .inputs = {{Item{.json = {{"question", "where is order 7?"}}, .binary = {}, .paired = {}}}},
        .parameters = std::move(params),
        .execution = {},
        .upstream = {},
        .log = {},
        .emit = {},
        .respond = {},
        .credential =
            [](const std::string& id, std::string_view) {
              return json{{"id", id},
                          {"type", id == "oa" ? "openaiApiKey" : "anthropicApiKey"},
                          {"data", {{"token", "sk-" + id}}}};
            },
        .run_workflow =
            [this](const std::string& id, Items items, std::stop_token st, bool) {
              ran.emplace_back(id, items.at(0).json);
              if (id == "broken") throw std::runtime_error("database is down");
              if (id == "slow") {
                interrupted(st, std::chrono::seconds{10});
                throw std::runtime_error("canceled");
              }
              return Items{
                  {.json = {{"order", items.at(0).json.value("order", 0)}, {"status", "shipped"}},
                   .binary = {},
                   .paired = {}}};
            },
        .workflow =
            [](const std::string& id) {
              Workflow wf;
              wf.name = id == "lookup" ? "Lookup order" : id;
              Node trigger;
              trigger.type = "executeWorkflowTrigger";
              if (id == "lookup")
                trigger.parameters = {{"inputSchema",
                                       {{"type", "object"},
                                        {"properties", {{"order", {{"type", "integer"}}}}},
                                        {"required", {"order"}}}}};
              wf.nodes.push_back(trigger);
              return wf;
            },
        .tables = tables};
    return ai_agent(ctx, stop);
  }
};

json anthropic(json content, int in = 10, int out = 5) {
  return {{"content", std::move(content)},
          {"stop_reason", "end_turn"},
          {"usage", {{"input_tokens", in}, {"output_tokens", out}}}};
}

json base_params(const std::string& provider, const std::string& url) {
  return {{"provider", provider},
          {"credential", provider == "openai" ? "oa" : "an"},
          {"model", "m"},
          {"systemPrompt", "You help with orders."},
          {"prompt", "{{ $json.question }}"},
          {"baseUrl", url},
          {"tools", {{{"workflowId", "lookup"}, {"name", "lookup_order"}}}}};
}

}  // namespace

TEST_CASE("aiAgent: anthropic, one tool call, then the answer", "[agent]") {
  Provider p{.replies = {anthropic({{{"type", "text"}, {"text", "Let me check."}},
                                    {{"type", "tool_use"},
                                     {"id", "tu_1"},
                                     {"name", "lookup_order"},
                                     {"input", {{"order", 7}}}}}),
                         anthropic({{{"type", "text"}, {"text", "Order 7 has shipped."}}}, 30, 8)}};
  Agent a;
  const auto out = a.run(base_params("anthropic", p.server.url())).at("main");

  REQUIRE(out.size() == 1);
  const auto& j = out[0].json;
  CHECK(j["text"] == "Order 7 has shipped.");
  CHECK(j["iterations"] == 2);
  CHECK(j["usage"] == json{{"inputTokens", 40}, {"outputTokens", 13}});
  REQUIRE(j["toolCalls"].size() == 1);
  CHECK(j["toolCalls"][0]["name"] == "lookup_order");
  CHECK(j["toolCalls"][0]["output"][0]["status"] == "shipped");
  CHECK(a.ran == std::vector<std::pair<std::string, json>>{{"lookup", {{"order", 7}}}});

  const auto first = p.body(0);
  CHECK(p.server.seen()[0]["x-api-key"] == "sk-an");
  CHECK(first["system"] == "You help with orders.");
  CHECK(first["messages"] == json{{{"role", "user"}, {"content", "where is order 7?"}}});
  CHECK(first["tools"][0]["name"] == "lookup_order");
  CHECK(first["tools"][0]["description"] == "Runs the workflow \"Lookup order\".");
  CHECK(first["tools"][0]["input_schema"]["required"] == json{"order"});
  const auto second = p.body(1)["messages"];
  REQUIRE(second.size() == 3);
  CHECK(second[1]["content"][1]["type"] == "tool_use");
  CHECK(second[2]["role"] == "user");
  CHECK(second[2]["content"][0]["tool_use_id"] == "tu_1");
  CHECK(second[2]["content"][0]["is_error"] == false);
  CHECK_THAT(second[2]["content"][0]["content"].get<std::string>(), ContainsSubstring("shipped"));
}

TEST_CASE("aiAgent: openai, parallel tool calls each get a result", "[agent]") {
  const auto call = [](const char* id, int order) {
    return json{
        {"id", id},
        {"type", "function"},
        {"function", {{"name", "lookup_order"}, {"arguments", json{{"order", order}}.dump()}}}};
  };
  Provider p{.replies = {{{"choices",
                           {{{"message",
                              {{"role", "assistant"},
                               {"content", nullptr},
                               {"tool_calls", {call("c1", 1), call("c2", 2)}}}}}}},
                          {"usage", {{"prompt_tokens", 20}, {"completion_tokens", 4}}}},
                         {{"choices",
                           {{{"message", {{"role", "assistant"}, {"content", "Both shipped."}}}}}},
                          {"usage", {{"prompt_tokens", 50}, {"completion_tokens", 3}}}}}};
  Agent a;
  const auto j = a.run(base_params("openai", p.server.url())).at("main").at(0).json;

  CHECK(j["text"] == "Both shipped.");
  CHECK(j["toolCalls"].size() == 2);
  CHECK(a.ran.size() == 2);
  CHECK(a.ran[1].second == json{{"order", 2}});
  CHECK(j["usage"] == json{{"inputTokens", 70}, {"outputTokens", 7}});

  CHECK(p.server.seen()[0]["authorization"] == "Bearer sk-oa");
  const auto first = p.body(0);
  CHECK(first["messages"][0] == json{{"role", "system"}, {"content", "You help with orders."}});
  CHECK(first["tools"][0]["function"]["parameters"]["properties"].contains("order"));
  const auto msgs = p.body(1)["messages"];
  REQUIRE(msgs.size() == 5);  // system, user, assistant, tool, tool
  CHECK(msgs[2]["tool_calls"][1]["function"]["arguments"] == R"({"order":2})");
  CHECK(msgs[3]["tool_call_id"] == "c1");
  CHECK(msgs[4]["tool_call_id"] == "c2");
}

TEST_CASE("aiAgent: ollama stops at maxIterations", "[agent]") {
  Provider p{.replies = {
                 {{"message",
                   {{"role", "assistant"},
                    {"content", ""},
                    {"tool_calls",
                     {{{"function", {{"name", "lookup_order"}, {"arguments", {{"order", 1}}}}}}}}}},
                  {"prompt_eval_count", 5},
                  {"eval_count", 2}}}};
  Agent a;
  auto params = base_params("ollama", p.server.url());
  params["maxIterations"] = 3;
  CHECK_THROWS_WITH(a.run(params), ContainsSubstring("maxIterations (3)"));
  CHECK(p.server.seen().size() == 3);
  CHECK(a.ran.size() == 3);
  const auto msgs = p.body(1)["messages"];
  CHECK(msgs[2]["tool_calls"][0]["function"]["arguments"] == json{{"order", 1}});
  CHECK(msgs[3] == json{{"role", "tool"},
                        {"content", R"([{"order":1,"status":"shipped"}])"},
                        {"tool_name", "lookup_order"}});

  // The token cap stops it too.
  params["maxIterations"] = 10;
  params["maxTotalTokens"] = 10;
  CHECK_THROWS_WITH(a.run(params), ContainsSubstring("maxTotalTokens (10): used 14"));
}

TEST_CASE("aiAgent: a failing, slow or unknown tool goes back to the model as an error",
          "[agent]") {
  Provider p{
      .replies = {
          anthropic(
              {{{"type", "tool_use"}, {"id", "a"}, {"name", "broken"}, {"input", json::object()}},
               {{"type", "tool_use"}, {"id", "b"}, {"name", "slow"}, {"input", json::object()}},
               {{"type", "tool_use"}, {"id", "c"}, {"name", "nope"}, {"input", json::object()}},
               {{"type", "tool_use"}, {"id", "d"}, {"name", "slow"}, {"input", "not an object"}}}),
          anthropic({{{"type", "text"}, {"text", "Sorry, try later."}}})}};
  Agent a;
  auto params = base_params("anthropic", p.server.url());
  params["tools"] = {{{"workflowId", "broken"}}, {{"workflowId", "slow"}}};
  params["toolTimeoutMs"] = 50;
  const auto j = a.run(params).at("main").at(0).json;

  CHECK(j["text"] == "Sorry, try later.");
  CHECK(j["toolCalls"][0]["error"] == "database is down");
  CHECK(j["toolCalls"][1]["error"] == "timed out after 50 ms");
  CHECK(j["toolCalls"][2]["error"] == "no tool is named \"nope\"");
  CHECK(j["toolCalls"][3]["error"] == "the arguments are not a JSON object");
  CHECK(a.ran.size() == 2);  // the last two never ran
  const auto results = p.body(1)["messages"][2]["content"];
  REQUIRE(results.size() == 4);
  for (const auto& r : results) CHECK(r["is_error"] == true);
  CHECK(results[0]["content"] == "Error: database is down");
  // Tools without a name take their workflow's.
  CHECK(p.body(0)["tools"][0]["name"] == "broken");
}

TEST_CASE("aiAgent: sessionId keeps the conversation in a data table", "[agent]") {
  namespace fs = std::filesystem;
  const auto dir =
      fs::temp_directory_path() / ("sutra-agent-" + std::to_string(std::random_device{}()));
  {
    storage::Database db{dir};
    storage::Writer writer{db.writer()};
    DataTables tables{db, writer};
    Provider p{.replies = {anthropic({{{"type", "text"}, {"text", "Hi Ada."}}}),
                           anthropic({{{"type", "text"}, {"text", "You are Ada."}}})}};
    Agent a;
    a.tables = &tables;
    auto params = base_params("anthropic", p.server.url());
    params["sessionId"] = "user-1";
    params["prompt"] = "I am Ada.";
    CHECK(a.run(params).at("main").at(0).json["sessionId"] == "user-1");
    params["prompt"] = "Who am I?";
    CHECK(a.run(params).at("main").at(0).json["text"] == "You are Ada.");

    const auto msgs = p.body(1)["messages"];
    REQUIRE(msgs.size() == 3);
    CHECK(msgs[0]["content"] == "I am Ada.");
    CHECK(msgs[1]["content"][0]["text"] == "Hi Ada.");
    CHECK(msgs[2]["content"] == "Who am I?");
    CHECK(tables.get("agent memory")["rowCount"] == 1);
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}
