#include "core/nodes.hpp"

#include "core/uuid.hpp"
#include "runtime/expr.hpp"
#include "server/mail.hpp"

#include <lexbor/css/css.h>
#include <lexbor/html/html.h>
#include <lexbor/selectors/selectors.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <pugixml.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <random>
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
#include <unordered_map>
#include <unordered_set>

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

Outputs respond_to_chat(NodeContext& ctx) {
  const auto& in = main_input(ctx);
  const Item first = in.empty() ? Item{} : in[0];
  expr::Resolver r{ctx};
  const auto msg = r.resolve(ctx.parameters, first, 0).value("message", json(""));
  Item res;
  res.json = {{"status", 200},
              {"headers", json::object()},
              {"body", {{"reply", msg.is_string() ? msg : json(msg.dump())}}},
              {"contentType", "application/json"}};
  if (ctx.respond && !ctx.respond(res.json) && ctx.log)
    ctx.log("warning: the chat was already answered; this reply is ignored");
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
  const auto wait = p.value("waitForCompletion", json(true));
  if (!wait.is_boolean()) throw std::runtime_error("waitForCompletion must be a boolean");
  const auto& in = main_input(ctx);
  const auto n =
      size.get<std::size_t>() ? size.get<std::size_t>() : std::max<std::size_t>(1, in.size());
  Items out;
  for (std::size_t b = 0; b < std::max<std::size_t>(1, in.size()); b += n) {
    Items batch;
    for (std::size_t i = b; i < std::min(in.size(), b + n); ++i) batch.push_back(derive(in[i], i));
    if (batch.empty()) batch.emplace_back();  // no input: one run with an empty item
    auto res = ctx.run_workflow(id.get<std::string>(), std::move(batch), stop, wait.get<bool>());
    out.insert(out.end(), std::make_move_iterator(res.begin()), std::make_move_iterator(res.end()));
    if (stop.stop_requested()) break;
  }
  if (!wait.get<bool>()) return {{"main", in}};  // runs only queued: pass the input on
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

namespace {

const json& value_at(const json& j, const json::json_pointer& p) {
  static const json kNull;
  return j.contains(p) ? j.at(p) : kNull;
}

std::vector<json::json_pointer> pointers(const json& paths) {
  if (!paths.is_array()) throw std::runtime_error("fields must be a list of field names");
  std::vector<json::json_pointer> out;
  for (const auto& f : paths) out.push_back(pointer(f.get<std::string>()));
  return out;
}

std::string field_of(const json& p, const char* key) {
  const auto f = p.value(key, json(""));
  if (!f.is_string() || f.get_ref<const std::string&>().empty())
    throw std::runtime_error(std::string{key} + " is required");
  return f.get<std::string>();
}

}  // namespace

Outputs sort_node(NodeContext& ctx) {
  const auto p = resolve_first(ctx);
  const auto& in = main_input(ctx);
  std::vector<std::size_t> idx(in.size());
  std::iota(idx.begin(), idx.end(), 0);
  if (p.value("type", "fields") == "random") {
    std::ranges::shuffle(idx, std::mt19937{std::random_device{}()});
  } else {
    std::vector<std::pair<json::json_pointer, bool>> keys;
    for (const auto& f : p.value("fields", json::array())) {
      const auto order = f.value("order", "asc");
      if (order != "asc" && order != "desc")
        throw std::runtime_error("order must be \"asc\" or \"desc\"");
      keys.emplace_back(pointer(f.at("field").get<std::string>()), order == "desc");
    }
    if (keys.empty()) throw std::runtime_error("fields is required");
    std::ranges::stable_sort(idx, [&](std::size_t a, std::size_t b) {
      for (const auto& [ptr, desc] : keys) {
        const auto &x = value_at(in[a].json, ptr), &y = value_at(in[b].json, ptr);
        if (x != y) return desc ? y < x : x < y;
      }
      return false;
    });
  }
  Items out;
  for (auto i : idx) out.push_back(derive(in[i], i));
  return {{"main", std::move(out)}};
}

Outputs limit_node(NodeContext& ctx) {
  const auto p = resolve_first(ctx);
  const auto n = p.value("maxItems", json(1));
  if (!n.is_number_integer() || n.get<std::int64_t>() < 0)
    throw std::runtime_error("maxItems must be an integer >= 0");
  const auto keep = p.value("keep", "first");
  if (keep != "first" && keep != "last") throw std::runtime_error("keep must be first or last");
  const auto& in = main_input(ctx);
  const auto count = std::min(in.size(), n.get<std::size_t>());
  const auto from = keep == "first" ? 0 : in.size() - count;
  Items out;
  for (auto i = from; i < from + count; ++i) out.push_back(derive(in[i], i));
  return {{"main", std::move(out)}};
}

Outputs remove_duplicates(NodeContext& ctx) {
  const auto p = resolve_first(ctx);
  const auto compare = p.value("compare", "allFields");
  if (compare != "allFields" && compare != "selectedFields")
    throw std::runtime_error("compare must be allFields or selectedFields");
  const auto fields = compare == "selectedFields" ? pointers(p.value("fields", json::array()))
                                                  : std::vector<json::json_pointer>{};
  const auto& in = main_input(ctx);
  std::unordered_set<std::string> seen;
  Items out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    json key = json::array();
    for (const auto& f : fields) key.push_back(value_at(in[i].json, f));
    if (seen.insert(fields.empty() ? in[i].json.dump() : key.dump()).second)
      out.push_back(derive(in[i], i));
  }
  return {{"main", std::move(out)}};
}

