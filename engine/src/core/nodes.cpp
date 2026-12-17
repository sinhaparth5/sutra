#include "core/nodes.hpp"

#include "runtime/expr.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <optional>
// GCC 14/15 at -O2 report a false -Wmaybe-uninitialized inside libstdc++'s regex compiler.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#include <regex>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace sutra {
namespace {

using json = nlohmann::json;

std::string_view trim(std::string_view s) {
  const auto b = s.find_first_not_of(" \t\r\n");
  if (b == std::string_view::npos) return {};
  return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

// "a.b.0" -> /a/b/0
json::json_pointer pointer(std::string_view path) {
  if (path.empty()) throw std::runtime_error("empty field name");
  std::string p = "/";
  for (char c : path) {
    if (c == '~')
      p += "~0";
    else if (c == '/')
      p += "~1";
    else if (c == '.')
      p += '/';
    else
      p += c;
  }
  return json::json_pointer{p};
}

void erase(json& j, const json::json_pointer& ptr) {
  if (!j.contains(ptr)) return;
  auto& parent = j[ptr.parent_pointer()];
  if (parent.is_object())
    parent.erase(ptr.back());
  else if (parent.is_array())
    parent.erase(std::stoul(ptr.back()));
}

template <class T>
std::optional<T> parse_full(std::string_view s) {
  s = trim(s);
  T v{};
  const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (s.empty() || ec != std::errc{} || end != s.data() + s.size()) return std::nullopt;
  return v;
}

std::optional<double> to_number(const json& v) {
  if (v.is_number()) return v.get<double>();
  if (v.is_boolean()) return v.get<bool>() ? 1.0 : 0.0;
  if (v.is_string()) return parse_full<double>(v.get_ref<const std::string&>());
  return std::nullopt;
}

std::optional<bool> to_bool(const json& v) {
  if (v.is_boolean()) return v.get<bool>();
  if (v.is_number()) return v.get<double>() != 0;
  if (v == "true") return true;
  if (v == "false") return false;
  return std::nullopt;
}

std::optional<std::string> to_string(const json& v) {
  if (v.is_null()) return std::nullopt;
  return v.is_string() ? v.get<std::string>() : v.dump();
}

// ISO 8601 (date, or date-time with Z / ±hh:mm / no zone = UTC) or epoch milliseconds.
std::optional<double> to_date(const json& v) {
  if (v.is_number()) return v.get<double>();
  if (!v.is_string()) return std::nullopt;
  for (const char* fmt : {"%FT%T%Ez", "%FT%TZ", "%FT%T", "%F"}) {
    std::istringstream in{v.get<std::string>()};
    std::chrono::sys_time<std::chrono::milliseconds> t;
    in >> std::chrono::parse(fmt, t);
    if (in && in.peek() == std::char_traits<char>::eof())
      return static_cast<double>(t.time_since_epoch().count());
  }
  return std::nullopt;
}

bool is_order(std::string_view op) {
  return op == "eq" || op == "ne" || op == "gt" || op == "gte" || op == "lt" || op == "lte";
}

template <class T>
bool order(std::string_view op, const T& a, const T& b) {
  if (op == "eq") return a == b;
  if (op == "ne") return a != b;
  if (op == "gt") return a > b;
  if (op == "gte") return a >= b;
  if (op == "lt") return a < b;
  return a <= b;
}

[[noreturn]] void bad_operator(std::string_view type, std::string_view op) {
  throw std::runtime_error("operator \"" + std::string{op} + "\" is not valid for type \"" +
                           std::string{type} + "\"");
}

// {combine: and|or, conditions: [...]}
bool group_holds(const json& g) {
  const auto conds = g.value("conditions", json::array());
  if (!conds.is_array()) throw std::runtime_error("conditions must be an array");
  const auto combine = g.value("combine", "and");
  if (combine == "and") return std::ranges::all_of(conds, condition_holds);
  if (combine == "or") return std::ranges::any_of(conds, condition_holds);
  throw std::runtime_error("combine must be \"and\" or \"or\"");
}

const Items& main_input(const NodeContext& ctx) {
  static const Items kNone;
  return ctx.inputs.empty() ? kNone : ctx.inputs[0];
}

Item derive(const Item& in, std::size_t i, std::size_t input = 0) {
  Item out = in;
  out.paired = PairedItem{.item = static_cast<int>(i), .input = static_cast<int>(input)};
  return out;
}

json coerce(const json& v, std::string_view type) {
  if (type == "string") return to_string(v).value_or("");
  if (type == "number") {
    if (v.is_number()) return v;
    if (v.is_string()) {
      if (auto i = parse_full<std::int64_t>(v.get_ref<const std::string&>())) return *i;
      if (auto d = parse_full<double>(v.get_ref<const std::string&>())) return *d;
    }
  } else if (type == "boolean") {
    if (auto b = to_bool(v)) return *b;
  } else if (type == "json") {
    return v.is_string() ? json::parse(v.get<std::string>()) : v;
  } else {
    throw std::runtime_error("unknown field type \"" + std::string{type} + "\"");
  }
  throw std::runtime_error(v.dump() + " is not a valid " + std::string{type});
}

}  // namespace

bool condition_holds(const json& c) {
  const std::string op = c.value("operator", "eq");
  const std::string type = c.value("type", "string");
  const json left = c.value("left", json{});
  const json right = c.value("right", json{});
  if (op == "exists") return !left.is_null();
  if (op == "notExists") return left.is_null();

  if (type == "number" || type == "date") {
    if (!is_order(op)) bad_operator(type, op);
    const auto conv = type == "number" ? to_number : to_date;
    const auto a = conv(left), b = conv(right);
    return a && b && order(op, *a, *b);
  }
  if (type == "boolean") {
    const auto a = to_bool(left);
    if (op == "isTrue") return a == true;
    if (op == "isFalse") return a == false;
    if (op != "eq" && op != "ne") bad_operator(type, op);
    const auto b = to_bool(right);
    return a && b && order(op, *a, *b);
  }
  if (type == "string") {
    const auto a = to_string(left);
    if (op == "isEmpty") return !a || a->empty();
    if (op == "isNotEmpty") return a && !a->empty();
    if (!is_order(op) && op != "contains" && op != "notContains" && op != "startsWith" &&
        op != "endsWith" && op != "regex")
      bad_operator(type, op);
    const auto b = to_string(right);
    if (!a || !b) return false;
    if (op == "contains") return a->contains(*b);
    if (op == "notContains") return !a->contains(*b);
    if (op == "startsWith") return a->starts_with(*b);
    if (op == "endsWith") return a->ends_with(*b);
    // ponytail: regex recompiled per item; cache per node run if If/Switch shows up in profiles.
    if (op == "regex") return std::regex_search(*a, std::regex{*b});
    return order(op, *a, *b);
  }
  throw std::runtime_error("unknown condition type \"" + type + "\"");
}

Outputs manual_trigger(NodeContext&) { return {{"main", {Item{}}}}; }

Outputs respond_to_webhook(NodeContext& ctx) {
  const auto& in = main_input(ctx);
  const Item first = in.empty() ? Item{} : in[0];
  expr::Resolver r{ctx};
  const auto p = r.resolve(ctx.parameters, first, 0);
  const auto status = p.value("status", json(200));
  if (!status.is_number_integer() || status.get<int>() < 100 || status.get<int>() > 599)
    throw std::runtime_error("status must be an integer HTTP status (100-599)");
  const auto headers = p.value("headers", json::object());
  if (!headers.is_object()) throw std::runtime_error("headers must be an object");
  const auto with = p.value("respondWith", "firstItem");
  json body;
  if (with == "firstItem") {
    body = first.json;
  } else if (with == "allItems") {
    body = json::array();
    for (const auto& i : in) body.push_back(i.json);
  } else if (with == "text") {
    const auto b = p.value("body", json(""));
    body = b.is_string() ? b : json(b.dump());
  } else if (with == "json") {
    body = p.value("body", json(nullptr));
  } else {
    throw std::runtime_error("respondWith must be firstItem, allItems, text or json");
  }
  const auto type = p.value(
      "contentType", json(with == "text" ? "text/plain; charset=utf-8" : "application/json"));
  if (!type.is_string()) throw std::runtime_error("contentType must be a string");
  Item res;
  res.json = {{"status", status}, {"headers", headers}, {"body", body}, {"contentType", type}};
  if (ctx.respond && !ctx.respond(res.json) && ctx.log)
    ctx.log("warning: the webhook was already answered; this response is ignored");
  return {{"main", in}, {"response", {std::move(res)}}};
}

Outputs if_node(NodeContext& ctx) {
  Outputs out{{"true", {}}, {"false", {}}};
  const auto& in = main_input(ctx);
  expr::Resolver r{ctx};
  for (std::size_t i = 0; i < in.size(); ++i) {
    const bool hit = group_holds(r.resolve(ctx.parameters, in[i], i));
    out[hit ? "true" : "false"].push_back(derive(in[i], i));
  }
  return out;
}

Outputs switch_node(NodeContext& ctx) {
  const auto mode = ctx.parameters.value("mode", "rules");
  if (mode != "rules" && mode != "expression")
    throw std::runtime_error("mode must be \"rules\" or \"expression\"");
  Outputs out;
  const auto& in = main_input(ctx);
  expr::Resolver r{ctx};
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    std::optional<std::size_t> hit;
    if (mode == "rules") {
      const auto rules = p.value("rules", json::array());
      for (std::size_t r = 0; r < rules.size() && !hit; ++r)
        if (group_holds(rules[r])) hit = r;
    } else if (const auto n = to_number(p.value("output", json{}));
               n && *n >= 0 && *n < 1e6 && *n == std::floor(*n)) {
      hit = static_cast<std::size_t>(*n);
    }
    if (hit)
      out["case_" + std::to_string(*hit)].push_back(derive(in[i], i));
    else if (p.value("fallback", false))
      out["fallback"].push_back(derive(in[i], i));
  }
  return out;
}

