// The editor's chat assistant (#104): the model proposes a whole workflow through one tool, and
// the engine only hands back proposals that parse and validate.
#include "core/assistant.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "core/node_types.hpp"
#include "core/validate.hpp"
#include "core/workflow.hpp"

namespace sutra::assistant {

namespace {

using json = nlohmann::json;

constexpr std::string_view kRules =
    R"(You are the workflow assistant of sutra, a workflow-automation server. The user describes what to automate; you build or change the workflow on their canvas.

To build or change the workflow, call propose_workflow with the COMPLETE new workflow (not a patch) and a one-sentence summary of what you changed. To answer a question or ask one back, reply in text without calling the tool. Never invent node types, parameters or credential ids.

Workflow JSON:
- {"version": 1, "name": "...", "nodes": [...], "edges": [...]}.
- Node: {"id", "name", "type", "parameters": {...}, "position": {"x", "y"}}. Ids and names are unique. Keep the ids of nodes you keep; give new nodes short new ids. Lay nodes out left to right, x 280 apart, branches 160 apart in y.
- Edge: {"source": <node id>, "sourcePort": <output port>, "target": <node id>, "targetPort": <input index, 0 unless merge>}.
- Ports: "main" for normal output; "true"/"false" from if; "case_0".."case_N" and "fallback" from switch (one case per rule); "discarded" from filter; "error" from any node with "onError": "errorPort".
- Every workflow starts at exactly one trigger node (manualTrigger when the user names no other) and nothing connects into a trigger. No cycles.
- Expressions: any string parameter may hold {{ JavaScript }}: $json is the current item, $node["Node name"].json the first item of an earlier node, $now the time. "{{ $json.total }}" keeps the type; "Total: {{ $json.total }}" makes text.
- A node that needs a credential takes "credential": "<id>" from the credentials listed below with the matching type; when none matches, leave it "" and tell the user to add one.
- if conditions (and switch rules[].conditions): {"left": "{{ $json.total }}", "operator": eq|ne|gt|gte|lt|lte|contains|notContains|startsWith|endsWith|regex|isEmpty|isNotEmpty|isTrue|isFalse|exists|notExists, "right": 100, "type": string|number|boolean|date}.
- Code nodes run JavaScript: "code" returns an array of objects, e.g. return $input.all().map(i => ({...i.json, ok: true})).
)";

// A short type for one parameter schema: string, integer, a|b|c, array of {a*, b}.
std::string type_of(const json& s) {
  if (s.contains("enum")) {
    std::string out;
    for (const auto& v : s["enum"]) out += (out.empty() ? "" : "|") + v.dump();
    return out;
  }
  const auto t = s.value("type", std::string{});
  if (t == "array" && s.contains("items")) {
    const auto& it = s["items"];
    if (!it.contains("properties")) return "array of " + type_of(it);
    std::string out;
    const auto req = it.value("required", json::array());
    for (const auto& [k, v] : it["properties"].items())
      out += (out.empty() ? "" : ", ") + k + (std::ranges::count(req, json(k)) ? "*" : "");
    return "array of {" + out + "}";
  }
  if (t.empty()) return "any";
  return s.contains("format") ? t + " (" + s["format"].get<std::string>() + " id)" : t;
}

// One line per node type: what it is, its ports, credential and parameters (* = required).
std::string catalog() {
  std::string out;
  for (const auto& t : builtin_registry().schemas()) {
    std::string line = "- " + t["type"].get<std::string>();
    if (t["trigger"] == true) line += " (trigger)";
    const auto about = t.value("description", t.value("displayName", std::string{}));
    if (!about.empty()) line += ": " + about;
    std::string ports;
    for (const auto& p : t["outputs"]) ports += (ports.empty() ? "" : ",") + p.get<std::string>();
    if (t["casePorts"] == true) ports += ",case_N";
    line += " | out " + ports;
    if (t["inputs"] != 1) line += " | inputs " + t["inputs"].dump();
    if (t.contains("credentialType")) line += " | credential " + t["credentialType"].dump();
    const auto& p = t["parameters"];
    const auto req = p.value("required", json::array());
    const auto props = p.value("properties", json::object());
    std::string params;
    for (const auto& [k, v] : props.items()) {
      if (k == "credential" && v.contains("credentialType")) {
        if (!t.contains("credentialType")) line += " | credential " + v["credentialType"].dump();
        continue;
      }
      params += (params.empty() ? "" : "; ") + k + (std::ranges::count(req, json(k)) ? "*" : "") +
                " " + type_of(v);
    }
    out += line + (params.empty() ? "" : " | params: " + params) + "\n";
  }
  return out;
}

const json& tools() {
  static const json t = json::array(
      {{{"name", "propose_workflow"},
        {"description",
         "Shows the user a new version of the whole workflow to apply to their canvas."},
        {"inputSchema",
         {{"type", "object"},
          {"properties",
           {{"summary", {{"type", "string"}, {"description", "One sentence: what changed."}}},
            {"definition", {{"type", "object"}, {"description", "The complete workflow JSON."}}}}},
          {"required", {"summary", "definition"}}}}}});
  return t;
}

// The definition the model sent as {definition (canonical), warnings}, or {errors}.
json check(const json& input) {
  const auto def = input.value("definition", json());
  if (!def.is_object())
    return {{"errors",
             {{{"severity", "error"}, {"path", ""}, {"message", "definition must be an object"}}}}};
  // The model may leave out the version; everything else must be right.
  auto d = def;
  if (!d.contains("version")) d["version"] = 1;
  const auto text = d.dump();
  const auto diags = validate_workflow(text);
  if (has_errors(diags)) return {{"errors", diagnostics_json(diags)}};
  auto canonical = json::parse(serialize_workflow(parse_workflow(text)));
  return json{{"definition", std::move(canonical)}, {"warnings", diagnostics_json(diags)}};
}

}  // namespace