Outputs aggregate(NodeContext& ctx) {
  const auto p = resolve_first(ctx);
  const auto groups = pointers(p.value("groupBy", json::array()));
  const auto specs = p.value("fields", json::array());
  const auto& in = main_input(ctx);
  std::vector<std::pair<json, std::vector<std::size_t>>> found;  // group values, its items
  std::unordered_map<std::string, std::size_t> index;
  for (std::size_t i = 0; i < in.size(); ++i) {
    json key = json::array();
    for (const auto& g : groups) key.push_back(value_at(in[i].json, g));
    const auto [it, fresh] = index.try_emplace(key.dump(), found.size());
    if (fresh) found.emplace_back(std::move(key), std::vector<std::size_t>{});
    found[it->second].second.push_back(i);
  }
  Items out;
  for (const auto& [key, members] : found) {
    Item o;
    o.json = json::object();
    for (std::size_t g = 0; g < groups.size(); ++g) o.json[groups[g]] = key[g];
    for (const auto& s : specs) {
      const auto op = s.value("operation", "count");
      const auto field = s.value("field", "");
      const auto ptr = field.empty() ? json::json_pointer{} : pointer(field);
      std::vector<json> vals;
      for (auto i : members)
        if (field.empty())
          vals.emplace_back(true);
        else if (const auto& v = value_at(in[i].json, ptr); !v.is_null())
          vals.push_back(v);
      std::vector<double> nums;
      for (const auto& v : vals)
        if (const auto n = to_number(v)) nums.push_back(*n);
      json r;
      if (op == "count") {
        r = vals.size();
      } else if (op == "sum") {
        r = std::accumulate(nums.begin(), nums.end(), 0.0);
      } else if (op == "average") {
        if (!nums.empty()) r = std::accumulate(nums.begin(), nums.end(), 0.0) / double(nums.size());
      } else if (op == "min" || op == "max") {
        if (!nums.empty()) r = op == "min" ? std::ranges::min(nums) : std::ranges::max(nums);
      } else if (op == "concatenate") {
        std::string joined;
        for (const auto& v : vals)
          joined += (joined.empty() ? "" : s.value("separator", ", ")) + *to_string(v);
        r = joined;
      } else if (op == "collect") {
        r = vals;
      } else {
        throw std::runtime_error(
            "operation must be count, sum, min, max, average, concatenate or collect");
      }
      // A whole number stays an integer in the output.
      if (r.is_number_float() && std::abs(r.get<double>()) < 9e15 &&
          r.get<double>() == std::floor(r.get<double>()))
        r = static_cast<std::int64_t>(r.get<double>());
      auto as = s.value("as", "");
      if (as.empty()) {
        as = field.empty() ? op : op + "_" + field;
        std::ranges::replace(as, '.', '_');
      }
      o.json[pointer(as)] = std::move(r);
    }
    out.push_back(std::move(o));
  }
  return {{"main", std::move(out)}};
}