// rename (from the input item) -> set -> remove. keepOnlySet starts from {} instead of the item.
Outputs set_fields(NodeContext& ctx) {
  Outputs out{{"main", {}}};
  const auto& in = main_input(ctx);
  expr::Resolver r{ctx};
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    const json& src = in[i].json;
    json j = p.value("keepOnlySet", false) ? json::object() : src;
    for (const auto& r : p.value("rename", json::array())) {
      const auto from = pointer(r.at("from").get<std::string>());
      if (!src.contains(from)) continue;
      erase(j, from);
      j[pointer(r.at("to").get<std::string>())] = src.at(from);
    }
    for (const auto& f : p.value("fields", json::array()))
      j[pointer(f.at("name").get<std::string>())] =
          coerce(f.value("value", json{}), f.value("type", "string"));
    for (const auto& path : p.value("remove", json::array()))
      erase(j, pointer(path.get<std::string>()));
    Item o = derive(in[i], i);
    o.json = std::move(j);
    out["main"].push_back(std::move(o));
  }
  return out;
}

Outputs no_op(NodeContext& ctx) { return {{"main", main_input(ctx)}}; }

Outputs filter_node(NodeContext& ctx) {
  Outputs out{{"main", {}}, {"discarded", {}}};
  const auto& in = main_input(ctx);
  expr::Resolver r{ctx};
  for (std::size_t i = 0; i < in.size(); ++i)
    out[group_holds(r.resolve(ctx.parameters, in[i], i)) ? "main" : "discarded"].push_back(
        derive(in[i], i));
  return out;
}

