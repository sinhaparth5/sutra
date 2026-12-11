#include "runtime/expr.hpp"

#include <stdexcept>
#include <variant>

namespace sutra::expr {
namespace {

using json = nlohmann::json;

// Wrap so `{a:1}.a` parses as an expression, not a block; the newline keeps a trailing `//`
// comment from eating the paren. Line numbers stay 1-based within the expression.
std::string wrap(const std::string& code) { return "(" + code + "\n)"; }

std::string describe(const js::JsError& e) {
  if (std::holds_alternative<js::JsTimeout>(e)) return "expression timed out";
  if (std::holds_alternative<js::JsOutOfMemory>(e)) return "expression ran out of memory";
  return std::get<js::JsException>(e).message;
}

}  // namespace

std::vector<Segment> parse(std::string_view s) {
  std::vector<Segment> out;
  std::size_t lit = 0;  // start of the pending literal
  for (std::size_t i = 0; i + 1 < s.size(); ++i) {
    if (s[i] != '{' || s[i + 1] != '{') continue;
    const std::size_t begin = i + 2;
    int depth = 0;
    char quote = 0;
    std::size_t j = begin;
    for (; j < s.size(); ++j) {
      const char c = s[j];
      if (quote) {
        if (c == '\\')
          ++j;
        else if (c == quote)
          quote = 0;
      } else if (c == '\'' || c == '"' || c == '`') {
        quote = c;
      } else if (c == '{') {
        ++depth;
      } else if (c == '}') {
        if (depth == 0 && j + 1 < s.size() && s[j + 1] == '}') break;
        if (depth > 0) --depth;
      }
    }
    if (j >= s.size()) throw std::invalid_argument("unclosed '{{'");
    if (i > lit) out.push_back({false, std::string{s.substr(lit, i - lit)}});
    out.push_back({true, std::string{s.substr(begin, j - begin)}});
    i = j + 1;
    lit = j + 2;
  }
  if (lit < s.size()) out.push_back({false, std::string{s.substr(lit)}});
  return out;
}

std::optional<std::string> check(std::string_view s) {
  std::vector<Segment> segs;
  try {
    segs = parse(s);
  } catch (const std::invalid_argument& e) {
    return e.what();
  }
  std::optional<js::Scope> scope;
  for (const auto& seg : segs) {
    if (!seg.expr) continue;
    if (!scope) scope.emplace();
    if (auto ok = scope->compile(wrap(seg.text)); !ok) return describe(ok.error());
  }
  return std::nullopt;
}

Resolver::Resolver(js::Limits limits, std::stop_token stop)
    : limits_(limits), stop_(std::move(stop)) {}

json Resolver::resolve(const json& params, const json& item, std::size_t item_index) {
  item_ = &item;
  index_ = item_index;
  bound_ = false;
  return walk(params, "parameters");
}

json Resolver::eval(const std::string& code, const std::string& path) {
  const auto fail = [&](const js::JsError& e) {
    return std::runtime_error(path + ": " + describe(e) + " in {{" + code + "}}");
  };
  if (!scope_) scope_.emplace(limits_, stop_);
  if (!bound_) {
    // ponytail: $json/$itemIndex only; #31 adds $node, $input, $env, $now, $execution.
    for (auto r : {scope_->set("$json", *item_), scope_->set("$itemIndex", index_)})
      if (!r) throw fail(r.error());
    bound_ = true;
  }
  auto r = scope_->eval(wrap(code));
  if (!r) throw fail(r.error());
  return std::move(*r);
}

json Resolver::walk(const json& v, const std::string& path) {
  if (v.is_object()) {
    json out = json::object();
    for (const auto& [k, x] : v.items()) out[k] = walk(x, path + "." + k);
    return out;
  }
  if (v.is_array()) {
    json out = json::array();
    for (std::size_t i = 0; i < v.size(); ++i)
      out.push_back(walk(v[i], path + "[" + std::to_string(i) + "]"));
    return out;
  }
  if (!v.is_string()) return v;

  const auto& s = v.get_ref<const std::string&>();
  if (!s.contains("{{")) return v;
  std::vector<Segment> segs;
  try {
    segs = parse(s);
  } catch (const std::invalid_argument& e) {
    throw std::runtime_error(path + ": " + e.what());
  }
  if (segs.size() == 1 && segs[0].expr) return eval(segs[0].text, path);
  std::string out;
  for (const auto& seg : segs) {
    if (!seg.expr) {
      out += seg.text;
      continue;
    }
    const json r = eval(seg.text, path);
    if (r.is_string())
      out += r.get_ref<const std::string&>();
    else if (!r.is_null())
      out += r.dump();
  }
  return out;
}

}  // namespace sutra::expr
