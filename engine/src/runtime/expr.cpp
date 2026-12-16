#include "runtime/expr.hpp"

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <variant>

namespace sutra::expr {
namespace {

using json = nlohmann::json;

// Wrap so `{a:1}.a` parses as an expression, not a block; the newline keeps a trailing `//`
// comment from eating the paren. Line numbers stay 1-based within the expression.
// Strict mode, so writing to a frozen binding throws.
std::string wrap(const std::string& code) { return "\"use strict\";(" + code + "\n)"; }

// Runs once per scope: turns __ctx/__node/__input into the frozen $ bindings, and leaves
// __bind() to rebind the per-item ones from __item.
constexpr const char* kPrelude = R"js("use strict";
(() => {
  const g = globalThis, ctx = g.__ctx, node = g.__node, input = g.__input;
  delete g.__ctx; delete g.__node; delete g.__input;
  const freeze = (o) => {
    if (o !== null && (typeof o === "object" || typeof o === "function") && !Object.isFrozen(o)) {
      Object.freeze(o);
      for (const k of Object.keys(o)) freeze(o[k]);
    }
    return o;
  };
  const define = (k, v) =>
    Object.defineProperty(g, k, { value: freeze(v), enumerable: true, configurable: true });
  const items = (all, extra) => ({
    ...extra, all: () => all(), first: () => all()[0], last: () => all()[all().length - 1],
  });
  const time = (ms) => Object.assign(new String(new Date(ms).toISOString()), { toMillis: () => ms });

  let inputs;
  const allInputs = () => (inputs ??= freeze(input()));
  const nodes = new Map();
  define("$node", new Proxy(Object.freeze({}), {
    get(_, name) {
      if (typeof name !== "string") return undefined;
      if (!nodes.has(name)) {
        const all = freeze(node(name));
        nodes.set(name, freeze(items(() => all, { json: all[0]?.json, binary: all[0]?.binary })));
      }
      return nodes.get(name);
    },
  }));
  define("$env", ctx.env);
  define("$now", time(ctx.now));
  define("$today", time(ctx.today));
  define("$execution", ctx.execution);
  define("$workflow", ctx.workflow);
  Object.defineProperty(g, "__define", { value: (k) => { define(k, g.__value); delete g.__value; } });
  Object.defineProperty(g, "__bind", { value: () => {
    const { item, index } = g.__item;
    delete g.__item;
    define("$json", item.json);
    define("$binary", item.binary);
    define("$itemIndex", index);
    define("$input", items(allInputs, { item }));
  } });
})();
)js";

json items_json(const Items& items) {
  json out = json::array();
  for (const auto& it : items) out.push_back(item_json(it));
  return out;
}

json allowed_env() {
  json env = json::object();
  const char* list = std::getenv("SUTRA_EXPR_ENV_ALLOWLIST");
  for (std::string_view rest = list ? list : ""; !rest.empty();) {
    const auto comma = rest.find(',');
    const std::string name{rest.substr(0, comma)};
    rest = comma == std::string_view::npos ? "" : rest.substr(comma + 1);
    if (const char* v = name.empty() ? nullptr : std::getenv(name.c_str())) env[name] = v;
  }
  return env;
}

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

Resolver::Resolver(const NodeContext& ctx, std::stop_token stop, js::Limits limits)
    : ctx_(ctx), stop_(std::move(stop)), limits_(limits) {}

json Resolver::resolve(const json& params, const Item& item, std::size_t item_index,
                       const std::string& root) {
  item_ = &item;
  index_ = item_index;
  bound_ = false;
  return walk(params, root);
}

void Resolver::define(const std::string& name, const json& value) {
  auto& s = scope();
  for (auto r : {s.set("__value", value),
                 s.eval("__define(" + json(name).dump() + ")").transform([](auto&&) {})})
    if (!r) throw std::runtime_error("binding " + name + ": " + describe(r.error()));
}

js::Scope& Resolver::scope() {
  if (scope_) return *scope_;
  using namespace std::chrono;
  const auto now = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
  const auto& e = ctx_.execution;
  const json c = {{"env", allowed_env()},
                  {"now", now},
                  {"today", now - now % 86'400'000},
                  {"execution", {{"id", e.id}, {"mode", e.mode}}},
                  {"workflow", {{"id", e.workflow_id}, {"name", e.workflow_name}}}};
  auto& s = scope_.emplace(limits_, stop_);
  const auto upstream = [this](const json& name) -> json {
    const auto n = name.is_string() ? name.get<std::string>() : name.dump();
    const Outputs* out = ctx_.upstream ? ctx_.upstream(n) : nullptr;
    if (!out) throw std::runtime_error("$node[\"" + n + "\"]: no node by that name has run yet");
    // ponytail: every port's items, concatenated in port-name order; .json is the first item, not
    // the paired one. Trace pairedItem when a workflow needs per-item lookups across hops.
    json all = json::array();
    for (const auto& [_, items] : *out)
      for (const auto& it : items) all.push_back(item_json(it));
    return all;
  };
  const auto input = [this](const json&) {
    return ctx_.inputs.empty() ? json::array() : items_json(ctx_.inputs[0]);
  };
  for (auto r : {s.set("__ctx", c), s.function("__node", upstream), s.function("__input", input)})
    if (!r) throw std::runtime_error("expression setup: " + describe(r.error()));
  if (auto r = s.eval(kPrelude); !r)
    throw std::runtime_error("expression setup: " + describe(r.error()));
  return s;
}

void Resolver::bind(const Item& item, std::size_t item_index) {
  auto& s = scope();
  for (auto r : {s.set("__item", {{"item", item_json(item)}, {"index", item_index}}),
                 s.eval("__bind()").transform([](auto&&) {})})
    if (!r)
      throw std::runtime_error("binding item " + std::to_string(item_index) + ": " +
                               describe(r.error()));
  item_ = &item;
  index_ = item_index;
  bound_ = true;
}

json Resolver::eval(const std::string& code, const std::string& path) {
  const auto fail = [&](const js::JsError& e) {
    return std::runtime_error(path + ": " + describe(e) + " in {{" + code + "}}");
  };
  if (!bound_) bind(*item_, index_);
  auto r = scope().eval(wrap(code));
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
