#include <algorithm>
#include <stdexcept>
#include <variant>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;

constexpr std::size_t kMaxLog = 1 << 20;
constexpr std::int64_t kDefaultTimeoutMs = 5'000, kMaxTimeoutMs = 60'000;

// The user's code is a function body; its first line stays line 1.
std::string wrap(std::string_view code) {
  return "\"use strict\";(function () {" + std::string{code} + "\n})()";
}

// console.* -> __log(line); strings as-is, everything else as JSON when it has a JSON form.
constexpr const char* kConsole = R"js("use strict";
(() => {
  const log = globalThis.__log;
  delete globalThis.__log;
  const fmt = (x) => {
    if (typeof x === "string") return x;
    try {
      const s = JSON.stringify(x);
      if (s !== undefined) return s;
    } catch {}
    return String(x);
  };
  const out = (tag) => (...args) => log(tag + args.map(fmt).join(" "));
  Object.defineProperty(globalThis, "console", { value: Object.freeze({
    log: out(""), info: out(""), debug: out(""), warn: out("[warn] "), error: out("[error] "),
  }) });
})();
)js";

std::string describe(const js::JsError& e, std::int64_t timeout_ms) {
  if (std::holds_alternative<js::JsTimeout>(e))
    return "timed out after " + std::to_string(timeout_ms) + " ms";
  if (std::holds_alternative<js::JsOutOfMemory>(e)) return "ran out of memory";
  const auto& x = std::get<js::JsException>(e);
  return x.line > 0 ? x.message + " (line " + std::to_string(x.line) + ")" : x.message;
}

constexpr const char* kShapes = "return an array of objects, [{json: {...}}], or one object";

Item to_item(const json& v, const std::string& where) {
  if (!v.is_object())
    throw std::runtime_error(where + std::string{v.type_name()} + " is not an item; " + kShapes);
  const auto it = v.find("json");
  if (it == v.end()) return Item{.json = v, .binary = {}, .paired = {}};
  if (!it->is_object())
    throw std::runtime_error(where + "\"json\" must be an object, got " + it->type_name());
  return Item{.json = *it, .binary = {}, .paired = {}};
}

Items to_items(const json& r) {
  if (r.is_object()) return {to_item(r, "")};
  if (!r.is_array())
    throw std::runtime_error("Code returned " + std::string{r.type_name()} + "; " + kShapes);
  Items out;
  for (std::size_t i = 0; i < r.size(); ++i)
    out.push_back(to_item(r[i], "returned item " + std::to_string(i) + ": "));
  return out;
}

}  // namespace

std::optional<std::string> check_code(std::string_view code) {
  js::Scope s;
  if (auto ok = s.compile(wrap(code)); !ok) return describe(ok.error(), 0);
  return std::nullopt;
}

Outputs code_node(NodeContext& ctx, std::stop_token stop) {
  const auto& p = ctx.parameters;
  if (!p.contains("code") || !p["code"].is_string())
    throw std::runtime_error("parameter \"code\" must be a string");
  const auto& code = p["code"].get_ref<const std::string&>();
  const auto mode = p.value("mode", std::string{"runOnceForAllItems"});
  if (mode != "runOnceForAllItems" && mode != "runOnceForEachItem")
    throw std::runtime_error("unknown mode \"" + mode + "\"");
  const auto timeout =
      std::min(ctx.node.timeout_ms > 0 ? ctx.node.timeout_ms : kDefaultTimeoutMs, kMaxTimeoutMs);

  js::Limits limits;
  limits.timeout = std::chrono::milliseconds{timeout};
  expr::Resolver r{ctx, stop, limits};
  auto& s = r.scope();
  std::size_t logged = 0;
  const auto log = [&](const json& line) {
    if (logged >= kMaxLog) return json(nullptr);
    auto text = line.is_string() ? line.get<std::string>() : line.dump();
    if (logged + text.size() > kMaxLog) text = text.substr(0, kMaxLog - logged) + " [truncated]";
    logged += text.size();
    if (logged >= kMaxLog) text += "\n[console output capped at 1 MB]";
    if (ctx.log) ctx.log(text);
    return json(nullptr);
  };
  for (auto ok : {s.function("__log", log), s.eval(kConsole).transform([](auto&&) {})})
    if (!ok) throw std::runtime_error("Code setup: " + describe(ok.error(), timeout));

  const Items none;
  const Items& in = ctx.inputs.empty() ? none : ctx.inputs[0];
  const auto run = [&](const std::string& where) {
    auto res = s.eval(wrap(code));
    if (!res) throw std::runtime_error(where + describe(res.error(), timeout));
    return to_items(*res);
  };

  Outputs out{{"main", {}}};
  auto& main = out["main"];
  if (mode == "runOnceForAllItems") {
    // `items` is a mutable copy; $json etc. are bound to the first item.
    const Item empty;
    r.bind(in.empty() ? empty : in[0], 0);
    json items = json::array();
    for (const auto& it : in) items.push_back(item_json(it));
    if (auto ok = s.set("items", items); !ok)
      throw std::runtime_error("Code setup: " + describe(ok.error(), timeout));
    main = run("");
  } else {
    for (std::size_t i = 0; i < in.size(); ++i) {
      r.bind(in[i], i);
      const auto where = "item " + std::to_string(i) + ": ";
      for (auto& item : run(where)) {
        item.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
        main.push_back(std::move(item));
      }
    }
  }
  return out;
}

}  // namespace sutra