namespace {
// ctx.parameters resolved against the first input item (or an empty one).
json resolve_first(NodeContext& ctx) {
  const auto& in = main_input(ctx);
  expr::Resolver r{ctx};
  return r.resolve(ctx.parameters, in.empty() ? Item{} : in[0], 0);
}
}  // namespace

Outputs stop_and_error(NodeContext& ctx) {
  const auto msg = resolve_first(ctx).value("message", json("stopped by Stop and Error"));
  throw std::runtime_error(msg.is_string() ? msg.get<std::string>() : msg.dump());
}

Outputs wait_node(NodeContext& ctx, std::stop_token stop) {
  using namespace std::chrono;
  const auto p = resolve_first(ctx);
  milliseconds d{0};
  if (p.contains("until")) {
    const auto t = to_date(p["until"]);
    if (!t) throw std::runtime_error("until is not a date: " + p["until"].dump());
    d = milliseconds{static_cast<std::int64_t>(*t)} -
        duration_cast<milliseconds>(system_clock::now().time_since_epoch());
  } else {
    const auto amount = to_number(p.value("amount", json(1)));
    if (!amount || *amount < 0) throw std::runtime_error("amount must be a number >= 0");
    const auto unit = p.value("unit", "seconds");
    const double ms =
        unit == "seconds"   ? 1e3
        : unit == "minutes" ? 6e4
        : unit == "hours"   ? 3.6e6
        : unit == "days"    ? 8.64e7
                         : throw std::runtime_error("unit must be seconds, minutes, hours or days");
    d = milliseconds{static_cast<std::int64_t>(*amount * ms)};
  }
  if (d.count() > 0 && interrupted(stop, d)) return {};  // the runner reports cancel / timeout
  return {{"main", main_input(ctx)}};
}

