#include "core/manifest.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>

#include "core/nodes.hpp"
#include "core/runner.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;

// "$", "", "data.items", "$.data.items.0" -> that part of `v`; null when it is not there.
json select(const json& v, std::string_view path) {
  if (path.starts_with('$')) path.remove_prefix(1);
  if (path.starts_with('.')) path.remove_prefix(1);
  const json* cur = &v;
  while (!path.empty()) {
    const auto dot = path.find('.');
    const std::string key{path.substr(0, dot)};
    path = dot == std::string_view::npos ? "" : path.substr(dot + 1);
    if (cur->is_object() && cur->contains(key)) {
      cur = &(*cur)[key];
    } else if (cur->is_array() && !key.empty() &&
               std::ranges::all_of(key, [](unsigned char c) { return std::isdigit(c); }) &&
               std::stoull(key) < cur->size()) {
      cur = &(*cur)[std::stoull(key)];
    } else {
      return nullptr;
    }
  }
  return *cur;
}

// The rel="next" URL of a Link header, or "".
std::string next_link(std::string_view link) {
  for (std::string_view rest = link; !rest.empty();) {
    const auto comma = rest.find(',');
    const auto part = rest.substr(0, comma);
    rest = comma == std::string_view::npos ? "" : rest.substr(comma + 1);
    const auto lt = part.find('<'), gt = part.find('>');
    if (lt != std::string_view::npos && gt > lt &&
        (part.contains("rel=\"next\"") || part.contains("rel=next")))
      return std::string{part.substr(lt + 1, gt - lt - 1)};
  }
  return "";
}

// Drops null object members at any depth, so unset optional parameters disappear.
void prune(json& v) {
  if (v.is_object()) {
    for (auto it = v.begin(); it != v.end();)
      if (it->is_null()) {
        it = v.erase(it);
      } else {
        prune(*it);
        ++it;
      }
  } else if (v.is_array()) {
    for (auto& x : v) prune(x);
  }
}

Outputs run_manifest(const json& m, NodeContext& ctx, std::stop_token stop) {
  Outputs out{{"main", {}}};
  const Items none;
  const Items& in = ctx.inputs.empty() ? none : ctx.inputs[0];
  // Two sandboxes: $credential must never be visible to the node's own parameters, whose
  // resolved values can end up in items.
  expr::Resolver user{ctx, stop}, request{ctx, stop};
  const auto ctype = m.value("credentialType", "");
  const auto cred_id = ctx.parameters.value("credential", "");
  if (!ctype.empty()) {
    if (!ctx.credential)
      throw std::runtime_error("credentials need the vault: run under sutra serve");
    const auto c = ctx.credential(cred_id, "");
    if (c.value("type", "") != ctype)
      throw std::runtime_error("credential \"" + cred_id + "\" is " + c.value("type", "") +
                               "; this node needs " + ctype);
    request.define("$credential", c["data"]);
  }
  json defaults = json::object();
  for (const auto& p : m.value("parameters", json::array()))
    if (p.contains("default")) defaults[p["name"].get<std::string>()] = p["default"];
  const auto pag = m.value("pagination", json::object());
  const auto kind = pag.value("type", "");
  const auto output = m.value("output", "");
  const auto max_pages = pag.value("maxPages", 100);
  const auto where = pag.value("in", "query");  // where the cursor or page number goes
  const auto error_path = m.value("errorPath", "");

  for (std::size_t i = 0; i < in.size(); ++i) {
    json params = defaults;
    params.update(user.resolve(ctx.parameters, in[i], i));
    params.erase("credential");
    request.define("$parameter", params);
    json req = request.resolve(m["request"], in[i], i, "request");
    for (const char* k : {"query", "headers", "body"})  // unset optional parameters drop out
      if (req.contains(k)) prune(req[k]);
    if (!req.contains("bodyType")) req["bodyType"] = req.contains("body") ? "json" : "none";
    if (!ctype.empty() && !req.contains("auth"))
      req["auth"] = {{"type", "credential"}, {"credential", cred_id}};
    req["fullResponse"] = true;
    auto page = pag.value("start", 1);
    if (kind == "page") req[where][pag["param"].get<std::string>()] = page;

    for (int n = 1;; ++n) {
      const json res = http_send(req, ctx, stop);
      if (!error_path.empty())  // APIs that answer 200 with an error (Slack, GraphQL)
        if (const json e = select(res["body"], error_path);
            !e.is_null() && e != false && e != json::array())
          throw std::runtime_error(m["type"].get<std::string>() + ": " +
                                   (e.is_string() ? e.get<std::string>() : e.dump()));
      const json sel = select(res["body"], output);
      const auto push = [&](const json& v) {
        Item o;
        o.json = v.is_object() ? v : json{{"data", v}};
        o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
        out["main"].push_back(std::move(o));
      };
      if (sel.is_array()) {
        for (const auto& v : sel) push(v);
      } else if (!sel.is_null() || output.empty()) {
        push(sel.is_null() ? json::object() : sel);  // an empty 204 still yields one item
      }
      if (kind.empty() || n >= max_pages) break;
      if (kind == "cursor") {
        const json c = select(res["body"], pag["next"].get<std::string>());
        if (c.is_null() || c == "") break;
        req[where][pag["param"].get<std::string>()] = c;
      } else if (kind == "page") {
        if (!sel.is_array() || sel.empty()) break;
        req[where][pag["param"].get<std::string>()] = ++page;
      } else {  // linkHeader: the next URL carries its own query
        const auto next = next_link(res["headers"].value("link", ""));
        if (next.empty()) break;
        req["url"] = next;
        req.erase("query");
      }
    }
  }
  return out;
}

