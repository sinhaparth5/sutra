#pragma once

#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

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
Outputs if_node(NodeContext& ctx);  // items -> "true" / "false"
// rules mode: first matching rule i -> "case_i"; expression mode: parameters.output -> "case_N".
// No match goes to "fallback" when parameters.fallback is true, otherwise the item is dropped.
Outputs switch_node(NodeContext& ctx);
Outputs set_fields(NodeContext& ctx);  // set / rename / remove dot-path fields
// append: every input in input order. joinByKey: input 1 x input 2 where input1Field ==
// input2Field (missing or null never matches), each pair merged with input 2 winning; "left"
// also keeps unmatched input 1 items. waitForAll: input 1 unchanged. A skipped input is empty.
Outputs merge(NodeContext& ctx);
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

// One already-resolved condition {left, operator, right, type}. A value that cannot be coerced
// to `type` (missing field, null, "abc" as number) makes every operator false, except
// isEmpty/notExists, which are true for it.
bool condition_holds(const nlohmann::json& condition);

}  // namespace sutra