std::string system_prompt(const json& definition, const json& credentials) {
  std::string creds;
  for (const auto& c : credentials)
    creds += "- " + c.value("id", "") + ": \"" + c.value("name", "") + "\" (" +
             c.value("type", "") + ")\n";
  const bool empty = !definition.is_object() || definition.value("nodes", json::array()).empty();
  return std::string{kRules} + "\nNode types:\n" + catalog() + "\nCredentials:\n" +
         (creds.empty() ? "(none)\n" : creds) + "\nThe canvas now:\n" +
         (empty ? "(empty)" : definition.dump()) + "\n";
}

json ask(const llm::Config& cfg, const json& definition, const json& messages,
         const json& credentials, std::stop_token stop) {
  if (!messages.is_array() || messages.empty())
    throw std::invalid_argument("messages must be a non-empty list");
  json conv = json::array();
  for (const auto& m : messages) {
    const auto role = m.value("role", json());
    if ((role != "user" && role != "assistant") || !m.contains("content") ||
        !m["content"].is_string())
      throw std::invalid_argument("every message needs a role (user or assistant) and content");
    conv.push_back({{"role", role}, {"content", m["content"]}});
  }
  if (conv.back()["role"] != "user")
    throw std::invalid_argument("the last message must be the user's");

  auto c = cfg;
  c.system = system_prompt(definition, credentials);
  json usage = {{"inputTokens", 0}, {"outputTokens", 0}};
  json last_errors = json::array();
  for (int i = 0; i < kTries; ++i) {
    auto turn = llm::chat(c, conv, tools(), stop);
    usage["inputTokens"] = usage["inputTokens"].get<std::int64_t>() + turn.input_tokens;
    usage["outputTokens"] = usage["outputTokens"].get<std::int64_t>() + turn.output_tokens;
    const auto text = turn.message.value("content", std::string{});
    const auto calls = turn.message.value("toolCalls", json::array());
    conv.push_back(turn.message);
    if (calls.empty()) return {{"reply", text}, {"proposal", nullptr}, {"usage", usage}};

    json results = json::array();
    json proposal;
    for (const auto& call : calls) {
      json r = {{"id", call["id"]}, {"name", call["name"]}};
      if (call["name"] != "propose_workflow" || !proposal.is_null()) {
        r["content"] = "Error: only one propose_workflow call is allowed";
        r["isError"] = true;
      } else if (auto checked = check(call.value("input", json())); !checked.contains("errors")) {
        proposal = std::move(checked);
        proposal["summary"] = call["input"].value("summary", std::string{});
        r["content"] = "ok";
        r["isError"] = false;
      } else {
        last_errors = std::move(checked["errors"]);
        r["content"] =
            "Error: the workflow is invalid. Fix these and call propose_workflow again:\n" +
            last_errors.dump();
        r["isError"] = true;
      }
      results.push_back(std::move(r));
    }
    if (!proposal.is_null()) {
      const std::string summary = proposal["summary"];
      return {{"reply", text.empty() ? summary : text},
              {"proposal", std::move(proposal)},
              {"usage", usage}};
    }
    conv.push_back({{"role", "tool"}, {"results", std::move(results)}});
  }
  throw Invalid("the model's workflow was still invalid after " + std::to_string(kTries) + " tries",
                last_errors);
}

}  // namespace sutra::assistant
