#pragma once

#include <cstddef>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/runner.hpp"
#include "runtime/js.hpp"

namespace sutra::expr {

struct Segment {
  bool expr;  // true: the JavaScript between {{ and }}; false: literal text
  std::string text;
};

// Splits "a {{ x }} b" into literal and expression segments. Inside an expression, braces nest
// and quoted strings ('', "", ``) are skipped, so `{{ {a:1}.a }}` and `{{ '}}' }}` work.
// A "}}" outside any expression is literal. Throws std::invalid_argument on an unclosed "{{".
std::vector<Segment> parse(std::string_view s);

// Syntax error of a string's expressions ("unclosed '{{'", "SyntaxError: ..."), if any.
std::optional<std::string> check(std::string_view s);

// Resolves {{ }} in node parameters, one item at a time. A string that is exactly one {{ }}
// keeps the result's JSON type; mixed text renders strings raw, null as "", the rest as JSON.
// Expressions run in strict mode and see these read-only, deep-frozen bindings:
//   $json, $binary, $itemIndex          the current item
//   $input.all()/first()/last()/item    the items on input 0
//   $node["Name"].json/binary/all()/first()/last()   a node that already ran in this execution
//   $env      only the variables named in SUTRA_EXPR_ENV_ALLOWLIST (comma-separated)
//   $now, $today   ISO-8601 UTC strings with .toMillis(), fixed for the node run
//   $execution.id/mode, $workflow.id/name
// $input and $node convert to JS on first access. One sandbox per resolver (created on first
// use, compiled expressions cached), so make one per node run, on the thread that runs it;
// `ctx` must outlive it.
class Resolver {
 public:
  explicit Resolver(const NodeContext& ctx, std::stop_token stop = {}, js::Limits limits = {});

  // Throws std::runtime_error naming the parameter path (from `root`) and the expression source
  // when an expression fails.
  nlohmann::json resolve(const nlohmann::json& params, const Item& item, std::size_t item_index,
                         const std::string& root = "parameters");

  // Adds (or replaces) a frozen global binding, e.g. $parameter and $credential for manifest
  // nodes. Never define a secret in a resolver whose results land in items.
  void define(const std::string& name, const nlohmann::json& value);

  // For nodes that run their own JavaScript (Code): the sandbox holding the bindings above, made
  // on first call, and rebinding $json, $binary, $itemIndex and $input.item to `item`.
  js::Scope& scope();
  void bind(const Item& item, std::size_t item_index);

 private:
  nlohmann::json walk(const nlohmann::json& v, const std::string& path);
  nlohmann::json eval(const std::string& code, const std::string& path);

  const NodeContext& ctx_;
  std::stop_token stop_;
  js::Limits limits_;
  std::optional<js::Scope> scope_;
  const Item* item_ = nullptr;
  std::size_t index_ = 0;
  bool bound_ = false;
};

}  // namespace sutra::expr
