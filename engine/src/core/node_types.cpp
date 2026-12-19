#include "core/node_types.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <type_traits>

#include "core/log.hpp"
#include "core/manifest.hpp"
#include "core/mqtt.hpp"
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
  json meta = json::object();  // displayName, icon, category, credentialType: as manifests have
};

constexpr const char* kGmailIcon =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><path fill="#4285F4" d="M2 6.5V19h4V10z"/><path fill="#34A853" d="M18 10v9h4V6.5z"/><path fill="#EA4335" d="M2 6.5L12 14l10-7.5V5a2 2 0 0 0-3.2-1.6L12 8.5 5.2 3.4A2 2 0 0 0 2 5z"/></svg>)svg";
constexpr const char* kSheetsIcon =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><path fill="#0F9D58" d="M14 1H5.5A1.5 1.5 0 0 0 4 2.5v19A1.5 1.5 0 0 0 5.5 23h13a1.5 1.5 0 0 0 1.5-1.5V7z"/><path fill="#87CEAC" d="M14 1v6h6z"/><path fill="#fff" d="M7 10h10v9H7zm1.5 1.5v2h3v-2zm4.5 0v2h3v-2zm-4.5 3.5v2.5h3V15zm4.5 0v2.5h3V15z"/></svg>)svg";
constexpr const char* kDriveIcon =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><path fill="#0066DA" d="M1 17.5L4.5 23l4-7H1.5z"/><path fill="#00AC47" d="M8.5 2L1 15.5l2.6 4.5L11 7z"/><path fill="#EA4335" d="M8.5 16l-3.4 6H19l3.5-6z"/><path fill="#FFBA00" d="M15.5 2h-7L16 15.5h7z"/></svg>)svg";

constexpr const char* kBlueskyIcon =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><path fill="#0285FF" d="M5.202 2.857C7.954 4.922 10.913 9.11 12 11.358c1.087-2.247 4.046-6.436 6.798-8.501C20.783 1.366 24 .213 24 3.883c0 .732-.42 6.156-.667 7.037-.856 3.061-3.978 3.842-6.755 3.37 4.854.826 6.089 3.562 3.422 6.299-5.065 5.196-7.28-1.304-7.847-2.97-.104-.305-.152-.448-.153-.327 0-.121-.05.022-.153.327-.568 1.666-2.782 8.166-7.847 2.97-2.667-2.737-1.432-5.473 3.422-6.3-2.777.473-5.899-.308-6.755-3.369C.42 10.04 0 4.615 0 3.883c0-3.67 3.217-2.517 5.202-1.026"/></svg>)svg";

