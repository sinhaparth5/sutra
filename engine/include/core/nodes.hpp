#pragma once

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/item.hpp"
#include "core/runner.hpp"

namespace sutra {

// Native nodes. Each throws std::runtime_error on bad parameters; run_node turns that into a
// NodeError.
Outputs manual_trigger(NodeContext& ctx);  // one empty item
// Answers the waiting webhook caller through ctx.respond (only the first one in an execution
// counts) and passes its input through on "main". The response {status, headers, body,
// contentType}, resolved against the first input item, also goes on the "response" port, which no
// edge can use, so the run log shows it. respondWith: firstItem | allItems | text | json (`body`).
Outputs respond_to_webhook(NodeContext& ctx);
// A chatTrigger's answer: {reply: message} through ctx.respond, like respond_to_webhook (same
// ports, first one wins).
Outputs respond_to_chat(NodeContext& ctx);
Outputs if_node(NodeContext& ctx);  // items -> "true" / "false"
// rules mode: first matching rule i -> "case_i"; expression mode: parameters.output -> "case_N".
// No match goes to "fallback" when parameters.fallback is true, otherwise the item is dropped.
Outputs switch_node(NodeContext& ctx);
Outputs set_fields(NodeContext& ctx);
Outputs no_op(NodeContext& ctx);        // input 0 out of "main"
Outputs filter_node(NodeContext& ctx);  // if-style conditions: hits -> "main", rest -> "discarded"
Outputs stop_and_error(NodeContext& ctx);  // throws parameters.message (resolved on item 0)
// Sleeps `amount` `unit` (seconds | minutes | hours | days) or until the date `until`, both
// resolved on item 0, then passes input 0 on. The executor runs it on its own thread.
Outputs wait_node(NodeContext& ctx, std::stop_token stop);
// Runs the stored workflow parameters.workflowId through ctx.run_workflow with the input items,
// all at once or batchSize at a time (one run per batch, in order), and outputs what it returned.
// waitForCompletion false: only queues the runs and passes the input items on.
Outputs execute_workflow(NodeContext& ctx,
                         std::stop_token stop);  // set / rename / remove dot-path fields
// append: every input in input order. joinByKey: input 1 x input 2 where input1Field ==
// input2Field (missing or null never matches), each pair merged with input 2 winning; "left"
// also keeps unmatched input 1 items. waitForAll: input 1 unchanged. A skipped input is empty.
Outputs merge(NodeContext& ctx);
// core/agent.cpp (#94), per input item: an LLM (provider anthropic | openai | ollama, through
// core/llm) answers `prompt` under `systemPrompt`, calling `tools` [{workflowId, name?,
// description?}] in a loop; a tool call runs that workflow with the arguments as its one item, and
// its output items (or its error) go back to the model. A tool's input schema is its workflow's
// executeWorkflowTrigger inputSchema. Caps: maxIterations model calls (default 10),
// maxTotalTokens (default 100000), toolTimeoutMs per call (default 60000); hitting one is a node
// error. sessionId keeps the conversation in Data Table memoryTable (default "agent memory").
// Outputs {text, toolCalls: [{iteration, id, name, input, output | error, durationMs}],
// iterations, usage: {inputTokens, outputTokens}, sessionId?}.
Outputs ai_agent(NodeContext& ctx, std::stop_token stop);
// core/mcp.cpp (#95): `credential` (mcpServer) names an MCP server. operation listTools: one item
// per tool {name, description, inputSchema} (once, whatever the input); callTool (default): per
// input item, calls `tool` with `arguments` (an object) and outputs {text, content,
// structuredContent?}. A tool that answers isError fails the node with its text.
Outputs mcp_node(NodeContext& ctx, std::stop_token stop);
// One request per input item (once total with parameters.batch). Retries connect errors, 429 and
// 5xx up to maxTries (default 1) with full-jitter backoff, honouring Retry-After; POST/PATCH only
// with retryNonIdempotent. Returns promptly once `stop` fires. Parameters: docs/workflow-format.md.
Outputs http_request(NodeContext& ctx, std::stop_token stop);
// One request from httpRequest-style parameters (retries included) -> its result; throws on
// transport errors and HTTP >= 400. The OAuth2 token calls use it.
nlohmann::json http_fetch(const nlohmann::json& params, std::stop_token stop = {});
// One request from resolved httpRequest parameters, as the node sends it: auth.type "credential"
// is applied, and an oauth2 token answered with 401 is refreshed once and retried.
nlohmann::json http_send(nlohmann::json params, NodeContext& ctx, std::stop_token stop);
void set_http_ca_file(std::string path);  // overrides the system CA bundle; call before any run
const std::string& http_ca_file();        // "" unless set
// Base64 (or base64url, padding optional) -> bytes; throws when it is not base64.
std::string unbase64(std::string s);
std::string base64(std::string_view s);
// XML text -> {root: ...}, as the xml node's toJson mode; throws on invalid XML.
nlohmann::json xml_to_json(std::string_view xml);
// One process per input item (argv, no shell unless parameters.shell) in its own process group,
// stdout/stderr captured up to maxOutputBytes each. On `stop`: SIGTERM to the group, SIGKILL
// after 2 s; always reaped. Throws when SUTRA_DISABLE_EXECUTE_COMMAND=1.
Outputs execute_command(NodeContext& ctx, std::stop_token stop);
// User JavaScript (parameters.code, a function body) with the expression bindings plus console.*
// (lines to ctx.log, 1 MB in total). runOnceForAllItems (default): `items` in, items out.
// runOnceForEachItem: once per input item with $json bound. Either returns [{json: {...}}],
// [{...}] or one object. Sandbox timeout: the node's timeoutMs (default 5 s, at most 60 s).
Outputs code_node(NodeContext& ctx, std::stop_token stop);
// Syntax error of a Code node body ("SyntaxError: ... (line 2)"), if any.
std::optional<std::string> check_code(std::string_view code);

// Data shaping. Parameters are resolved on item 0 unless noted; field names are dot paths.
// sort: by `fields` [{field, order: asc|desc}] (stable, missing first) or type "random".
Outputs sort_node(NodeContext& ctx);
Outputs limit_node(NodeContext& ctx);  // maxItems (default 1) from the `keep` end: first | last
// Keeps the first of each item equal on all fields (compare "allFields") or on `fields`.
Outputs remove_duplicates(NodeContext& ctx);
// One item per distinct `groupBy` value set (all input when empty), in first-seen order, holding
// the group values and each `fields` [{field, operation, as, separator}] result. operation:
// count (non-null values; every item with no field) | sum | min | max | average (numbers only) |
// concatenate (separator, default ", ") | collect (non-null values to a list).
Outputs aggregate(NodeContext& ctx);
// One item per element of the array at `field` (a non-array counts as one; missing: none).
// Object elements are merged in, others go to `destination` (default: field's last segment).
// keepOtherFields keeps the rest of the item.
Outputs split_out(NodeContext& ctx);
// Per item: operation format (value in `timezone` via a std::format chrono `format`, default
// %FT%T%Ez) | parse (value string by `format` in `timezone`) | add | subtract (amount unit) |
// diff (endValue - value in `unit`). value: ISO date or epoch ms, default now. Dates come out as
// UTC ISO strings. The result goes to outputField (default "data").
Outputs date_time(NodeContext& ctx);
// Per item: action hash | hmac (secret) of `value` with algorithm md5|sha1|sha256|sha512 in
// encoding hex|base64, base64Encode | base64Decode of value, uuid, randomBytes (length, default
// 16). The result goes to outputField (default "data").
Outputs crypto_node(NodeContext& ctx);
// Per item: runs each `extract` entry {key, selector (CSS), returnValue text|html|attribute,
// attribute, returnArray} against the HTML in `value`; the {key: result} object goes to
// outputField (default "data").
Outputs html_node(NodeContext& ctx);
// Per item: mode toJson parses the XML in `value` (attributes "@name", text "#text", repeated
// children as arrays); mode toXml renders JSON `value` as XML. Result goes to outputField.
Outputs xml_node(NodeContext& ctx);

// sendEmail: {credential (smtp | google | oauth2), from, to, cc, bcc, replyTo, subject, text, html,
// attachments: [{fileName, mimeType, content (base64)}]}. One email per item; outputs
// {messageId, accepted}.
Outputs send_email(NodeContext& ctx);

// Google (core/google.cpp; the single-request ones are nodes/*.json). Per item, `google`
// credential. readRows: `range` (default Sheet1) as objects keyed by the header row (headerRow,
// default true) plus row_number. updateRow: the first row of `sheet` whose `keyColumn` equals
// values[keyColumn] gets the other `values` by header name. upload: base64 `data` as `name` into
// `folderId`.
Outputs sheets_read_rows(NodeContext& ctx, std::stop_token stop);
Outputs sheets_update_row(NodeContext& ctx, std::stop_token stop);
Outputs drive_upload(NodeContext& ctx, std::stop_token stop);
// gmailTrigger poll: the messages (format full) added since `cursor`, a Gmail history id, that
// match params.query, and the new cursor. An empty or expired cursor yields none and the current
// history id. Parameters are used as stored (no expressions).
std::pair<Items, std::string> gmail_poll(const nlohmann::json& params, const std::string& cursor,
                                         NodeContext& ctx, std::stop_token stop);

// core/postgres.cpp, one connection per run, `postgres` credential {host, port, database, user,
// password, sslMode}. Per item, operation executeQuery runs `query` with `queryParams` bound as
// $1.. (never spliced into the SQL); insert / update write `values` {column: value} into
// schema.table (update: the row whose keyColumn equals values[keyColumn]), RETURNING *. Each row
// is one item: bool/int/float/json as JSON, NULL as null, numeric and the rest as Postgres's text
// (timestamps in UTC, ISO). A statement without rows yields {rowCount}.
Outputs postgres_node(NodeContext& ctx, std::stop_token stop);

// core/mysql.cpp, the same shape on MySQL / MariaDB (Connector/C), `mysql` credential {host, port,
// database, user, password, sslMode}. executeQuery binds `queryParams` to ? placeholders through a
// prepared statement; insert / update write `values` into `table` and, MySQL having no RETURNING,
// yield {rowCount, insertId}. Rows: integers and floats as numbers, JSON parsed, binary columns as
// base64, NULL as null, DECIMAL and dates as MySQL prints them (session time zone UTC).
Outputs mysql_node(NodeContext& ctx, std::stop_token stop);

// core/data_tables.cpp, a Data Table (#86) per input item: parameters table (id or name) and
// operation insert | upsert (values) | get (filterColumn = filterValue, else every row; limit,
// default 100) | update (filter, values) | delete (filter) | exists (filter). Outputs the rows
// written, read, updated or deleted on "main"; exists sends the input item to "true" or "false".
// Needs ctx.tables (sutra serve, or sutra run without --no-persist).
Outputs data_table_node(NodeContext& ctx, std::stop_token stop);

// core/triggers.cpp. rssTrigger poll: the RSS 2.0 / Atom entries of params.url ({id, title, link,
// published, summary}, oldest first) whose id is not in `cursor`, a JSON array of the ids seen
// last time, and the new cursor. An empty cursor yields none.
std::pair<Items, std::string> rss_poll(const nlohmann::json& params, const std::string& cursor,
                                       std::stop_token stop);
// core/files.cpp. Every path is relative to SUTRA_FILES_ROOT (or absolute inside it); unset, the
// file nodes throw. files_path: `path` resolved (symlinks too), throwing when it leaves the root.
std::filesystem::path files_path(const std::string& path);
// fileTrigger poll: the files in params.path (recursive; glob on the file name) created,
// modified or deleted (params.events, default all) since `cursor`, a JSON map of file ->
// [mtime, size], as {event, path, name, size?, modifiedAt?}. A file changed within stableMs
// (default 1000) waits for a later poll. An empty cursor yields none.
std::pair<Items, std::string> file_poll(const nlohmann::json& params, const std::string& cursor);
// core/imap.cpp. parse_email: a raw RFC 822 message as {messageId, date, from, to, cc, replyTo,
// subject, text, html, attachments: [{fileName, mimeType, size, contentId?, content? (base64,
// with_content only)}]}. imapTrigger poll: the messages of params.mailbox (default INBOX) with a
// UID above `cursor`'s that match params.search (IMAP SEARCH keys), oldest first and at most 50,
// as parse_email plus {uid, mailbox}; markAsRead sets \Seen, downloadAttachments fills content.
// The cursor is {uidValidity, uid}; empty, or with another UIDVALIDITY, it yields none.
nlohmann::json parse_email(std::string_view raw, bool with_content);
std::pair<Items, std::string> imap_poll(const nlohmann::json& params, const std::string& cursor,
                                        NodeContext& ctx, std::stop_token stop);
// readWriteFile, per item: operation read (encoding text | base64 into `data`) | write | append
// (`data`, decoded from base64 with encoding base64; creates parent folders) | list (one item per
// entry {path, name, type, size?, modifiedAt}). read/write/append output the file's entry.
Outputs read_write_file(NodeContext& ctx);
// bluesky.createPost (#102): signs in with the blueskyAccount credential (identifier, appPassword)
// once per run, then posts `text` (with `langs`) per item to `baseUrl` (default
// https://bsky.social). Outputs {uri, cid}.
Outputs bluesky_post(NodeContext& ctx, std::stop_token stop);
// Registers (on) or removes the service's webhook that posts to `url`, signed or tagged with
// `secret`. github: a repo hook for params.events (default push) on owner/repo, found again by
// its url, so registering twice updates it. telegram: setWebhook / deleteWebhook of the bot, with
// params.updates as allowed_updates. Throw on failure.
void github_hook(bool on, const nlohmann::json& params, const std::string& url,
                 const std::string& secret, NodeContext& ctx, std::stop_token stop);
void telegram_hook(bool on, const nlohmann::json& params, const std::string& url,
                   const std::string& secret, NodeContext& ctx, std::stop_token stop);

// One already-resolved condition {left, operator, right, type}. A value that cannot be coerced
// to `type` (missing field, null, "abc" as number) makes every operator false, except
// isEmpty/notExists, which are true for it.
bool condition_holds(const nlohmann::json& condition);

}  // namespace sutra