Outputs split_out(NodeContext& ctx) {
  const auto p = resolve_first(ctx);
  const auto field = field_of(p, "field");
  const auto ptr = pointer(field);
  const auto dest = p.value("destination", "");
  const auto to = pointer(dest.empty() ? field.substr(field.rfind('.') + 1) : dest);
  const bool keep = p.value("keepOtherFields", false);
  const auto& in = main_input(ctx);
  Items out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const auto& v = value_at(in[i].json, ptr);
    if (v.is_null()) continue;
    for (const auto& e : v.is_array() ? v : json::array({v})) {
      Item o = derive(in[i], i);
      if (keep)
        erase(o.json, ptr);
      else
        o.json = json::object();
      if (e.is_object() && dest.empty())
        o.json.update(e);
      else
        o.json[to] = e;
      out.push_back(std::move(o));
    }
  }
  return {{"main", std::move(out)}};
}

namespace {

std::chrono::milliseconds unit_ms(const json& p) {
  const auto unit = p.value("unit", "days");
  static const std::map<std::string, std::int64_t, std::less<>> kMs = {
      {"milliseconds", 1},  {"seconds", 1'000},   {"minutes", 60'000},
      {"hours", 3'600'000}, {"days", 86'400'000}, {"weeks", 604'800'000}};
  const auto it = kMs.find(unit);
  if (it == kMs.end())
    throw std::runtime_error("unit must be milliseconds, seconds, minutes, hours, days or weeks");
  return std::chrono::milliseconds{it->second};
}

const std::chrono::time_zone* zone_of(const json& p) {
  const auto name = p.value("timezone", "UTC");
  try {
    return std::chrono::locate_zone(name);
  } catch (const std::runtime_error&) {
    throw std::runtime_error("unknown timezone \"" + name + "\"");
  }
}

using SysMs = std::chrono::sys_time<std::chrono::milliseconds>;

std::string iso(SysMs t) { return std::format("{:%FT%TZ}", t); }

SysMs date_param(const json& p, const char* key) {
  if (!p.contains(key) || p[key].is_null())
    return std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
  const auto t = to_date(p[key]);
  if (!t) throw std::runtime_error(std::string{key} + " is not a date: " + p[key].dump());
  return SysMs{std::chrono::milliseconds{static_cast<std::int64_t>(*t)}};
}

json date_op(const json& p) {
  using namespace std::chrono;
  const auto op = p.value("operation", "format");
  if (op == "format") {
    const auto z = zoned_time{zone_of(p), date_param(p, "value")};
    try {
      return std::vformat("{:" + p.value("format", "%FT%T%Ez") + "}", std::make_format_args(z));
    } catch (const std::format_error& e) {
      throw std::runtime_error(std::string{"bad format: "} + e.what());
    }
  }
  if (op == "parse") {
    const auto v = p.value("value", json(""));
    if (!v.is_string()) throw std::runtime_error("value must be a string to parse");
    const auto fmt = p.value("format", "%F %T");
    std::istringstream s{v.get<std::string>()};
    local_time<milliseconds> t;
    s >> parse(fmt, t);
    if (!s) throw std::runtime_error(v.dump() + " does not match the format \"" + fmt + "\"");
    return iso(zone_of(p)->to_sys(t, choose::earliest));
  }
  if (op == "add" || op == "subtract") {
    const auto amount = to_number(p.value("amount", json(1)));
    if (!amount) throw std::runtime_error("amount must be a number");
    const auto d =
        milliseconds{static_cast<std::int64_t>(*amount * static_cast<double>(unit_ms(p).count()))};
    const auto t = date_param(p, "value");
    return iso(op == "add" ? t + d : t - d);
  }
  if (op == "diff")
    return static_cast<double>((date_param(p, "endValue") - date_param(p, "value")).count()) /
           static_cast<double>(unit_ms(p).count());
  throw std::runtime_error("operation must be format, parse, add, subtract or diff");
}

std::string encode(const unsigned char* d, std::size_t n, std::string_view encoding) {
  if (encoding == "base64") {
    std::string s(4 * ((n + 2) / 3), '\0');
    EVP_EncodeBlock(reinterpret_cast<unsigned char*>(s.data()), d, static_cast<int>(n));
    return s;
  }
  if (encoding != "hex") throw std::runtime_error("encoding must be hex or base64");
  std::string s;
  for (std::size_t i = 0; i < n; ++i) s += std::format("{:02x}", d[i]);
  return s;
}

std::string base64_decode(std::string s) {
  std::erase_if(s, [](char c) { return c == '\n' || c == '\r' || c == ' '; });
  while (s.size() % 4) s += '=';
  std::string out(s.size() / 4 * 3, '\0');
  const int n =
      EVP_DecodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                      reinterpret_cast<const unsigned char*>(s.data()), static_cast<int>(s.size()));
  if (n < 0) throw std::runtime_error("value is not base64");
  out.resize(static_cast<std::size_t>(n) - (s.ends_with("==") ? 2 : s.ends_with('=') ? 1 : 0));
  try {
    (void)json(out).dump();
  } catch (const json::exception&) {
    throw std::runtime_error("decoded value is not UTF-8 text");
  }
  return out;
}

