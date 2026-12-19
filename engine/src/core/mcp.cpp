#include "core/mcp.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <stdexcept>
#include <string_view>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra::mcp {

namespace {

using json = nlohmann::json;

constexpr auto kProtocol = "2025-06-18";
constexpr std::int64_t kMaxBytes = 16 << 20;
constexpr int kMaxPages = 100;

// The JSON-RPC response to request `id` in an SSE body: events are "data:" lines up to a blank
// line; requests and notifications the server interleaves are skipped.
json from_sse(std::string_view body, std::int64_t id) {
  std::string data;
  const auto event = [&]() -> json {
    auto m = json::parse(data, nullptr, false);
    data.clear();
    return m.is_object() && m.value("id", json()) == id ? m : json();
  };
  while (!body.empty()) {
    const auto nl = body.find('\n');
    auto line = body.substr(0, nl);
    body = nl == std::string_view::npos ? std::string_view{} : body.substr(nl + 1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.empty()) {
      if (auto m = event(); !m.is_null()) return m;
    } else if (line.starts_with("data:")) {
      line.remove_prefix(line.starts_with("data: ") ? 6 : 5);
      if (!data.empty()) data += '\n';
      data += line;
    }
  }
  if (auto m = event(); !m.is_null()) return m;  // the stream ended without a blank line
  throw std::runtime_error("the MCP server's event stream has no response");
}

}  // namespace

Client::Client(const std::string& credential_id, NodeContext& ctx,
               std::chrono::milliseconds timeout)
    : ctx_(ctx) {
  if (credential_id.empty()) throw std::runtime_error("an mcpServer credential is required");
  if (!ctx.credential)
    throw std::runtime_error("credentials need the vault: run under sutra serve");
  const auto c = ctx.credential(credential_id, "");
  if (c.value("type", "") != "mcpServer")
    throw std::runtime_error("credential \"" + credential_id + "\" is " + c.value("type", "") +
                             ", not mcpServer");
  const auto& d = c["data"];
  const auto field = [&](const char* k) { return d.value(k, ""); };
  if (field("url").empty()) throw std::runtime_error("the mcpServer credential has no url");
  http_ = {{"url", field("url")},
           {"headers", json::object()},
           {"timeoutMs", timeout.count()},
           {"maxResponseBytes", kMaxBytes}};
  if (!field("oauth2Credential").empty())
    http_["auth"] = {{"type", "credential"}, {"credential", field("oauth2Credential")}};
  else if (!field("headerValue").empty())
    http_["headers"][field("headerName").empty() ? "Authorization" : field("headerName")] =
        field("headerValue");
}

json Client::rpc(const std::string& method, json params, std::stop_token stop, bool notify) {
  json msg = {{"jsonrpc", "2.0"}, {"method", method}};
  if (!params.is_null()) msg["params"] = std::move(params);
  const auto id = next_id_++;
  if (!notify) msg["id"] = id;
  json p = http_;
  p["method"] = "POST";
  p["bodyType"] = "json";
  p["body"] = std::move(msg);
  p["responseFormat"] = "text";
  p["fullResponse"] = true;
  p["headers"]["Accept"] = "application/json, text/event-stream";
  if (!session_.empty()) p["headers"]["Mcp-Session-Id"] = session_;
  if (!version_.empty()) p["headers"]["MCP-Protocol-Version"] = version_;
  // ponytail: the whole response is buffered, so a server that keeps its SSE stream open after
  // the answer holds us until timeoutMs; read events as they arrive if one does that.
  const auto res = http_send(std::move(p), ctx_, stop);
  if (const auto s = res["headers"].value("mcp-session-id", ""); !s.empty()) session_ = s;
  if (notify) return {};
  const auto& body = res["body"].get_ref<const std::string&>();
  const auto type = res["headers"].value("content-type", "");
  json reply;
  if (type.starts_with("text/event-stream")) {
    reply = from_sse(body, id);
  } else {
    reply = json::parse(body, nullptr, false);
    if (!reply.is_object()) throw std::runtime_error("the MCP server's answer is not JSON-RPC");
  }
  if (reply.contains("error")) {
    const auto& e = reply["error"];
    throw std::runtime_error("MCP " + method + ": " +
                             (e.is_object() ? e.value("message", e.dump()) : e.dump()));
  }
  if (!reply.contains("result")) throw std::runtime_error("MCP " + method + ": no result");
  return reply["result"];
}