json google_meta(const char* name, const char* icon) {
  return {
      {"displayName", name}, {"icon", icon}, {"category", "Google"}, {"credentialType", "google"}};
}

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
      // A hosted chat at /chat/<workflow>/<path> (and an embed script at ?widget); each message is
      // one item {sessionId, message} (parse_chat, api_forms.cpp). Run directly, a manual trigger.
      {"chatTrigger",
       {{{"path", path},
         {"title", {{"type", "string"}}},
         {"welcomeMessage", {{"type", "string"}}},
         {"basicAuth",
          {{"type", "object"},
           {"required", json::array({"user", "password"})},
           {"properties", {{"user", {{"type", "string"}}}, {"password", {{"type", "string"}}}}}}},
         {"allowedOrigins", {{"type", "string"}}}},
        native<manual_trigger>,
        {{"displayName", "Chat message"}}}},
      {"respondToChat", {{{"message", {{"type", "string"}}}}, native<respond_to_chat>}},
      // A hosted form at /form/<workflow>/<path>; a submission is its one item (checked by
      // parse_form and api_forms.cpp). Run directly, a manual trigger.
      {"formTrigger",
       {{{"path", path},
         {"title", {{"type", "string"}}},
         {"description", {{"type", "string"}}},
         {"fields",
          {{"type", "array"},
           {"minItems", 1},
           {"items",
            {{"type", "object"},
             {"required", json::array({"label"})},
             {"properties",
              {{"label", {{"type", "string"}, {"minLength", 1}}},
               {"name", {{"type", "string"}}},
               {"type",
                {{"enum",
                  {"text", "email", "number", "textarea", "select", "checkbox", "date", "file"}}}},
               {"required", {{"type", "boolean"}}},
               {"placeholder", {{"type", "string"}}},
               {"options", {{"type", "array"}, {"items", {{"type", "string"}}}}}}}}}}},
         {"responseMode", {{"enum", {"onSubmit", "lastNode", "responseNode"}}}},
         {"respondWith", {{"enum", {"message", "redirect"}}}},
         {"responseMessage", {{"type", "string"}}},
         {"redirectUrl", {{"type", "string"}}},
         {"basicAuth",
          {{"type", "object"},
           {"required", json::array({"user", "password"})},
           {"properties", {{"user", {{"type", "string"}}}, {"password", {{"type", "string"}}}}}}},
         {"honeypot", {{"type", "boolean"}}},
         {"maxFileSizeMb", {{"type", "number"}, {"exclusiveMinimum", 0}}}},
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
      // inputSchema: JSON Schema of the item it takes, which aiAgent gives the model for this
      // workflow as a tool. exposeViaMcp: also a tool of the server's /mcp endpoint, described by
      // description.
      {"executeWorkflowTrigger",
       {{{"inputSchema", json::object()},
         {"exposeViaMcp", {{"type", "boolean"}}},
         {"description", {{"type", "string"}}}},
        native<manual_trigger>}},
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
         {"batchSize", {{"type", "integer"}, {"minimum", 0}}},
         {"waitForCompletion", {{"type", "boolean"}}}},
        native<execute_workflow>}},
      {"aiAgent",
       {{{"provider", {{"enum", {"anthropic", "openai", "ollama"}}}},
         {"credential", {{"type", "string"}, {"credentialType", "anthropicApiKey|openaiApiKey"}}},
         {"model", {{"type", "string"}, {"minLength", 1}}},
         {"systemPrompt", {{"type", "string"}}},
         {"prompt", {{"type", "string"}}},
         {"tools",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"required", json::array({"workflowId"})},
             {"properties",
              {{"workflowId", {{"type", "string"}, {"minLength", 1}, {"format", "workflow"}}},
               {"name", {{"type", "string"}}},
               {"description", {{"type", "string"}}}}}}}}},
         {"maxIterations", {{"type", "integer"}, {"minimum", 1}}},
         {"maxTokens", {{"type", "integer"}, {"minimum", 1}}},
         {"maxTotalTokens", {{"type", "integer"}, {"minimum", 1}}},
         {"temperature", {{"type", "number"}}},
         {"toolTimeoutMs", {{"type", "integer"}, {"minimum", 1}}},
         {"sessionId", {{"type", "string"}}},
         {"memoryTable", {{"type", "string"}, {"format", "dataTable"}}},
         {"mcpServers",
          {{"type", "array"},
           {"items",
            {{"type", "object"},
             {"required", json::array({"credential"})},
             {"properties",
              {{"credential", {{"type", "string"}, {"credentialType", "mcpServer"}}},
               {"tools", {{"type", "array"}, {"items", {{"type", "string"}}}}}}}}}}},
         {"baseUrl", {{"type", "string"}}}},
        native<ai_agent>,
        {{"displayName", "AI Agent"}, {"category", "AI"}}}},
      {"mcp",
       {{{"credential", {{"type", "string"}, {"credentialType", "mcpServer"}}},
         {"operation", {{"enum", {"callTool", "listTools"}}}},
         {"tool", {{"type", "string"}, {"format", "mcpTool"}}},
         {"arguments", {{"type", "object"}, {"format", "mcpArguments"}}}},
        native<mcp_node>,
        {{"displayName", "MCP Client"}, {"category", "AI"}}}},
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
      // Polled by the server every pollMinutes (core/google.cpp gmail_poll); run directly it acts
      // as a manual trigger.
      {"gmailTrigger",
       {{{"credential", {{"type", "string"}, {"credentialType", "google"}}},
         {"query", {{"type", "string"}}},
         {"pollMinutes", {{"type", "integer"}, {"minimum", 1}}}},
        native<manual_trigger>,
        google_meta("Gmail: new email", kGmailIcon)}},
      // Polled every pollMinutes like gmailTrigger (core/imap.cpp imap_poll).
      {"imapTrigger",
       {{{"credential", {{"type", "string"}, {"credentialType", "imap"}}},
         {"mailbox", {{"type", "string"}}},
         {"search", {{"type", "string"}}},
         {"markAsRead", {{"type", "boolean"}}},
         {"downloadAttachments", {{"type", "boolean"}}},
         {"pollMinutes", {{"type", "integer"}, {"minimum", 1}}}},
        native<manual_trigger>,
        {{"displayName", "Email (IMAP): new email"}}}},
      // Polled every pollMinutes like gmailTrigger (core/triggers.cpp rss_poll).
      {"rssTrigger",
       {{{"url", path}, {"pollMinutes", {{"type", "integer"}, {"minimum", 1}}}},
        native<manual_trigger>,
        {{"displayName", "RSS: new feed entry"}}}},
      // Polled every pollSeconds (core/files.cpp file_poll); run directly, a manual trigger.
      {"fileTrigger",
       {{{"path", path},
         {"recursive", {{"type", "boolean"}}},
         {"events", {{"type", "array"}, {"items", {{"enum", {"created", "modified", "deleted"}}}}}},
         {"glob", {{"type", "string"}}},
         {"stableMs", {{"type", "integer"}, {"minimum", 0}}},
         {"pollSeconds", {{"type", "integer"}, {"minimum", 1}}}},
        native<manual_trigger>,
        {{"displayName", "Files: changed in a folder"}}}},
      // Subscribed by the server's MqttHub while active (core/mqtt.cpp); run directly, a manual
      // trigger.
      {"mqttTrigger",
       {{{"credential", {{"type", "string"}, {"credentialType", "mqtt"}}},
         {"topic", path},
         {"qos", {{"enum", {0, 1}}}}},
        native<manual_trigger>,
        {{"displayName", "MQTT: new message"}}}},
      {"mqtt",
       {{{"credential", {{"type", "string"}, {"credentialType", "mqtt"}}},
         {"topic", path},
         {"payload", json::object()},
         {"qos", {{"enum", {0, 1}}}},
         {"retain", {{"type", "boolean"}}}},
        native<mqtt_publish>,
        {{"displayName", "MQTT: publish"}}}},
      // Two calls (createSession, then createRecord), so native rather than a manifest.
      {"bluesky.createPost",
       {{{"credential", {{"type", "string"}, {"credentialType", "blueskyAccount"}}},
         {"text", {{"type", "string"}, {"minLength", 1}}},  // 300 graphemes, checked by Bluesky
         {"langs", {{"type", "array"}, {"items", {{"type", "string"}}}}},
         {"baseUrl", {{"type", "string"}}}},
        native<bluesky_post>,
        {{"displayName", "Bluesky: create post"},
         {"icon", kBlueskyIcon},
         {"category", "Social"},
         {"credentialType", "blueskyAccount"}}}},
      {"readWriteFile",
       {{{"operation", {{"enum", {"read", "write", "append", "list"}}}},
         {"path", path},
         {"encoding", {{"enum", {"text", "base64"}}}},
         {"data", json::object()}},
        native<read_write_file>,
        {{"displayName", "Read / write file"}}}},
      // Activation registers their webhook with the service (core/triggers.cpp), which then
      // posts to /webhook/<workflow>/github|telegram/<node id>; run directly, manual triggers.
      {"githubTrigger",
       {{{"credential", {{"type", "string"}, {"credentialType", "githubToken"}}},
         {"owner", path},
         {"repo", path},
         {"events", {{"type", "array"}, {"items", {{"type", "string"}}}}},
         {"baseUrl", {{"type", "string"}}}},
        native<manual_trigger>,
        {{"displayName", "GitHub: repository event"}, {"credentialType", "githubToken"}}}},
      {"telegramTrigger",
       {{{"credential", {{"type", "string"}, {"credentialType", "telegramBotToken"}}},
         {"updates", {{"type", "array"}, {"items", {{"type", "string"}}}}},
         {"baseUrl", {{"type", "string"}}}},
        native<manual_trigger>,
        {{"displayName", "Telegram: bot update"}, {"credentialType", "telegramBotToken"}}}},
      {"googleSheets.readRows",
       {{{"credential", {{"type", "string"}, {"credentialType", "google"}}},
         {"spreadsheetId", path},
         {"range", {{"type", "string"}}},
         {"headerRow", {{"type", "boolean"}}},
         {"baseUrl", {{"type", "string"}}}},
        native<sheets_read_rows>,
        google_meta("Google Sheets: read rows", kSheetsIcon)}},
      {"googleSheets.updateRow",
       {{{"credential", {{"type", "string"}, {"credentialType", "google"}}},
         {"spreadsheetId", path},
         {"sheet", {{"type", "string"}}},
         {"keyColumn", path},
         {"values", {{"type", "object"}}},
         {"baseUrl", {{"type", "string"}}}},
        native<sheets_update_row>,
        google_meta("Google Sheets: update row", kSheetsIcon)}},
      {"googleDrive.upload",
       {{{"credential", {{"type", "string"}, {"credentialType", "google"}}},
         {"name", path},
         {"folderId", {{"type", "string"}}},
         {"data", {{"type", "string"}}},
         {"mimeType", {{"type", "string"}}},
         {"baseUrl", {{"type", "string"}}}},
        native<drive_upload>,
        google_meta("Google Drive: upload file", kDriveIcon)}},
      {"postgres",
       {{{"credential", {{"type", "string"}, {"credentialType", "postgres"}}},
         {"operation", {{"enum", {"executeQuery", "insert", "update"}}}},
         {"query", {{"type", "string"}}},
         {"queryParams", {{"type", "array"}}},
         {"schema", {{"type", "string"}}},
         {"table", {{"type", "string"}}},
         {"keyColumn", {{"type", "string"}}},
         {"values", {{"type", "object"}}}},
        native<postgres_node>,
        {{"displayName", "Postgres"}, {"category", "Database"}, {"credentialType", "postgres"}}}},
      {"mysql",
       {{{"credential", {{"type", "string"}, {"credentialType", "mysql"}}},
         {"operation", {{"enum", {"executeQuery", "insert", "update"}}}},
         {"query", {{"type", "string"}}},
         {"queryParams", {{"type", "array"}}},
         {"table", {{"type", "string"}}},
         {"keyColumn", {{"type", "string"}}},
         {"values", {{"type", "object"}}}},
        native<mysql_node>,
        {{"displayName", "MySQL"}, {"category", "Database"}, {"credentialType", "mysql"}}}},
      {"dataTable",
       {{{"table", {{"type", "string"}, {"format", "dataTable"}}},
         {"operation", {{"enum", {"insert", "upsert", "get", "update", "delete", "exists"}}}},
         {"filterColumn", {{"type", "string"}, {"format", "dataTableColumn"}}},
         {"filterValue", json::object()},
         {"values", {{"type", "object"}}},
         {"limit", {{"type", "integer"}, {"minimum", 1}}}},
        native<data_table_node>,
        {{"displayName", "Data Table"}, {"category", "Database"}}}},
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
         {"bodyType",
          {{"enum", {"none", "json", "form-urlencoded", "multipart", "raw", "binary"}}}},
         {"body", json::object()},
         {"contentType", {{"type", "string"}}},
         {"auth",
          {{"type", "object"},
           {"properties",
            {{"type", {{"enum", {"none", "basic", "bearer", "aws", "credential"}}}},
             {"user", {{"type", "string"}}},
             {"password", {{"type", "string"}}},
             {"token", {{"type", "string"}}},
             {"accessKeyId", {{"type", "string"}}},
             {"secretAccessKey", {{"type", "string"}}},
             {"region", {{"type", "string"}}},
             {"service", {{"type", "string"}}},
             {"credential", {{"type", "string"}}}}}}},
         {"timeoutMs", {{"type", "integer"}, {"minimum", 0}}},
         {"followRedirects", {{"type", "boolean"}}},
         {"responseFormat", {{"enum", {"json", "text", "xml", "binary"}}}},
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
        {.type = "formTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"path", "fields"}},
        {.type = "chatTrigger",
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
        {.type = "aiAgent", .outputs = {"main"}, .required = {"model", "prompt"}},
        {.type = "mcp", .outputs = {"main"}, .required = {"credential"}},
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
        {.type = "gmailTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"credential"}},
        {.type = "imapTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"credential"}},
        {.type = "rssTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"url"}},
        {.type = "fileTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"path"}},
        {.type = "mqttTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"credential", "topic"}},
        {.type = "mqtt", .outputs = {"main"}, .required = {"credential", "topic"}},
        {.type = "readWriteFile", .outputs = {"main"}, .required = {"path"}},
        {.type = "bluesky.createPost", .outputs = {"main"}, .required = {"credential", "text"}},
        {.type = "githubTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"credential", "owner", "repo"}},
        {.type = "telegramTrigger",
         .trigger = true,
         .inputs = 0,
         .outputs = {"main"},
         .required = {"credential"}},
        {.type = "googleSheets.readRows",
         .outputs = {"main"},
         .required = {"credential", "spreadsheetId"}},
        {.type = "googleSheets.updateRow",
         .outputs = {"main"},
         .required = {"credential", "spreadsheetId", "keyColumn", "values"}},
        {.type = "googleDrive.upload",
         .outputs = {"main"},
         .required = {"credential", "name", "data"}},
        {.type = "postgres", .outputs = {"main"}, .required = {"credential"}},
        {.type = "mysql", .outputs = {"main"}, .required = {"credential"}},
        {.type = "dataTable", .outputs = {"main", "true", "false"}, .required = {"table"}},
        {.type = "merge", .inputs = -1, .outputs = {"main"}},
        {.type = "httpRequest", .outputs = {"main"}, .required = {"url"}},
        {.type = "code", .outputs = {"main"}, .required = {"code"}},
        {.type = "executeCommand", .outputs = {"main"}, .required = {"command"}},
        {.type = "respondToWebhook", .outputs = {"main"}},
        {.type = "respondToChat", .outputs = {"main"}, .required = {"message"}},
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
      json meta = it != impl.end() ? it->second.meta : json::object();
      meta["source"] = "builtin";
      r.add({.type = t,
             .schema = std::move(schema),
             .make = it != impl.end() ? it->second.make : nullptr,
             .meta = std::move(meta)});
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
