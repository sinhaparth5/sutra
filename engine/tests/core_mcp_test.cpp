#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <string>

#include "core/mcp.hpp"
#include "core/nodes.hpp"
#include "mock_server.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;

namespace {

// A Streamable HTTP MCP server: initialize answers JSON and opens session "s-1", tools/list has
// two pages (the second as SSE), tools/call answers SSE with a progress notification first.
// Tools: add {a, b} -> the sum, fail -> isError.
struct FakeMcp {
  std::atomic<int> calls{0};
  test::MockServer server{[this](const test::MockServer::Request& req,
                                 test::MockServer::Response& res) {
    namespace http = boost::beast::http;
    ++calls;
    const auto m = json::parse(req.body());
    const auto method = m["method"].get<std::string>();
    const auto sse = [&](const json& result) {
      res.set(http::field::content_type, "text/event-stream");
      res.body() =
          "event: message\ndata: " +
          json{{"jsonrpc", "2.0"},
               {"method", "notifications/progress"},
               {"params", {{"progress", 1}}}}
              .dump() +
          "\n\ndata: " + json{{"jsonrpc", "2.0"}, {"id", m["id"]}, {"result", result}}.dump() +
          "\n\n";
    };
    if (method == "initialize") {
      res.set("Mcp-Session-Id", "s-1");
      res.body() = json{{"jsonrpc", "2.0"},
                        {"id", m["id"]},
                        {"result",
                         {{"protocolVersion", "2025-03-26"},
                          {"capabilities", {{"tools", json::object()}}},
                          {"serverInfo", {{"name", "fake"}}}}}}
                       .dump();
    } else if (method == "notifications/initialized") {
      res.result(http::status::accepted);
      res.body() = "";
    } else if (method == "tools/list" && !m["params"].contains("cursor")) {
      res.body() = json{
          {"jsonrpc", "2.0"},
          {"id", m["id"]},
          {"result",
           {{"tools",
             {{{"name", "add"},
               {"description", "Adds two numbers."},
               {"inputSchema",
                {{"type", "object"},
                 {"properties", {{"a", {{"type", "number"}}}, {"b", {{"type", "number"}}}}},
                 {"required", {"a", "b"}}}}}}},
            {"nextCursor",
             "p2"}}}}.dump();
    } else if (method == "tools/list") {
      sse({{"tools", {{{"name", "fail"}, {"description", "Always fails."}}}}});
    } else if (method == "tools/call" && m["params"]["name"] == "add") {
      const auto& a = m["params"]["arguments"];
      sse({{"content",
            {{{"type", "text"}, {"text", std::to_string(a["a"].get<int>() + a["b"].get<int>())}}}},
           {"structuredContent", {{"sum", a["a"].get<int>() + a["b"].get<int>()}}}});
    } else if (method == "tools/call" && m["params"]["name"] == "fail") {
      sse({{"content", {{{"type", "text"}, {"text", "the backend is down"}}}}, {"isError", true}});
    } else {
      res.body() = json{{"jsonrpc", "2.0"},
                        {"id", m["id"]},
                        {"error", {{"code", -32602}, {"message", "unknown tool"}}}}
                       .dump();
    }
  }};
};

// mcp node context: credential "srv" is the fake server with a header, "sso" uses oauth2 "tok".
Outputs run(const FakeMcp& f, json params, Items in = {Item{}}) {
  Node node;
  const auto url = f.server.url("/mcp");
  NodeContext ctx{.node = node,
                  .inputs = {std::move(in)},
                  .parameters = std::move(params),
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential =
                      [url](const std::string& id, std::string_view) {
                        if (id == "tok")
                          return json{
                              {"id", id}, {"type", "oauth2"}, {"data", {{"accessToken", "at-1"}}}};
                        json d = {{"url", url}};
                        if (id == "srv") d.update({{"headerName", "X-Key"}, {"headerValue", "k1"}});
                        if (id == "sso") d["oauth2Credential"] = "tok";
                        return json{{"id", id}, {"type", "mcpServer"}, {"data", d}};
                      },
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  return mcp_node(ctx, {});
}

}  // namespace

TEST_CASE("mcp: listTools connects once and reads every page", "[mcp]") {
  FakeMcp f;
  const auto out = run(f, {{"credential", "srv"}, {"operation", "listTools"}}).at("main");
  REQUIRE(out.size() == 2);
  CHECK(out[0].json["name"] == "add");
  CHECK(out[0].json["inputSchema"]["required"] == json{"a", "b"});
  CHECK(out[1].json["name"] == "fail");

  const auto seen = f.server.seen();
  REQUIRE(seen.size() == 4);  // initialize, initialized, two pages
  CHECK(json::parse(seen[0].body())["params"]["protocolVersion"] == "2025-06-18");
  CHECK(seen[0]["X-Key"] == "k1");
  CHECK(std::string{seen[0]["Accept"]} == "application/json, text/event-stream");
  CHECK(seen[0]["Mcp-Session-Id"].empty());
  CHECK_FALSE(json::parse(seen[1].body()).contains("id"));  // a notification
  for (std::size_t i = 1; i < seen.size(); ++i) {
    CHECK(seen[i]["Mcp-Session-Id"] == "s-1");
    CHECK(seen[i]["MCP-Protocol-Version"] == "2025-03-26");  // what the server chose
  }
  CHECK(json::parse(seen[3].body())["params"]["cursor"] == "p2");
}

TEST_CASE("mcp: callTool per item over one session, SSE answers, tool errors fail", "[mcp]") {
  FakeMcp f;
  Items in{{.json = {{"x", 2}}, .binary = {}, .paired = {}},
           {.json = {{"x", 5}}, .binary = {}, .paired = {}}};
  const auto out = run(f,
                       {{"credential", "sso"},
                        {"tool", "add"},
                        {"arguments", {{"a", "{{ $json.x }}"}, {"b", 3}}}},
                       in)
                       .at("main");
  REQUIRE(out.size() == 2);
  CHECK(out[0].json["text"] == "5");
  CHECK(out[0].json["structuredContent"]["sum"] == 5);
  CHECK(out[1].json["text"] == "8");
  CHECK(out[1].paired->item == 1);
  const auto seen = f.server.seen();
  CHECK(seen.size() == 4);  // one initialize for both items
  CHECK(seen[0]["Authorization"] == "Bearer at-1");

  CHECK_THROWS_WITH(run(f, {{"credential", "srv"}, {"tool", "fail"}}),
                    ContainsSubstring("tool fail failed: the backend is down"));
  CHECK_THROWS_WITH(run(f, {{"credential", "tok"}, {"tool", "add"}}),
                    ContainsSubstring("not mcpServer"));
  CHECK_THROWS_WITH(run(f, {{"credential", "srv"}, {"tool", "add"}, {"arguments", "x"}}),
                    ContainsSubstring("arguments must be an object"));
}

TEST_CASE("mcp: a JSON-RPC error is the node's error", "[mcp]") {
  FakeMcp f;
  CHECK_THROWS_WITH(run(f, {{"credential", "srv"}, {"tool", "nope"}}),
                    ContainsSubstring("MCP tools/call: unknown tool"));
  CHECK(mcp::text_of({{"structuredContent", {{"a", 1}}}}) == R"({"a":1})");
  CHECK(mcp::text_of({{"content", {{{"type", "text"}, {"text", "hi"}}, {{"type", "image"}}}}}) ==
        "hi\n{\"type\":\"image\"}");
}

TEST_CASE("aiAgent: an MCP server's chosen tools are offered and called", "[mcp][agent]") {
  FakeMcp f;
  const auto anthropic = [](json content) {
    return json{{"content", std::move(content)},
                {"stop_reason", "end_turn"},
                {"usage", {{"input_tokens", 1}, {"output_tokens", 1}}}};
  };
  const std::vector<json> replies{
      anthropic(
          {{{"type", "tool_use"}, {"id", "t1"}, {"name", "add"}, {"input", {{"a", 2}, {"b", 2}}}}}),
      anthropic({{{"type", "text"}, {"text", "It is 4."}}})};
  std::atomic<std::size_t> n{0};
  test::MockServer model{[&](const auto&, auto& res) {
    res.body() = replies[std::min<std::size_t>(n++, replies.size() - 1)].dump();
  }};
  Node node;
  const auto url = f.server.url();
  NodeContext ctx{.node = node,
                  .inputs = {{Item{}}},
                  .parameters = {{"provider", "anthropic"},
                                 {"credential", "key"},
                                 {"model", "m"},
                                 {"prompt", "2+2?"},
                                 {"baseUrl", model.url()},
                                 {"mcpServers", {{{"credential", "srv"}, {"tools", {"add"}}}}}},
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential =
                      [url](const std::string& id, std::string_view) {
                        if (id == "key")
                          return json{{"type", "anthropicApiKey"}, {"data", {{"token", "sk"}}}};
                        return json{{"type", "mcpServer"}, {"data", {{"url", url}}}};
                      },
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  const auto out = ai_agent(ctx, {}).at("main");
  REQUIRE(out.size() == 1);
  CHECK(out[0].json["text"] == "It is 4.");
  CHECK(out[0].json["toolCalls"][0]["output"]["structuredContent"]["sum"] == 4);

  const auto first = json::parse(model.seen().at(0).body());
  REQUIRE(first["tools"].size() == 1);  // "fail" is not in the server's tools list
  CHECK(first["tools"][0]["name"] == "add");
  CHECK(first["tools"][0]["description"] == "Adds two numbers.");
  CHECK(first["tools"][0]["input_schema"]["required"] == json{"a", "b"});
  const auto result = json::parse(model.seen().at(1).body())["messages"][2]["content"][0];
  CHECK(result["content"] == "4");
  CHECK(result["is_error"] == false);
}