json crypto_op(const json& p) {
  const auto action = p.value("action", "hash");
  const auto encoding = p.value("encoding", "hex");
  const auto raw = p.value("value", json(""));
  const auto value = raw.is_string() ? raw.get<std::string>() : raw.dump();
  if (action == "hash" || action == "hmac") {
    const auto alg = p.value("algorithm", "sha256");
    const EVP_MD* md = alg == "md5"      ? EVP_md5()
                       : alg == "sha1"   ? EVP_sha1()
                       : alg == "sha256" ? EVP_sha256()
                       : alg == "sha512" ? EVP_sha512()
                                         : nullptr;
    if (!md) throw std::runtime_error("algorithm must be md5, sha1, sha256 or sha512");
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    const auto* data = reinterpret_cast<const unsigned char*>(value.data());
    if (action == "hash") {
      if (!EVP_Digest(data, value.size(), out, &len, md, nullptr))
        throw std::runtime_error("hash failed");
    } else {
      const auto secret = p.value("secret", "");
      if (!HMAC(md, secret.data(), static_cast<int>(secret.size()), data, value.size(), out, &len))
        throw std::runtime_error("hmac failed");
    }
    return encode(out, len, encoding);
  }
  if (action == "base64Encode")
    return encode(reinterpret_cast<const unsigned char*>(value.data()), value.size(), "base64");
  if (action == "base64Decode") return base64_decode(value);
  if (action == "uuid") return uuid_v7();
  if (action == "randomBytes") {
    const auto n = p.value("length", json(16));
    if (!n.is_number_integer() || n.get<std::int64_t>() < 1 || n.get<std::int64_t>() > 4096)
      throw std::runtime_error("length must be an integer from 1 to 4096");
    std::string b(n.get<std::size_t>(), '\0');
    auto* d = reinterpret_cast<unsigned char*>(b.data());
    if (RAND_bytes(d, static_cast<int>(b.size())) != 1)
      throw std::runtime_error("RAND_bytes failed");
    return encode(d, b.size(), encoding);
  }
  throw std::runtime_error(
      "action must be hash, hmac, base64Encode, base64Decode, uuid or randomBytes");
}

std::string text_of(const json& p) {
  const auto raw = p.value("value", json(""));
  return raw.is_string() ? raw.get<std::string>() : raw.dump();
}

std::string_view sv(const lxb_char_t* s, std::size_t n) {
  return {reinterpret_cast<const char*>(s), n};
}
const lxb_char_t* lx(std::string_view s) { return reinterpret_cast<const lxb_char_t*>(s.data()); }

