#include "core/workflow.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <unordered_map>

namespace sutra {
namespace {

using nlohmann::json;

constexpr std::pair<OnError, const char*> kOnError[] = {
    {OnError::Stop, "stop"}, {OnError::Continue, "continue"}, {OnError::ErrorPort, "errorPort"}};

// Reads one JSON object, tracking which keys were consumed so leftovers can be rejected.
class Obj {
 public:
  Obj(const json& j, std::string path) : j_(j), path_(std::move(path)) {
    if (!j.is_object()) throw WorkflowError{path_, "expected an object"};
  }

  std::string at(std::string_view key) const {
    return path_.empty() ? std::string{key} : path_ + "." + std::string{key};
  }

  const json* get(const char* key) {
    seen_.insert(key);
    const auto it = j_.find(key);
    return it == j_.end() ? nullptr : &*it;
  }

  const json& need(const char* key) {
    if (const json* v = get(key)) return *v;
    throw WorkflowError{at(key), "is required"};
  }

  std::string str(const char* key, std::optional<std::string> def = {}, bool non_empty = false) {
    const json* v = def ? get(key) : &need(key);
    if (!v) return *def;
    if (!v->is_string()) throw WorkflowError{at(key), "expected a string"};
    if (non_empty && v->get_ref<const std::string&>().empty())
      throw WorkflowError{at(key), "must not be empty"};
    return v->get<std::string>();
  }

  std::int64_t num(const char* key, std::optional<std::int64_t> def = {}) {
    const json* v = def ? get(key) : &need(key);
    if (!v) return *def;
    if (!v->is_number_integer()) throw WorkflowError{at(key), "expected an integer"};
    return v->get<std::int64_t>();
  }

  bool flag(const char* key, bool def) {
    const json* v = get(key);
    if (!v) return def;
    if (!v->is_boolean()) throw WorkflowError{at(key), "expected a boolean"};
    return v->get<bool>();
  }

  // Call after reading every known key.
  void done() const {
    for (const auto& [k, _] : j_.items())
      if (!seen_.contains(k)) throw WorkflowError{at(k), "unknown field"};
  }

 private:
  const json& j_;
  std::string path_;
  std::set<std::string, std::less<>> seen_;
};

const json& array(Obj& o, const char* key) {
  const json& v = o.need(key);
  if (!v.is_array()) throw WorkflowError{o.at(key), "expected an array"};
  return v;
}

std::string idx(const char* key, std::size_t i) {
  return std::string{key} + "[" + std::to_string(i) + "]";
}

Node parse_node(const json& j, const std::string& path) {
  Obj o{j, path};
  Node n;
  n.id = o.str("id", {}, true);
  n.name = o.str("name", {}, true);
  n.type = o.str("type", {}, true);
  n.type_version = o.num("typeVersion", 1);
  if (const json* p = o.get("parameters")) {
    if (!p->is_object()) throw WorkflowError{o.at("parameters"), "expected an object"};
    n.parameters = *p;
  }
  if (const json* p = o.get("position")) {
    Obj pos{*p, o.at("position")};
    n.position = {pos.num("x"), pos.num("y")};
    pos.done();
  }
  n.disabled = o.flag("disabled", false);
  n.retry_on_fail = o.flag("retryOnFail", false);
  n.max_tries = o.num("maxTries", 3);
  if (n.max_tries < 1) throw WorkflowError{o.at("maxTries"), "must be >= 1"};
  n.timeout_ms = o.num("timeoutMs", 0);
  if (n.timeout_ms < 0) throw WorkflowError{o.at("timeoutMs"), "must be >= 0"};
  const std::string on_error = o.str("onError", "stop");
  const auto* it = std::ranges::find(kOnError, on_error, [](auto& p) { return p.second; });
  if (it == std::end(kOnError))
    throw WorkflowError{o.at("onError"), "expected one of stop, continue, errorPort"};
  n.on_error = it->first;
  n.notes = o.str("notes", "");
  o.done();
  return n;
}

Edge parse_edge(const json& j, const std::string& path) {
  Obj o{j, path};
  Edge e;
  e.source = o.str("source", {}, true);
  e.source_port = o.str("sourcePort", "main", true);
  e.target = o.str("target", {}, true);
  e.target_port = o.num("targetPort", 0);
  if (e.target_port < 0) throw WorkflowError{o.at("targetPort"), "must be >= 0"};
  o.done();
  return e;
}

constexpr const char* kNoteColors[] = {"yellow", "blue", "green", "pink", "purple"};

Note parse_note(const json& j, const std::string& path) {
  Obj o{j, path};
  Note n;
  n.id = o.str("id", {}, true);
  n.text = o.str("text", "");
  Obj pos{o.need("position"), o.at("position")};
  n.position = {pos.num("x"), pos.num("y")};
  pos.done();
  if (const json* s = o.get("size")) {
    Obj size{*s, o.at("size")};
    n.width = size.num("width");
    n.height = size.num("height");
    if (n.width < 1) throw WorkflowError{size.at("width"), "must be >= 1"};
    if (n.height < 1) throw WorkflowError{size.at("height"), "must be >= 1"};
    size.done();
  }
  n.color = o.str("color", "yellow");
  if (std::ranges::find(kNoteColors, n.color) == std::end(kNoteColors))
    throw WorkflowError{o.at("color"), "expected one of yellow, blue, green, pink, purple"};
  o.done();
  return n;
}

}  // namespace

const Node* Workflow::node(std::string_view id) const {
  const auto it = std::ranges::find(nodes, id, &Node::id);
  return it == nodes.end() ? nullptr : &*it;
}

const Node* Workflow::node_by_name(std::string_view name) const {
  const auto it = std::ranges::find(nodes, name, &Node::name);
  return it == nodes.end() ? nullptr : &*it;
}

Workflow parse_workflow(std::string_view text) {
  json j;
  try {
    j = json::parse(text);
  } catch (const json::parse_error& e) {
    throw WorkflowError{"", std::string{"invalid JSON: "} + e.what()};
  }
  Obj o{j, ""};
  if (const auto v = o.num("version"); v != Workflow::kFormatVersion)
    throw WorkflowError{"version", "unsupported format version " + std::to_string(v) +
                                       " (this binary reads " +
                                       std::to_string(Workflow::kFormatVersion) + ")"};
  Workflow wf;
  wf.name = o.str("name");

  const json& nodes = array(o, "nodes");
  std::unordered_map<std::string_view, std::size_t> ids, names;
  wf.nodes.reserve(nodes.size());
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const std::string path = idx("nodes", i);
    wf.nodes.push_back(parse_node(nodes[i], path));
    const Node& n = wf.nodes.back();
    if (auto [it, ok] = ids.try_emplace(n.id, i); !ok)
      throw WorkflowError{path + ".id", "duplicate node id \"" + n.id + "\" (also nodes[" +
                                            std::to_string(it->second) + "])"};
    if (auto [it, ok] = names.try_emplace(n.name, i); !ok)
      throw WorkflowError{path + ".name", "duplicate node name \"" + n.name + "\" (also nodes[" +
                                              std::to_string(it->second) + "])"};
  }

