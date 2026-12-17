#include "core/node_types.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <type_traits>

#include "core/log.hpp"
#include "core/manifest.hpp"
#include "core/nodes.hpp"

namespace sutra {

void NodeRegistry::add(NodeSpec spec) {
  const std::string name{spec.type.type};
  const auto slot = specs_.insert_or_assign(name, std::move(spec)).first;
  slot->second.type.type = slot->first;
}

const NodeSpec* NodeRegistry::find(std::string_view type) const {
  const auto it = specs_.find(type);
  return it == specs_.end() ? nullptr : &it->second;
}

nlohmann::json NodeRegistry::schemas() const {
  auto out = nlohmann::json::array();
  for (const auto& [name, s] : specs_) {
    auto outputs = nlohmann::json::array();
    for (auto o : s.type.outputs) outputs.push_back(o);
    out.push_back({{"type", name},
                   {"trigger", s.type.trigger},
                   {"inputs", s.type.inputs},
                   {"outputs", std::move(outputs)},
                   {"casePorts", s.type.case_ports},
                   {"parameters", s.schema}});
    out.back().update(s.meta);
  }
  return out;
}

namespace {

using json = nlohmann::json;

template <auto F>
std::unique_ptr<NodeRunner> native() {
  struct R : NodeRunner {
    NodeResult run(NodeContext& ctx, std::stop_token stop) override {
      if constexpr (std::is_invocable_v<decltype(F), NodeContext&, std::stop_token>)
        return F(ctx, stop);
      else
        return F(ctx);
    }
  };
  return std::make_unique<R>();
}

json condition_group() {
  const json condition = {{"type", "object"},
                          {"required", json::array({"left", "operator"})},
                          {"properties",
                           {{"left", json::object()},
                            {"right", json::object()},
                            {"type", {{"enum", {"string", "number", "boolean", "date"}}}},
                            {"operator",
                             {{"enum",
                               {"eq", "ne", "gt", "gte", "lt", "lte", "contains", "notContains",
                                "startsWith", "endsWith", "regex", "isEmpty", "isNotEmpty",
                                "isTrue", "isFalse", "exists", "notExists"}}}}}}};
  return {{"type", "object"},
          {"properties",
           {{"combine", {{"enum", {"and", "or"}}}},
            {"conditions", {{"type", "array"}, {"items", condition}}}}}};
}

// Parameter properties and runner of each native node.
struct Native {
  json properties;
  std::unique_ptr<NodeRunner> (*make)();
};

std::map<std::string_view, Native> natives() {
  const json group = condition_group();
  const json path = {{"type", "string"}, {"minLength", 1}};
  return {
      {"manualTrigger", {json::object(), native<manual_trigger>}},
      // Fired by the scheduler with its trigger items; run directly it acts as a manual trigger.
      {"scheduleTrigger",
       {{{"cron", {{"type", "string"}}},
         {"timezone", {{"type", "string"}}},
         {"interval", {{"type", "integer"}, {"minimum", 1}}},
         {"missedRuns", {{"enum", {"skip", "runOnce"}}}}},
        native<manual_trigger>}},
      // Fired by the webhook router with the request as its item; run directly, a manual trigger.
      // method: one name or a list (checked by parse_webhook).
      {"webhookTrigger",
       {{{"method", json::object()},
         {"path", {{"type", "string"}, {"minLength", 1}}},
         {"responseMode", {{"enum", {"immediately", "lastNode", "responseNode"}}}},
         {"rawBody", {{"type", "boolean"}}},
         {"headerAuth",
          {{"type", "object"},
           {"required", json::array({"name", "value"})},
           {"properties", {{"name", {{"type", "string"}}}, {"value", {{"type", "string"}}}}}}},
         {"hmac",
          {{"type", "object"},
           {"required", json::array({"header", "secret"})},
           {"properties", {{"header", {{"type", "string"}}}, {"secret", {{"type", "string"}}}}}}}},
        native<manual_trigger>}},
      {"respondToWebhook",
       {{{"status", json::object()},
         {"headers", json::object()},
         {"respondWith", {{"enum", {"firstItem", "allItems", "text", "json"}}}},
         {"body", json::object()},
         {"contentType", json::object()}},
        native<respond_to_webhook>}},
      // Started by executeWorkflow / a failed run's errorWorkflow with their items; run directly,
      // manual triggers.
      {"executeWorkflowTrigger", {json::object(), native<manual_trigger>}},
      {"errorTrigger", {json::object(), native<manual_trigger>}},
      {"if", {group["properties"], native<if_node>}},
      {"filter", {group["properties"], native<filter_node>}},
      {"noOp", {json::object(), native<no_op>}},
      {"stopAndError", {{{"message", {{"type", "string"}}}}, native<stop_and_error>}},
      {"wait",
       {{{"amount", {{"type", "number"}, {"minimum", 0}}},
         {"unit", {{"enum", {"seconds", "minutes", "hours", "days"}}}},
         {"until", {{"type", "string"}}}},
        native<wait_node>}},
      {"executeWorkflow",
       {{{"workflowId", {{"type", "string"}, {"minLength", 1}, {"format", "workflow"}}},
         {"batchSize", {{"type", "integer"}, {"minimum", 0}}}},
        native<execute_workflow>}},
      {"sort",
       {{{"type", {{"enum", {"fields", "random"}}}},
         {"fields",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"required", json::array({"field"})},
             {"properties", {{"field", path}, {"order", {{"enum", {"asc", "desc"}}}}}}}}}}},
        native<sort_node>}},
      {"limit",
       {{{"maxItems", {{"type", "integer"}, {"minimum", 0}}},
         {"keep", {{"enum", {"first", "last"}}}}},
        native<limit_node>}},
      {"removeDuplicates",
       {{{"compare", {{"enum", {"allFields", "selectedFields"}}}},
         {"fields", {{"type", "array"}, {"items", path}}}},
        native<remove_duplicates>}},
      {"aggregate",
       {{{"groupBy", {{"type", "array"}, {"items", path}}},
         {"fields",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"properties",
              {{"field", {{"type", "string"}}},
               {"operation",
                {{"enum", {"count", "sum", "min", "max", "average", "concatenate", "collect"}}}},
               {"as", {{"type", "string"}}},
               {"separator", {{"type", "string"}}}}}}}}}},
        native<aggregate>}},
      {"splitOut",
       {{{"field", path},
         {"destination", {{"type", "string"}}},
         {"keepOtherFields", {{"type", "boolean"}}}},
        native<split_out>}},
      {"dateTime",
       {{{"operation", {{"enum", {"format", "parse", "add", "subtract", "diff"}}}},
         {"value", json::object()},
         {"endValue", json::object()},
         {"format", {{"type", "string"}}},
         {"timezone", {{"type", "string"}}},
         {"amount", json::object()},
         {"unit", {{"enum", {"milliseconds", "seconds", "minutes", "hours", "days", "weeks"}}}},
         {"outputField", path}},
        native<date_time>}},
      {"crypto",
       {{{"action",
          {{"enum", {"hash", "hmac", "base64Encode", "base64Decode", "uuid", "randomBytes"}}}},
         {"value", json::object()},
         {"algorithm", {{"enum", {"md5", "sha1", "sha256", "sha512"}}}},
         {"encoding", {{"enum", {"hex", "base64"}}}},
         {"secret", {{"type", "string"}}},
         {"length", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4096}}},
         {"outputField", path}},
        native<crypto_node>}},
      {"html",
       {{{"value", json::object()},
         {"extract",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"properties",
              {{"key", {{"type", "string"}}},
               {"selector", {{"type", "string"}}},
               {"returnValue", {{"enum", {"text", "html", "attribute"}}}},
               {"attribute", {{"type", "string"}}},
               {"returnArray", {{"type", "boolean"}}}}}}}}},
         {"outputField", path}},
        native<html_node>}},
      {"xml",
       {{{"mode", {{"enum", {"toJson", "toXml"}}}},
         {"value", json::object()},
         {"outputField", path}},
        native<xml_node>}},
      {"sendEmail",
       {{{"credential", {{"type", "string"}, {"credentialType", "smtp|google|oauth2"}}},
         {"from", {{"type", "string"}}},
         {"to", {{"type", "string"}, {"minLength", 1}}},
         {"cc", {{"type", "string"}}},
         {"bcc", {{"type", "string"}}},
         {"replyTo", {{"type", "string"}}},
         {"subject", {{"type", "string"}}},
         {"text", {{"type", "string"}}},
         {"html", {{"type", "string"}}},
         {"attachments",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"properties",
              {{"fileName", {{"type", "string"}}},
               {"mimeType", {{"type", "string"}}},
               {"content", {{"type", "string"}}}}}}}}}},
        native<send_email>}},
      {"switch",
       {{{"mode", {{"enum", {"rules", "expression"}}}},
         {"rules", {{"type", "array"}, {"items", group}}},
         {"output", json::object()},
         {"fallback", {{"type", "boolean"}}}},
        native<switch_node>}},
      {"setFields",
       {{{"keepOnlySet", {{"type", "boolean"}}},
         {"fields",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"required", json::array({"name"})},
             {"properties",
              {{"name", path},
               {"type", {{"enum", {"string", "number", "boolean", "json"}}}},
               {"value", json::object()}}}}}}},
         {"rename",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"required", json::array({"from", "to"})},
             {"properties", {{"from", path}, {"to", path}}}}}}},
         {"remove", {{"type", "array"}, {"items", path}}}},
        native<set_fields>}},
      {"merge",
       {{{"mode", {{"enum", {"append", "joinByKey", "waitForAll"}}}},
         {"input1Field", path},
         {"input2Field", path},
         {"join", {{"enum", {"inner", "left"}}}}},
        native<merge>}},
      {"httpRequest",
       {{{"method", {{"enum", {"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"}}}},
         {"url", {{"type", "string"}, {"minLength", 1}}},
         {"query", {{"type", "object"}}},
         {"headers", {{"type", "object"}}},
         {"bodyType", {{"enum", {"none", "json", "form-urlencoded", "multipart", "raw"}}}},
         {"body", json::object()},
         {"contentType", {{"type", "string"}}},
         {"auth",
          {{"type", "object"},
           {"properties",
            {{"type", {{"enum", {"none", "basic", "bearer", "credential"}}}},
             {"user", {{"type", "string"}}},
             {"password", {{"type", "string"}}},
             {"token", {{"type", "string"}}},
             {"credential", {{"type", "string"}}}}}}},
         {"timeoutMs", {{"type", "integer"}, {"minimum", 0}}},
         {"followRedirects", {{"type", "boolean"}}},
         {"responseFormat", {{"enum", {"json", "text", "binary"}}}},
         {"fullResponse", {{"type", "boolean"}}},
         {"batch", {{"type", "boolean"}}},
         {"maxResponseBytes", {{"type", "integer"}, {"minimum", 0}}},
         {"maxTries", {{"type", "integer"}, {"minimum", 1}}},
         {"retryBaseMs", {{"type", "integer"}, {"minimum", 0}}},
         {"retryNonIdempotent", {{"type", "boolean"}}}},
        native<http_request>}},
      {"code",
       {{{"code", {{"type", "string"}, {"editor", "javascript"}}},
         {"mode", {{"enum", {"runOnceForAllItems", "runOnceForEachItem"}}}}},
        native<code_node>}},
      {"executeCommand",
       {{{"command", {{"type", "string"}, {"minLength", 1}}},
         {"args", {{"type", "array"}}},
         {"shell", {{"type", "boolean"}}},
         {"cwd", {{"type", "string"}}},
         {"env", {{"type", "object"}}},
         {"envMode", {{"enum", {"merge", "replace"}}}},
         {"stdin", json::object()},
         {"maxOutputBytes", {{"type", "integer"}, {"minimum", 0}}}},
        native<execute_command>}},
  };
}