// One extraction {key, selector, returnValue text|html|attribute, attribute, returnArray} per
// entry of `extract`, run against the HTML in `value`.
json html_op(const json& p) {
  const auto src = text_of(p);
  const std::unique_ptr<lxb_html_document_t, decltype(&lxb_html_document_destroy)> doc{
      lxb_html_document_create(), lxb_html_document_destroy};
  const std::unique_ptr<lxb_css_parser_t, void (*)(lxb_css_parser_t*)> parser{
      lxb_css_parser_create(), [](lxb_css_parser_t* x) { lxb_css_parser_destroy(x, true); }};
  const std::unique_ptr<lxb_selectors_t, void (*)(lxb_selectors_t*)> sel{
      lxb_selectors_create(), [](lxb_selectors_t* x) { lxb_selectors_destroy(x, true); }};
  if (!doc || !parser || !sel || lxb_html_document_parse(doc.get(), lx(src), src.size()) ||
      lxb_css_parser_init(parser.get(), nullptr) || lxb_selectors_init(sel.get()))
    throw std::runtime_error("could not parse HTML");
  // Every parsed list lives in the parser's one memory pool: destroying any list frees them all.
  std::unique_ptr<lxb_css_selector_list_t, decltype(&lxb_css_selector_list_destroy_memory)> pool{
      nullptr, lxb_css_selector_list_destroy_memory};
  json out = json::object();
  for (const auto& e : p.value("extract", json::array())) {
    const auto key = e.value("key", "");
    const auto css = e.value("selector", "");
    const auto what = e.value("returnValue", "text");
    const auto attr = e.value("attribute", "");
    const bool many = e.value("returnArray", false);
    if (key.empty() || css.empty()) throw std::runtime_error("each extract needs key and selector");
    auto* list = lxb_css_selectors_parse(parser.get(), lx(css), css.size());
    if (!list) throw std::runtime_error("invalid CSS selector: " + css);
    if (!pool) pool.reset(list);
    struct Ctx {
      std::string_view what, attr;
      json found = json::array();
    } c{what, attr};
    lxb_selectors_opt_set(sel.get(),
                          many ? LXB_SELECTORS_OPT_DEFAULT : LXB_SELECTORS_OPT_MATCH_FIRST);
    lxb_selectors_find(
        sel.get(), lxb_dom_interface_node(doc.get()), list,
        [](lxb_dom_node_t* n, lxb_css_selector_specificity_t, void* v) -> lxb_status_t {
          auto& c = *static_cast<Ctx*>(v);
          if (c.what == "attribute") {
            std::size_t len = 0;
            const auto* a = lxb_dom_element_get_attribute(lxb_dom_interface_element(n), lx(c.attr),
                                                          c.attr.size(), &len);
            c.found.push_back(a ? json(std::string(sv(a, len))) : json());
          } else if (c.what == "html") {
            lexbor_str_t s{};
            lxb_html_serialize_deep_str(n, &s);
            c.found.push_back(std::string(sv(s.data, s.length)));
            lexbor_str_destroy(&s, n->owner_document->text, false);
          } else {
            std::size_t len = 0;
            auto* t = lxb_dom_node_text_content(n, &len);
            c.found.push_back(t ? std::string(sv(t, len)) : std::string());
            if (t) lxb_dom_document_destroy_text(n->owner_document, t);
          }
          return LXB_STATUS_OK;
        },
        &c);
    out[key] = many ? c.found : c.found.empty() ? json() : c.found[0];
  }
  return out;
}

// XML element -> JSON: attributes as "@name", text as "#text" (or the bare string when the
// element has only text), children by name, repeated names as arrays.
json from_xml(const pugi::xml_node& n) {
  json o = json::object();
  std::string text;
  for (const auto& a : n.attributes()) o["@" + std::string(a.name())] = a.value();
  for (const auto& c : n.children()) {
    if (c.type() == pugi::node_pcdata || c.type() == pugi::node_cdata) {
      text += c.value();
    } else if (c.type() == pugi::node_element) {
      auto v = from_xml(c);
      auto& slot = o[c.name()];
      if (slot.is_null())
        slot = std::move(v);
      else {
        if (!slot.is_array()) slot = json::array({slot});
        slot.push_back(std::move(v));
      }
    }
  }
  if (o.empty()) return text;
  if (!text.empty()) o["#text"] = text;
  return o;
}