  const json& edges = array(o, "edges");
  wf.edges.reserve(edges.size());
  for (std::size_t i = 0; i < edges.size(); ++i)
    wf.edges.push_back(parse_edge(edges[i], idx("edges", i)));

  if (o.get("notes")) {
    const json& notes = array(o, "notes");
    wf.notes.reserve(notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i) {
      const std::string path = idx("notes", i);
      wf.notes.push_back(parse_note(notes[i], path));
      if (auto [it, ok] = ids.try_emplace(wf.notes.back().id, nodes.size() + i); !ok)
        throw WorkflowError{path + ".id", "duplicate id \"" + wf.notes.back().id + "\""};
    }
  }

  wf.max_concurrency = o.num("maxConcurrency", 0);
  if (wf.max_concurrency < 0) throw WorkflowError{"maxConcurrency", "must be >= 0"};
  wf.retry_on_crash = o.flag("retryOnCrash", false);
  wf.save_executions = o.str("saveSuccessfulExecutions", "all");
  if (wf.save_executions != "all" && wf.save_executions != "errorsOnly" &&
      wf.save_executions != "none")
    throw WorkflowError{"saveSuccessfulExecutions", "expected one of all, errorsOnly, none"};
  wf.error_workflow = o.str("errorWorkflow", "");
  wf.alerts = o.flag("alerts", true);

  o.done();
  return wf;
}

std::string serialize_workflow(const Workflow& wf) {
  json nodes = json::array();
  for (const Node& n : wf.nodes) {
    const auto* on_error = std::ranges::find(kOnError, n.on_error, [](auto& p) { return p.first; });
    nodes.push_back({{"id", n.id},
                     {"name", n.name},
                     {"type", n.type},
                     {"typeVersion", n.type_version},
                     {"parameters", n.parameters},
                     {"position", {{"x", n.position.x}, {"y", n.position.y}}},
                     {"disabled", n.disabled},
                     {"retryOnFail", n.retry_on_fail},
                     {"maxTries", n.max_tries},
                     {"timeoutMs", n.timeout_ms},
                     {"onError", on_error->second}});
    if (!n.notes.empty()) nodes.back()["notes"] = n.notes;
  }
  json edges = json::array();
  for (const Edge& e : wf.edges)
    edges.push_back({{"source", e.source},
                     {"sourcePort", e.source_port},
                     {"target", e.target},
                     {"targetPort", e.target_port}});
  json out = {{"version", Workflow::kFormatVersion},
              {"name", wf.name},
              {"nodes", std::move(nodes)},
              {"edges", std::move(edges)}};
  if (wf.max_concurrency) out["maxConcurrency"] = wf.max_concurrency;
  if (wf.retry_on_crash) out["retryOnCrash"] = true;
  if (wf.save_executions != "all") out["saveSuccessfulExecutions"] = wf.save_executions;
  if (!wf.error_workflow.empty()) out["errorWorkflow"] = wf.error_workflow;
  if (!wf.alerts) out["alerts"] = false;
  if (!wf.notes.empty()) {
    json& notes = out["notes"] = json::array();
    for (const Note& n : wf.notes)
      notes.push_back({{"id", n.id},
                       {"text", n.text},
                       {"position", {{"x", n.position.x}, {"y", n.position.y}}},
                       {"size", {{"width", n.width}, {"height", n.height}}},
                       {"color", n.color}});
  }
  return out.dump(2) + "\n";
}

}  // namespace sutra