// Invalid manifest: logged and skipped (false). Type taken: throws. source: manifest | custom.
bool add_manifest(NodeRegistry& r, std::string_view file, std::string_view text,
                  std::string_view source) {
  NodeSpec spec;
  try {
    spec = manifest_spec(json::parse(text));
    spec.meta["source"] = source;
  } catch (const std::exception& e) {
    log::error("node manifest {} skipped: {}", file, e.what());
    return false;
  }
  if (r.find(spec.type.type))
    throw std::runtime_error("node manifest " + std::string{file} + ": type " +
                             std::string{spec.type.type} + " already exists");
  r.add(std::move(spec));
  return true;
}

// ponytail: one process-wide registry, written only at boot (load_custom_nodes) before any
// reader thread exists; guard it if nodes are ever installed at runtime.
NodeRegistry& registry() {
  static NodeRegistry kRegistry = [] {
    const std::vector<NodeType> types = {
        {.type = "manualTrigger", .trigger = true, .inputs = 0, .outputs = {"main"}},
        {.type = "scheduleTrigger", .trigger = true, .inputs = 0, .outputs = {"main"}},
        {.type = "webhookTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"path"}},
        {.type = "executeWorkflowTrigger", .trigger = true, .inputs = 0, .outputs = {"main"}},
        {.type = "errorTrigger", .trigger = true, .inputs = 0, .outputs = {"main"}},
        {.type = "if", .outputs = {"true", "false"}, .required = {"conditions"}},
        {.type = "filter", .outputs = {"main", "discarded"}, .required = {"conditions"}},
        {.type = "noOp", .outputs = {"main"}},
        {.type = "stopAndError", .outputs = {"main"}},
        {.type = "wait", .outputs = {"main"}},
        {.type = "executeWorkflow", .outputs = {"main"}, .required = {"workflowId"}},
        {.type = "switch", .outputs = {"fallback"}, .case_ports = true},
        {.type = "setFields", .outputs = {"main"}},
        {.type = "sort", .outputs = {"main"}},
        {.type = "limit", .outputs = {"main"}},
        {.type = "removeDuplicates", .outputs = {"main"}},
        {.type = "aggregate", .outputs = {"main"}},
        {.type = "splitOut", .outputs = {"main"}, .required = {"field"}},
        {.type = "dateTime", .outputs = {"main"}},
        {.type = "crypto", .outputs = {"main"}},
        {.type = "html", .outputs = {"main"}},
        {.type = "xml", .outputs = {"main"}},
        {.type = "sendEmail", .outputs = {"main"}, .required = {"credential", "from", "to"}},
        {.type = "merge", .inputs = -1, .outputs = {"main"}},
        {.type = "httpRequest", .outputs = {"main"}, .required = {"url"}},
        {.type = "code", .outputs = {"main"}, .required = {"code"}},
        {.type = "executeCommand", .outputs = {"main"}, .required = {"command"}},
        {.type = "respondToWebhook", .outputs = {"main"}},
    };
    const auto impl = natives();
    NodeRegistry r;
    for (const auto& t : types) {
      // Nodes without native properties list only their required keys.
      nlohmann::json schema = {{"type", "object"}};
      const auto it = impl.find(t.type);
      if (it != impl.end() && !it->second.properties.empty())
        schema["properties"] = it->second.properties;
      if (!t.required.empty()) {
        auto req = nlohmann::json::array();
        for (auto k : t.required) req.push_back(k);
        schema["required"] = std::move(req);
      }
      r.add({.type = t,
             .schema = std::move(schema),
             .make = it != impl.end() ? it->second.make : nullptr,
             .meta = {{"source", "builtin"}}});
    }
    for (const auto& [file, text] : embedded_manifests()) add_manifest(r, file, text, "manifest");
    return r;
  }();
  return kRegistry;
}

}  // namespace

const NodeRegistry& builtin_registry() { return registry(); }

void load_custom_nodes(const std::filesystem::path& dir) {
  std::error_code ec;
  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::directory_iterator{dir, ec})
    if (e.path().extension() == ".json") files.push_back(e.path());
  std::ranges::sort(files);
  for (const auto& f : files) {
    std::ifstream in{f, std::ios::binary};
    const std::string text{std::istreambuf_iterator<char>{in}, {}};
    if (add_manifest(registry(), f.string(), text, "custom"))
      log::info("custom node {} loaded", f.string());
  }
}

const NodeType* builtin_node_type(std::string_view type) {
  const auto* s = builtin_registry().find(type);
  return s ? &s->type : nullptr;
}

}  // namespace sutra