void to_xml(pugi::xml_node n, const json& v) {
  if (!v.is_object()) {
    n.text().set((v.is_string() ? v.get<std::string>() : v.dump()).c_str());
    return;
  }
  for (const auto& [k, x] : v.items()) {
    if (k == "#text")
      n.append_child(pugi::node_pcdata).set_value(to_string(x).value_or("").c_str());
    else if (k.starts_with('@'))
      n.append_attribute(k.c_str() + 1) = to_string(x).value_or("").c_str();
    else if (x.is_array())
      for (const auto& e : x) to_xml(n.append_child(k.c_str()), e);
    else
      to_xml(n.append_child(k.c_str()), x);
  }
}

// mode toJson: XML string in `value` -> {root: ...}. mode toXml: JSON `value` -> XML string; a
// single-key object names the root, anything else is wrapped in <root>.
json xml_op(const json& p) {
  if (p.value("mode", "toJson") == "toXml") {
    auto v = p.value("value", json::object());
    if (v.is_string()) v = json::parse(v.get<std::string>());
    if (!(v.is_object() && v.size() == 1)) v = {{"root", v}};
    pugi::xml_document doc;
    to_xml(doc, v);
    std::ostringstream os;
    doc.save(os, "", pugi::format_raw | pugi::format_no_declaration);
    return os.str();
  }
  return xml_to_json(text_of(p));
}

// Runs op on each item's resolved parameters and stores the result at outputField.
template <class F>
Outputs per_item(NodeContext& ctx, F op) {
  const auto& in = main_input(ctx);
  expr::Resolver r{ctx};
  Items out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    Item o = derive(in[i], i);
    o.json[pointer(p.value("outputField", "data"))] = op(p);
    out.push_back(std::move(o));
  }
  return {{"main", std::move(out)}};
}

}  // namespace

Outputs date_time(NodeContext& ctx) { return per_item(ctx, date_op); }
Outputs crypto_node(NodeContext& ctx) { return per_item(ctx, crypto_op); }
Outputs html_node(NodeContext& ctx) { return per_item(ctx, html_op); }
Outputs xml_node(NodeContext& ctx) { return per_item(ctx, xml_op); }

json xml_to_json(std::string_view xml) {
  pugi::xml_document doc;
  if (const auto r = doc.load_buffer(xml.data(), xml.size()); !r)
    throw std::runtime_error(std::string("invalid XML: ") + r.description());
  const auto root = doc.document_element();
  return {{root.name(), from_xml(root)}};
}

// One email per item through an smtp or oauth2 (Gmail) credential.
Outputs send_email(NodeContext& ctx) {
  if (!ctx.credential)
    throw std::runtime_error("credentials need the vault: run under sutra serve");
  const auto& in = main_input(ctx);
  expr::Resolver r{ctx};
  Items out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    const auto s = [&](const char* k) {
      return p.contains(k) ? sutra::to_string(p[k]).value_or("") : "";
    };
    server::Mail m{.from = s("from"),
                   .to = s("to"),
                   .subject = s("subject"),
                   .text = s("text"),
                   .cc = s("cc"),
                   .bcc = s("bcc"),
                   .reply_to = s("replyTo"),
                   .html = s("html")};
    for (const auto& a : p.value("attachments", json::array()))
      m.attachments.push_back({.file_name = a.value("fileName", "attachment"),
                               .mime_type = a.value("mimeType", ""),
                               .base64 = a.value("content", "")});
    auto accepted = json::array();
    for (const auto* list : {&m.to, &m.cc, &m.bcc})
      for (auto& a : server::addresses(*list)) accepted.push_back(std::move(a));
    const auto id = server::send_mail(ctx.credential(p.value("credential", ""), ""), std::move(m));
    Item o = derive(in[i], i);
    o.json = {{"messageId", id}, {"accepted", std::move(accepted)}};
    out.push_back(std::move(o));
  }
  return {{"main", std::move(out)}};
}

}  // namespace sutra
