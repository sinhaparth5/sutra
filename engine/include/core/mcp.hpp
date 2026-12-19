#pragma once

#include <chrono>
#include <cstdint>
#include <stop_token>
#include <string>

#include <nlohmann/json.hpp>

#include "core/runner.hpp"

namespace sutra::mcp {

// A Model Context Protocol client (#95) on the Streamable HTTP transport: JSON-RPC 2.0 POSTed to
// the server's URL, answered with JSON or an SSE stream. Connects (initialize, then
// notifications/initialized) on first use and keeps the server's Mcp-Session-Id. Not thread-safe:
// one client per node run.
//
// The server is an `mcpServer` credential {url, headerName (default Authorization), headerValue
// (sent as-is, e.g. "Bearer ..."), oauth2Credential (id of an oauth2 credential whose access token
// is sent as a bearer token, refreshed like the HTTP node's)}.
// ponytail: HTTP only; a stdio server would need a child process with pipes. Upgrade path: spawn
// it like executeCommand (process group, reaped on stop) and speak the same JSON-RPC over stdio.
class Client {
 public:
  Client(const std::string& credential_id, NodeContext& ctx,
         std::chrono::milliseconds timeout = std::chrono::seconds{60});

  // tools/list, every page: [{name, description, inputSchema, ...}].
  nlohmann::json tools(std::stop_token stop = {});
  // tools/call -> the CallToolResult {content: [...], structuredContent?, isError?}. Throws on a
  // protocol or transport error; a tool that failed is isError: true, not a throw.
  nlohmann::json call(const std::string& name, const nlohmann::json& arguments,
                      std::stop_token stop = {});

 private:
  nlohmann::json rpc(const std::string& method, nlohmann::json params, std::stop_token stop,
                     bool notify = false);
  void connect(std::stop_token stop);

  NodeContext& ctx_;
  nlohmann::json http_;  // httpRequest-style parameters: url, headers, auth, timeoutMs
  std::string session_, version_;
  std::int64_t next_id_ = 1;
  bool connected_ = false;
};

// A CallToolResult's content as text for a model or a log: text blocks as they are, others as
// JSON, one per line; structuredContent when there is no content.
std::string text_of(const nlohmann::json& result);

// A tool name from any text: letters, digits, _ and - (what Anthropic and OpenAI accept), at most
// 64; anything else becomes _.
std::string tool_name(std::string s);

}  // namespace sutra::mcp
