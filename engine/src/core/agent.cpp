// aiAgent (#94): an LLM that calls tools in a loop, model -> tool calls -> results -> model, until
// it answers. Tools are stored workflows run synchronously through ctx.run_workflow; the loop
// lives inside one node run, so the graph needs no back edges.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>

#include "core/data_tables.hpp"
#include "core/llm.hpp"
#include "core/mcp.hpp"
#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra {

namespace {

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxToolResult = 32 * 1024;  // characters of a tool result sent back
constexpr std::size_t kMemoryMessages = 50;        // messages kept per session

std::int64_t int_param(const json& p, const char* key, std::int64_t fallback, std::int64_t min) {
  const auto v = p.value(key, json(fallback));
  if (!v.is_number_integer() || v.get<std::int64_t>() < min)
    throw std::runtime_error(std::string{key} + " must be an integer >= " + std::to_string(min));
  return v.get<std::int64_t>();
}

std::string str_param(const json& p, const char* key) {
  const auto v = p.value(key, json(""));
  if (v.is_null()) return "";
  if (!v.is_string()) throw std::runtime_error(std::string{key} + " must be a string");
  return v.get<std::string>();
}

// Letters, digits, _ and - (what Anthropic and OpenAI accept), at most 64.
std::string tool_name(std::string s) {
  for (auto& c : s)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') c = '_';
  if (s.size() > 64) s.resize(64);
  return s;
}

struct Tool {
  std::string workflow_id;        // a workflow tool, or
  mcp::Client* server = nullptr;  // an MCP server's tool named `remote`
  std::string remote;
  json spec;  // {name, description, inputSchema}
};

// The tools as the model sees them: name and description from the entry or the workflow, input
// schema from the workflow's executeWorkflowTrigger (any object when it has none); then each MCP
// server's tools (only those in its `tools` list, when it has one), as the server describes them.
// `servers` keeps the MCP sessions for the node run.
std::vector<Tool> tools_of(const json& p, NodeContext& ctx,
                           std::vector<std::unique_ptr<mcp::Client>>& servers,
                           std::chrono::milliseconds timeout, std::stop_token stop) {
  std::vector<Tool> out;
  std::set<std::string> names;
  const auto list = p.value("tools", json::array());
  if (!list.is_array()) throw std::runtime_error("tools must be a list");
  for (const auto& t : list) {
    const auto id = str_param(t, "workflowId");
    if (id.empty()) throw std::runtime_error("every tool needs a workflowId");
    if (!ctx.workflow)
      throw std::runtime_error("tools need sutra serve (no stored workflows here)");
    const Workflow wf = ctx.workflow(id);
    json schema = {{"type", "object"}};
    for (const auto& n : wf.nodes)
      if (n.type == "executeWorkflowTrigger" && n.parameters.contains("inputSchema") &&
          n.parameters["inputSchema"].is_object())
        schema = n.parameters["inputSchema"];
    auto name = tool_name(str_param(t, "name").empty() ? wf.name : str_param(t, "name"));
    if (name.empty()) name = "tool_" + std::to_string(out.size() + 1);
    if (!names.insert(name).second) throw std::runtime_error("two tools are named " + name);
    auto description = str_param(t, "description");
    if (description.empty()) description = "Runs the workflow \"" + wf.name + "\".";
    out.push_back(
        {.workflow_id = id,
         .server = nullptr,
         .remote = {},
         .spec = {{"name", name}, {"description", description}, {"inputSchema", schema}}});
  }
  const auto mcp_list = p.value("mcpServers", json::array());
  if (!mcp_list.is_array()) throw std::runtime_error("mcpServers must be a list");
  for (const auto& s : mcp_list) {
    const auto pick = s.value("tools", json::array());
    servers.push_back(std::make_unique<mcp::Client>(str_param(s, "credential"), ctx, timeout));
    for (const auto& t : servers.back()->tools(stop)) {
      const auto remote = t.value("name", "");
      if (!pick.empty() && std::ranges::find(pick, json(remote)) == pick.end()) continue;
      auto schema = t.value("inputSchema", json::object());
      if (!schema.is_object()) schema = json::object();
      schema["type"] = "object";
      const auto name = tool_name(remote);
      if (!names.insert(name).second) throw std::runtime_error("two tools are named " + name);
      out.push_back({.workflow_id = {},
                     .server = servers.back().get(),
                     .remote = remote,
                     .spec = {{"name", name},
                              {"description", t.value("description", "")},
                              {"inputSchema", std::move(schema)}}});
    }
  }
  return out;
}

// Runs one tool call: {content for the model, isError, output for the trace}. Failures, timeouts
// and bad arguments come back as error results for the model to handle, never as a node error.
json call_tool(const std::vector<Tool>& tools, const json& call, NodeContext& ctx,
               std::chrono::milliseconds timeout, std::stop_token stop) {
  const auto name = call.value("name", "");
  const auto tool =
      std::ranges::find_if(tools, [&](const Tool& t) { return t.spec["name"] == name; });
  const auto fail = [](std::string msg) {
    return json{{"content", "Error: " + msg}, {"isError", true}, {"error", std::move(msg)}};
  };
  if (tool == tools.end()) return fail("no tool is named \"" + name + "\"");
  if (!call["input"].is_object()) return fail("the arguments are not a JSON object");
  // The tool's own stop: the node's, or the timeout, whichever comes first.
  std::stop_source own;
  const std::stop_callback link{stop, [&] { own.request_stop(); }};
  const std::jthread timer{[&own, timeout](std::stop_token t) {
    if (!interrupted(t, timeout)) own.request_stop();
  }};
  try {
    if (tool->server) {
      auto res = tool->server->call(tool->remote, call["input"], own.get_token());
      auto content = mcp::text_of(res);
      if (content.size() > kMaxToolResult) content = content.substr(0, kMaxToolResult) + "…(cut)";
      if (res.value("isError", false)) return fail(content);
      return {{"content", std::move(content)}, {"isError", false}, {"output", std::move(res)}};
    }
    Items in{Item{.json = call["input"], .binary = {}, .paired = {}}};
    const auto items = ctx.run_workflow(tool->workflow_id, std::move(in), own.get_token(), true);
    json output = json::array();
    for (const auto& it : items) output.push_back(it.json);
    auto content = output.dump();
    // ponytail: a long result is cut at kMaxToolResult characters; summarize or page it if
    // tools start returning whole tables.
    if (content.size() > kMaxToolResult) content = content.substr(0, kMaxToolResult) + "…(cut)";
    return {{"content", std::move(content)}, {"isError", false}, {"output", std::move(output)}};
  } catch (const std::exception& e) {
    if (!stop.stop_requested() && own.stop_requested())
      return fail("timed out after " + std::to_string(timeout.count()) + " ms");
    return fail(e.what());
  }
}

// Memory: one row per sessionId in a Data Table {sessionId (unique), messages (json)}, made on
// first use when the table does not exist yet.
void ensure_memory_table(DataTables& t, const std::string& table) {
  try {
    t.get(table);
  } catch (const DataTableError& e) {
    if (e.status != 404) throw;
    try {
      t.create({{"name", table},
                {"columns",
                 {{{"name", "sessionId"}, {"type", "string"}, {"unique", true}},
                  {{"name", "messages"}, {"type", "json"}}}}});
    } catch (const DataTableError& e2) {
      if (e2.status != 409) throw;  // another run made it first
    }
  }
}

// The newest kMemoryMessages, starting at a user message so no tool result loses its call.
json trimmed(json messages) {
  std::size_t from = messages.size() > kMemoryMessages ? messages.size() - kMemoryMessages : 0;
  while (from < messages.size() && messages[from].value("role", "") != "user") ++from;
  return json(messages.begin() + static_cast<std::ptrdiff_t>(from), messages.end());
}

}  // namespace