Outputs execute_workflow(NodeContext& ctx, std::stop_token stop) {
  if (!ctx.run_workflow)
    throw std::runtime_error("executeWorkflow needs sutra serve (no stored workflows here)");
  const auto p = resolve_first(ctx);
  const auto id = p.value("workflowId", json(""));
  if (!id.is_string() || id.get_ref<const std::string&>().empty())
    throw std::runtime_error("workflowId is required");
  const auto size = p.value("batchSize", json(0));
  if (!size.is_number_integer() || size.get<std::int64_t>() < 0)
    throw std::runtime_error("batchSize must be an integer >= 0");
  const auto& in = main_input(ctx);
  const auto n =
      size.get<std::size_t>() ? size.get<std::size_t>() : std::max<std::size_t>(1, in.size());
  Items out;
  for (std::size_t b = 0; b < std::max<std::size_t>(1, in.size()); b += n) {
    Items batch;
    for (std::size_t i = b; i < std::min(in.size(), b + n); ++i) batch.push_back(derive(in[i], i));
    if (batch.empty()) batch.emplace_back();  // no input: one run with an empty item
    auto res = ctx.run_workflow(id.get<std::string>(), std::move(batch), stop);
    out.insert(out.end(), std::make_move_iterator(res.begin()), std::make_move_iterator(res.end()));
    if (stop.stop_requested()) break;
  }
  return {{"main", std::move(out)}};
}

Outputs merge(NodeContext& ctx) {
  const auto& p = ctx.parameters;
  const auto input = [&](std::size_t k) -> const Items& {
    static const Items kNone;
    return k < ctx.inputs.size() ? ctx.inputs[k] : kNone;
  };
  const auto mode = p.value("mode", "append");
  Items out;
  if (mode == "append") {
    for (std::size_t k = 0; k < ctx.inputs.size(); ++k)
      for (std::size_t i = 0; i < ctx.inputs[k].size(); ++i)
        out.push_back(derive(ctx.inputs[k][i], i, k));
  } else if (mode == "waitForAll") {
    for (std::size_t i = 0; i < input(0).size(); ++i) out.push_back(derive(input(0)[i], i));
  } else if (mode == "joinByKey") {
    const auto join = p.value("join", "inner");
    if (join != "inner" && join != "left")
      throw std::runtime_error("join must be \"inner\" or \"left\"");
    const auto f1 = pointer(p.value("input1Field", ""));
    const auto f2 = pointer(p.value("input2Field", ""));
    const auto &a = input(0), &b = input(1);
    // ponytail: nested-loop join, O(n*m); hash input 2 by key if big joins show up.
    for (std::size_t i = 0; i < a.size(); ++i) {
      bool matched = false;
      if (a[i].json.contains(f1) && !a[i].json.at(f1).is_null()) {
        const auto& key = a[i].json.at(f1);
        for (const auto& r : b) {
          if (!r.json.contains(f2) || r.json.at(f2) != key) continue;
          Item o = derive(a[i], i);
          o.json.update(r.json);  // input 2 wins on clashing keys
          out.push_back(std::move(o));
          matched = true;
        }
      }
      if (!matched && join == "left") out.push_back(derive(a[i], i));
    }
  } else {
    throw std::runtime_error("mode must be \"append\", \"joinByKey\" or \"waitForAll\"");
  }
  return {{"main", std::move(out)}};
}

}  // namespace sutra