struct ManifestRunner : NodeRunner {
  std::shared_ptr<const json> m;
  explicit ManifestRunner(std::shared_ptr<const json> m) : m(std::move(m)) {}
  NodeResult run(NodeContext& ctx, std::stop_token stop) override {
    return run_manifest(*m, ctx, stop);
  }
};

[[noreturn]] void bad(const std::string& msg) { throw std::invalid_argument(msg); }

bool identifier(std::string_view s, bool dots) {
  return !s.empty() && std::isalpha(static_cast<unsigned char>(s[0])) &&
         std::ranges::all_of(
             s, [&](unsigned char c) { return std::isalnum(c) || c == '_' || (dots && c == '.'); });
}

void check_expressions(const json& v, const std::string& path) {
  if (v.is_object())
    for (const auto& [k, x] : v.items()) check_expressions(x, path + "." + k);
  else if (v.is_array())
    for (std::size_t i = 0; i < v.size(); ++i)
      check_expressions(v[i], path + "[" + std::to_string(i) + "]");
  else if (v.is_string())
    if (const auto e = expr::check(v.get_ref<const std::string&>())) bad(path + ": " + *e);
}

// ponytail: NodeType::required holds string_views; manifest parameter names live here for the
// life of the process (a few per manifest, loaded once at boot).
std::string_view intern(const std::string& s) {
  static std::set<std::string, std::less<>> names;
  return *names.insert(s).first;
}

}  // namespace

NodeSpec manifest_spec(const json& m) {
  if (!m.is_object()) bad("a manifest is a JSON object");
  static const std::set<std::string, std::less<>> kKeys = {
      "$schema",        "type",       "displayName", "description", "icon",   "category",
      "credentialType", "parameters", "request",     "pagination",  "output", "errorPath"};
  for (const auto& [k, _] : m.items())
    if (!kKeys.contains(k)) bad("unknown key \"" + k + "\"");
  const auto str = [&](const char* k, bool required = false) {
    if (!m.contains(k)) {
      if (required) bad(std::string{k} + " is required");
      return std::string{};
    }
    if (!m[k].is_string()) bad(std::string{k} + " must be a string");
    return m[k].get<std::string>();
  };
  const auto type = str("type", true);
  if (!identifier(type, true)) bad("type must be letters, digits, _ and . (github.createIssue)");
  for (const char* k : {"displayName", "description", "icon", "category", "output", "errorPath"})
    str(k);
  const auto ctype = str("credentialType");

  NodeType t{.type = intern(type), .outputs = {"main"}};
  json props = json::object(), required = json::array();
  if (!ctype.empty()) {
    props["credential"] = {{"type", "string"}, {"credentialType", ctype}};
    required.push_back("credential");
    t.required.push_back("credential");
  }
  const auto params = m.value("parameters", json::array());
  if (!params.is_array()) bad("parameters must be an array");
  for (std::size_t i = 0; i < params.size(); ++i) {
    const auto at = "parameters[" + std::to_string(i) + "]";
    const auto& p = params[i];
    if (!p.is_object() || !p.contains("name") || !p["name"].is_string())
      bad(at + " needs a string name");
    const auto name = p["name"].get<std::string>();
    if (!identifier(name, false)) bad(at + ".name must be letters, digits and _");
    if (name == "credential") bad(at + ": credential is reserved for the credentialType picker");
    if (props.contains(name)) bad(at + ": parameter " + name + " is defined twice");
    if (p.contains("required") && !p["required"].is_boolean())
      bad(at + ".required must be a boolean");
    json prop = p;
    prop.erase("name");
    prop.erase("required");
    props[name] = std::move(prop);
    if (p.value("required", false)) {
      required.push_back(name);
      t.required.push_back(intern(name));
    }
  }

  if (!m.contains("request") || !m["request"].is_object()) bad("request must be an object");
  const auto& req = m["request"];
  if (!req.contains("url") || !req["url"].is_string()) bad("request.url must be a string");
  static const std::set<std::string, std::less<>> kMethods = {"GET",   "HEAD",   "POST",   "PUT",
                                                              "PATCH", "DELETE", "OPTIONS"};
  if (req.contains("method") &&
      !(req["method"].is_string() && kMethods.contains(req["method"].get<std::string>())))
    bad("request.method must be GET, HEAD, POST, PUT, PATCH, DELETE or OPTIONS");
  check_expressions(req, "request");

  if (m.contains("pagination")) {
    const auto& pg = m["pagination"];
    const auto kind = pg.is_object() ? pg.value("type", "") : "";
    if (kind != "cursor" && kind != "page" && kind != "linkHeader")
      bad("pagination.type must be cursor, page or linkHeader");
    if (kind != "linkHeader" && !(pg.contains("param") && pg["param"].is_string()))
      bad("pagination.param must be a string");
    if (kind == "cursor" && !(pg.contains("next") && pg["next"].is_string()))
      bad("pagination.next must be a string (path of the next cursor in the response)");
    if (pg.contains("in") && pg["in"] != "query" && pg["in"] != "body")
      bad("pagination.in must be query or body");
    if (pg.contains("maxPages") && !(pg["maxPages"].is_number_integer() && pg["maxPages"] >= 1))
      bad("pagination.maxPages must be an integer >= 1");
  }

  json schema = {{"type", "object"}, {"properties", std::move(props)}};
  if (!required.empty()) schema["required"] = std::move(required);
  json meta = {{"displayName", m.value("displayName", type)}};
  for (const char* k : {"description", "icon", "category", "credentialType"})
    if (m.contains(k)) meta[k] = m[k];
  auto shared = std::make_shared<const json>(m);
  return {.type = std::move(t),
          .schema = std::move(schema),
          .make = [shared] { return std::make_unique<ManifestRunner>(shared); },
          .meta = std::move(meta)};
}

}  // namespace sutra