Outputs ai_agent(NodeContext& ctx, std::stop_token stop) {
  static const Items kNone;
  const Items& in = ctx.inputs.empty() ? kNone : ctx.inputs[0];
  expr::Resolver r{ctx, stop};
  Outputs out{{"main", {}}};
  for (std::size_t i = 0; i < std::max<std::size_t>(1, in.size()); ++i) {
    const Item item = i < in.size() ? in[i] : Item{};
    const json p = r.resolve(ctx.parameters, item, i);

    llm::Config cfg{.provider = p.value("provider", "anthropic"),
                    .base_url = str_param(p, "baseUrl"),
                    .api_key = "",
                    .model = str_param(p, "model"),
                    .system = str_param(p, "systemPrompt"),
                    .max_tokens = int_param(p, "maxTokens", 1024, 1),
                    .temperature = {},
                    .timeout_ms = 120'000};
    if (cfg.model.empty()) throw std::runtime_error("model is required");
    if (p.contains("temperature") && !p["temperature"].is_null()) {
      if (!p["temperature"].is_number()) throw std::runtime_error("temperature must be a number");
      cfg.temperature = p["temperature"].get<double>();
    }
    if (cfg.provider == "anthropic" || cfg.provider == "openai") {
      const auto want = cfg.provider == "anthropic" ? "anthropicApiKey" : "openaiApiKey";
      const auto id = str_param(p, "credential");
      if (id.empty()) throw std::runtime_error(cfg.provider + " needs a " + want + " credential");
      if (!ctx.credential)
        throw std::runtime_error("credentials need the vault: run under sutra serve");
      const auto c = ctx.credential(id, "");
      if (c.value("type", "") != want)
        throw std::runtime_error("credential \"" + id + "\" is " + c.value("type", "") + ", not " +
                                 want);
      cfg.api_key = c["data"].value("token", "");
    } else if (cfg.provider != "ollama") {
      throw std::runtime_error("provider must be anthropic, openai or ollama");
    }
    const auto prompt = str_param(p, "prompt");
    if (prompt.empty()) throw std::runtime_error("prompt is required");
    const auto max_iterations = int_param(p, "maxIterations", 10, 1);
    const auto max_total = int_param(p, "maxTotalTokens", 100'000, 1);
    const std::chrono::milliseconds tool_timeout{int_param(p, "toolTimeoutMs", 60'000, 1)};
    std::vector<std::unique_ptr<mcp::Client>> servers;
    const auto tools = tools_of(p, ctx, servers, tool_timeout, stop);
    json specs = json::array();
    for (const auto& t : tools) specs.push_back(t.spec);

    // History: the session's stored conversation, or none.
    const auto session = str_param(p, "sessionId");
    auto table = str_param(p, "memoryTable");
    if (table.empty()) table = "agent memory";
    json history = json::array();
    if (!session.empty()) {
      if (!ctx.tables) throw std::runtime_error("memory (sessionId) needs sutra's database");
      ensure_memory_table(*ctx.tables, table);
      const auto rows = ctx.tables->find(table, "sessionId", session, 1);
      if (!rows.empty() && rows[0].value("messages", json()).is_array())
        history = rows[0]["messages"];
    }
    const auto first_new = history.size();
    history.push_back({{"role", "user"}, {"content", prompt}});

    json calls = json::array();
    std::int64_t in_tokens = 0, out_tokens = 0;
    std::string answer;
    for (std::int64_t iteration = 1;; ++iteration) {
      if (stop.stop_requested()) return {};  // the runner reports cancel / timeout
      if (iteration > max_iterations)
        throw std::runtime_error("no answer after maxIterations (" +
                                 std::to_string(max_iterations) + ") model calls");
      if (in_tokens + out_tokens >= max_total)
        throw std::runtime_error("no answer within maxTotalTokens (" + std::to_string(max_total) +
                                 "): used " + std::to_string(in_tokens + out_tokens));
      auto turn = llm::chat(cfg, history, specs, stop);
      in_tokens += turn.input_tokens;
      out_tokens += turn.output_tokens;
      const auto requested = turn.message["toolCalls"];
      history.push_back(std::move(turn.message));
      if (requested.empty()) {
        answer = history.back().value("content", "");
        break;
      }
      // ponytail: parallel tool calls run one after another; run them on threads if tools are
      // slow and independent.
      json results = json::array();
      for (const auto& c : requested) {
        const auto t0 = Clock::now();
        auto res = call_tool(tools, c, ctx, tool_timeout, stop);
        if (ctx.log)
          ctx.log(
              "iteration " + std::to_string(iteration) + ": " + c.value("name", "") +
              (res["isError"].get<bool>() ? " failed: " + res["error"].get<std::string>() : " ok"));
        json trace = {
            {"iteration", iteration},
            {"id", c["id"]},
            {"name", c["name"]},
            {"input", c["input"]},
            {"durationMs",
             std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()}};
        if (res["isError"].get<bool>())
          trace["error"] = res["error"];
        else
          trace["output"] = res["output"];
        calls.push_back(std::move(trace));
        results.push_back({{"id", c["id"]},
                           {"name", c["name"]},
                           {"content", res["content"]},
                           {"isError", res["isError"]}});
      }
      history.push_back({{"role", "tool"}, {"results", std::move(results)}});
    }

    if (!session.empty())
      ctx.tables->upsert(table, {{"sessionId", session}, {"messages", trimmed(history)}});

    Item o;
    o.json = {{"text", answer},
              {"toolCalls", std::move(calls)},
              {"iterations", (history.size() - first_new) / 2},
              {"usage", {{"inputTokens", in_tokens}, {"outputTokens", out_tokens}}}};
    if (!session.empty()) o.json["sessionId"] = session;
    o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
    out["main"].push_back(std::move(o));
  }
  return out;
}

}  // namespace sutra
