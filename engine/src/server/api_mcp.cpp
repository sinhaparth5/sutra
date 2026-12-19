// /mcp (#96): sutra as an MCP server, so Claude Code, Cursor and the like list and run workflows.
// /settings/mcp: its tokens and the read-only tools switch.
#include <format>
#include <set>
#include <string>

#include "api_internal.hpp"
#include "core/executor.hpp"
#include "core/mcp.hpp"

namespace sutra::server {

using namespace detail;

namespace {

constexpr auto kReadTools = "mcp.readTools";
// Versions we speak; an unknown request gets the newest and the client decides.
constexpr std::string_view kVersions[] = {"2025-11-25", "2025-06-18", "2025-03-26"};

WebhookReply rpc_reply(const json& j, unsigned status = 200) {
  return {.status = status, .content_type = "application/json", .headers = {}, .body = j.dump()};
}
json rpc_result(const json& id, json result) {
  return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}
json rpc_error(const json& id, int code, std::string message) {
  return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}
json tool_text(std::string text, bool error) {
  return {{"content", {{{"type", "text"}, {"text", std::move(text)}}}}, {"isError", error}};
}

struct WorkflowTool {
  std::string workflow_id, trigger_id;
  json spec;  // {name, description, inputSchema}
  Workflow wf;
};

}  // namespace

bool Api::mcp_read_tools() {
  auto r = db_.read();
  auto s = r->query("SELECT value FROM settings WHERE key = ?");
  s.bind(std::string{kReadTools});
  return s.step() && s.text(0) == "1";
}

ApiResponse Api::get_mcp_settings(const Req&) {
  json tokens = json::array();
  auto r = db_.read();
  auto s = r->query("SELECT id, name, created_at FROM tokens WHERE scope = 'mcp' ORDER BY id");
  while (s.step())
    tokens.push_back({{"id", s.text(0)}, {"name", s.text(1)}, {"createdAt", text_or_null(s, 2)}});
  return reply({{"readTools", mcp_read_tools()}, {"tokens", std::move(tokens)}});
}

// {readTools: boolean}
ApiResponse Api::put_mcp_settings(const Req& rq) {
  const auto b = parse_body(rq.body);
  if (!b.contains("readTools") || !b["readTools"].is_boolean())
    throw HttpError{400, "bad_request", "\"readTools\" must be a boolean"};
  const std::string v = b["readTools"].get<bool>() ? "1" : "0";
  writer_
      .submit([&](storage::Connection& w) {
        w.query(
             "INSERT INTO settings(key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value "
             "= excluded.value")
            .bind(std::string{kReadTools}, v)
            .run();
      })
      .get();
  return get_mcp_settings(rq);
}

// {name} -> {id, name, token}: the token is shown only here.
ApiResponse Api::create_mcp_token(const Req& rq) {
  const auto b = parse_body(rq.body);
  const auto name = b.value("name", json("")).is_string() ? b.value("name", "") : "";
  if (name.empty() || name.size() > 100)
    throw HttpError{400, "bad_request", "\"name\" must be 1 to 100 characters"};
  const auto [id, token] =
      writer_.submit([&](storage::Connection& w) { return Auth::create_token(w, name, "mcp"); })
          .get();
  return reply({{"id", id}, {"name", name}, {"token", token}}, 201);
}

ApiResponse Api::delete_mcp_token(const Req& rq) {
  const auto& id = rq.seg[3];
  write(writer_, "token", [&](storage::Connection& w) {
    w.query("DELETE FROM tokens WHERE id = ? AND scope = 'mcp'").bind(id).run();
    auto s = w.query("SELECT changes()");
    s.step();
    return s.int64(0) ? 0 : 404;
  });
  return no_content();
}

// POST /mcp: JSON-RPC over Streamable HTTP, answered as plain JSON (no SSE stream, no sessions:
// every request stands alone). Only an MCP token gets in, never a cookie or an API token.
void Api::mcp(std::string_view method, const json& headers, std::string_view body,
              const WebhookDone& done) {
  const auto header = [&](const char* n) {
    return headers.contains(n) && headers[n].is_string() ? headers[n].get<std::string>() : "";
  };
  // DNS rebinding: a browser page may only reach us from our own origin.
  if (const auto origin = header("origin"); !origin.empty()) {
    const auto scheme = origin.find("://");
    if (scheme == origin.npos || origin.substr(scheme + 3) != header("host"))
      return done(rpc_reply(rpc_error(nullptr, -32000, "cross-origin requests are refused"), 403));
  }
  const auto auth = header("authorization");
  bool ok = false;
  if (auth.starts_with("Bearer ")) {
    auto r = db_.read();
    ok = Auth::token_ok(*r, std::string_view{auth}.substr(7), "mcp");
  }
  if (!ok) {
    auto res = rpc_reply(
        rpc_error(nullptr, -32001, "send an MCP token (Settings > MCP server) as a bearer token"),
        401);
    res.headers["www-authenticate"] = "Bearer";
    return done(std::move(res));
  }
  if (method != "POST") {
    auto res =
        rpc_reply(rpc_error(nullptr, -32000, "only POST; this server sends no streams"), 405);
    res.headers["allow"] = "POST";
    return done(std::move(res));
  }

  const auto in = json::parse(body, nullptr, false);
  if (in.is_discarded()) return done(rpc_reply(rpc_error(nullptr, -32700, "parse error"), 400));
  if (!in.is_object() || in.value("jsonrpc", "") != "2.0" || !in.contains("method") ||
      !in["method"].is_string())
    return done(rpc_reply(rpc_error(in.value("id", json()), -32600, "invalid request"), 400));
  // A notification (no id) gets no answer.
  if (!in.contains("id"))
    return done({.status = 202, .content_type = "", .headers = {}, .body = ""});
  const auto& id = in["id"];
  const auto& name = in["method"].get_ref<const std::string&>();
  const auto params = in.value("params", json::object());

  // The exposed workflows, as tools; then the read-only ones when switched on.
  // ponytail: parses every workflow on each list and call; cache by updated_at if there are
  // thousands.
  const auto workflow_tools = [&] {
    std::vector<WorkflowTool> out;
    std::set<std::string> names{"list_workflows", "get_execution"};
    auto r = db_.read();
    auto s = r->query("SELECT id, definition_json FROM workflows ORDER BY name, id");
    while (s.step()) {
      Workflow wf;
      try {
        wf = parse_workflow(s.text(1));
      } catch (const std::exception&) {
        continue;
      }
      for (const auto& n : wf.nodes) {
        if (n.type != "executeWorkflowTrigger" || n.disabled ||
            n.parameters.value("exposeViaMcp", json(false)) != json(true))
          continue;
        const std::string wid{s.text(0)};
        auto tool = mcp::tool_name(wf.name.empty() ? "workflow" : wf.name);
        if (names.contains(tool))
          tool = mcp::tool_name(tool.substr(0, 55) + "_" + wid.substr(wid.size() - 8));
        names.insert(tool);
        auto schema = n.parameters.value("inputSchema", json::object());
        if (!schema.is_object()) schema = json::object();
        schema["type"] = "object";
        auto desc = n.parameters.value("description", json(""));
        out.push_back(
            {.workflow_id = wid,
             .trigger_id = n.id,
             .spec = {{"name", tool},
                      {"description", desc.is_string() && !desc.get<std::string>().empty()
                                          ? desc
                                          : json("Runs the sutra workflow \"" + wf.name + "\".")},
                      {"inputSchema", std::move(schema)}},
             .wf = wf});
        break;
      }
    }
    return out;
  };

  try {
    if (name == "initialize") {
      const auto asked = params.value("protocolVersion", json(""));
      const auto known = std::ranges::find(
          kVersions, asked.is_string() ? asked.get<std::string>() : std::string{});
      return done(rpc_reply(
          rpc_result(id, {{"protocolVersion", known != std::end(kVersions) ? *known : kVersions[0]},
                          {"capabilities", {{"tools", {{"listChanged", false}}}}},
                          {"serverInfo", {{"name", "sutra"}, {"version", SUTRA_VERSION}}}})));
    }
    if (name == "ping") return done(rpc_reply(rpc_result(id, json::object())));
    if (name == "tools/list") {
      json tools = json::array();
      for (auto& t : workflow_tools()) tools.push_back(std::move(t.spec));
      if (mcp_read_tools()) {
        tools.push_back({{"name", "list_workflows"},
                         {"description", "Lists the workflows on this sutra server."},
                         {"inputSchema", {{"type", "object"}}}});
        json schema = {{"type", "object"},
                       {"properties", {{"id", {{"type", "string"}}}}},
                       {"required", {"id"}}};
        tools.push_back(
            {{"name", "get_execution"},
             {"description", "Reads one execution of a workflow: status, error and node runs."},
             {"inputSchema", std::move(schema)}});
      }
      return done(rpc_reply(rpc_result(id, {{"tools", std::move(tools)}})));
    }
    if (name != "tools/call") return done(rpc_reply(rpc_error(id, -32601, "no method " + name)));

    const auto tool = params.value("name", json(""));
    const auto args = params.value("arguments", json::object());
    if (!tool.is_string() || !args.is_object())
      return done(rpc_reply(rpc_error(id, -32602, "tools/call needs a name and object arguments")));
    const auto& t = tool.get_ref<const std::string&>();
    if ((t == "list_workflows" || t == "get_execution") && mcp_read_tools()) {
      if (t == "get_execution" && !args.value("id", json()).is_string())
        return done(rpc_reply(rpc_result(id, tool_text("id must be a string", true))));
      try {
        auto res = t == "list_workflows"
                       ? route("GET", "/workflows", "limit=200", "")
                       : route("GET", "/executions/" + args["id"].get<std::string>(), "", "");
        return done(rpc_reply(rpc_result(id, tool_text(res.body, false))));
      } catch (const HttpError& e) {
        return done(rpc_reply(rpc_result(id, tool_text(e.what(), true))));
      }
    }
    auto tools = workflow_tools();
    const auto hit =
        std::ranges::find_if(tools, [&](const auto& w) { return w.spec["name"] == t; });
    if (hit == tools.end()) return done(rpc_reply(rpc_error(id, -32602, "no tool named " + t)));
    // ponytail: recorded as a webhook run (the executions.mode CHECK has no "mcp"); add the mode
    // with a migration if the list should tell them apart.
    ExecutionRequest req{
        .info = {.id = "", .workflow_id = hit->workflow_id, .mode = "webhook", .workflow_name = ""},
        .start = hit->trigger_id,
        .trigger_items = Items{Item{.json = args, .binary = {}, .paired = {}}},
        .pinned = {},
        .respond = {}};
    const bool queued =
        queue_.submit(std::move(hit->wf), req, [done, id](const ExecutionResult& r) {
          if (r.status != "SUCCESS")
            return done(rpc_reply(rpc_result(
                id, tool_text(std::format("The workflow {}: {} (execution {})",
                                          r.status == "CANCELED" ? "was canceled" : "failed",
                                          r.error, r.id),
                              true))));
          json items = json::array();
          for (const auto& it : final_items(r)) items.push_back(it.json);
          done(rpc_reply(rpc_result(id, tool_text(items.dump(), false))));
        });
    if (!queued)
      done(rpc_reply(rpc_result(id, tool_text("The server is busy. Try again shortly.", true))));
  } catch (const std::exception& e) {
    log::error("mcp {}: {}", name, e.what());
    done(rpc_reply(rpc_error(id, -32603, "internal error")));
  }
}

}  // namespace sutra::server