void Client::connect(std::stop_token stop) {
  if (connected_) return;
  const auto r = rpc("initialize",
                     {{"protocolVersion", kProtocol},
                      {"capabilities", json::object()},
                      {"clientInfo", {{"name", "sutra"}, {"version", SUTRA_VERSION}}}},
                     stop);
  version_ = r.value("protocolVersion", kProtocol);
  rpc("notifications/initialized", nullptr, stop, true);
  connected_ = true;
}

json Client::tools(std::stop_token stop) {
  connect(stop);
  json out = json::array();
  std::string cursor;
  for (int page = 0; page < kMaxPages; ++page) {
    const auto r =
        rpc("tools/list", cursor.empty() ? json::object() : json{{"cursor", cursor}}, stop);
    for (const auto& t : r.value("tools", json::array())) out.push_back(t);
    cursor = r.value("nextCursor", "");
    if (cursor.empty()) break;
  }
  return out;
}

json Client::call(const std::string& name, const json& arguments, std::stop_token stop) {
  connect(stop);
  return rpc("tools/call", {{"name", name}, {"arguments", arguments}}, stop);
}

std::string text_of(const json& result) {
  std::string out;
  for (const auto& block : result.value("content", json::array())) {
    if (!out.empty()) out += '\n';
    out += block.value("type", "") == "text" ? block.value("text", "") : block.dump();
  }
  if (out.empty() && result.contains("structuredContent")) out = result["structuredContent"].dump();
  return out;
}

std::string tool_name(std::string s) {
  for (auto& c : s)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') c = '_';
  if (s.size() > 64) s.resize(64);
  return s;
}

}  // namespace sutra::mcp

namespace sutra {

Outputs mcp_node(NodeContext& ctx, std::stop_token stop) {
  using json = nlohmann::json;
  static const Items kNone;
  const Items& in = ctx.inputs.empty() ? kNone : ctx.inputs[0];
  expr::Resolver r{ctx, stop};
  Outputs out{{"main", {}}};
  std::optional<mcp::Client> client;  // one session for every item
  for (std::size_t i = 0; i < std::max<std::size_t>(1, in.size()); ++i) {
    const Item item = i < in.size() ? in[i] : Item{};
    const json p = r.resolve(ctx.parameters, item, i);
    if (!client) client.emplace(p.value("credential", ""), ctx);
    const auto paired = PairedItem{.item = static_cast<int>(i), .input = 0};
    const auto op = p.value("operation", "callTool");
    if (op == "listTools") {
      for (auto& t : client->tools(stop))
        out["main"].push_back({.json = std::move(t), .binary = {}, .paired = paired});
      break;  // the list does not depend on the item
    }
    if (op != "callTool") throw std::runtime_error("operation must be listTools or callTool");
    const auto tool = p.value("tool", "");
    if (tool.empty()) throw std::runtime_error("tool is required");
    auto args = p.value("arguments", json::object());
    if (args.is_null()) args = json::object();
    if (!args.is_object()) throw std::runtime_error("arguments must be an object");
    auto res = client->call(tool, args, stop);
    if (res.value("isError", false))
      throw std::runtime_error("tool " + tool + " failed: " + mcp::text_of(res));
    json o = {{"text", mcp::text_of(res)}, {"content", res.value("content", json::array())}};
    if (res.contains("structuredContent")) o["structuredContent"] = res["structuredContent"];
    out["main"].push_back({.json = std::move(o), .binary = {}, .paired = paired});
  }
  return out;
}

}  // namespace sutra
