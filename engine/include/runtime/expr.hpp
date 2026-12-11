#pragma once

#include <cstddef>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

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
// One sandbox per resolver (created on first use, compiled expressions cached), so make one per
// node run, on the thread that runs it.
class Resolver {
 public:
  explicit Resolver(js::Limits limits = {}, std::stop_token stop = {});

  // Binds $json and $itemIndex. Throws std::runtime_error naming the parameter path and the
  // expression source when an expression fails.
  nlohmann::json resolve(const nlohmann::json& params, const nlohmann::json& item,
                         std::size_t item_index);

 private:
  nlohmann::json walk(const nlohmann::json& v, const std::string& path);
  nlohmann::json eval(const std::string& code, const std::string& path);

  js::Limits limits_;
  std::stop_token stop_;
  std::optional<js::Scope> scope_;
  const nlohmann::json* item_ = nullptr;
  std::size_t index_ = 0;
  bool bound_ = false;
};

}  // namespace sutra::expr
