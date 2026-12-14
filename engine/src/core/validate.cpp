#include "core/validate.hpp"

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

#include <algorithm>
#include <cctype>
#include <deque>
#include <unordered_map>

namespace sutra {
namespace {

using Severity = Diagnostic::Severity;

bool is_case_port(std::string_view p) {
  return p.size() > 5 && p.starts_with("case_") &&
         std::ranges::all_of(p.substr(5), [](unsigned char c) { return std::isdigit(c); });
}

void check_expressions(const nlohmann::json& j, const std::string& path,
                       std::vector<Diagnostic>& out) {
  if (j.is_string()) {
    if (auto err = expr::check(j.get_ref<const std::string&>()))
      out.push_back({Severity::Error, path, std::move(*err)});
  } else if (j.is_object()) {
    for (const auto& [k, v] : j.items()) check_expressions(v, path + "." + k, out);
  } else if (j.is_array()) {
    for (std::size_t i = 0; i < j.size(); ++i)
      check_expressions(j[i], path + "[" + std::to_string(i) + "]", out);
  }
}

}  // namespace

std::vector<Diagnostic> validate(const Workflow& wf, const NodeTypeLookup& types) {
  std::vector<Diagnostic> out;
  auto err = [&](std::string path, std::string msg) {
    out.push_back({Severity::Error, std::move(path), std::move(msg)});
  };
  const std::size_t n = wf.nodes.size();
  std::vector<const NodeType*> type(n);
  std::unordered_map<std::string_view, std::size_t> index;

  for (std::size_t i = 0; i < n; ++i) {
    const Node& node = wf.nodes[i];
    const std::string path = "nodes[" + std::to_string(i) + "]";
    index.emplace(node.id, i);
    type[i] = types(node.type);
    if (!type[i]) {
      err(path + ".type", "unknown node type \"" + node.type + "\"");
    } else {
      for (std::string_view p : type[i]->required)
        if (!node.parameters.contains(p))
          err(path + ".parameters." + std::string{p}, "required parameter is missing");
    }
    if (node.type == "code" && node.parameters.contains("code")) {
      // A Code body is JavaScript, not a {{ }} template.
      auto params = node.parameters;
      if (const auto& code = params["code"]; code.is_string())
        if (auto e = check_code(code.get_ref<const std::string&>()))
          err(path + ".parameters.code", std::move(*e));
      params.erase("code");
      check_expressions(params, path + ".parameters", out);
    } else {
      check_expressions(node.parameters, path + ".parameters", out);
    }
  }

  // Edges: endpoints, ports, and the adjacency used below.
  std::vector<std::vector<std::size_t>> succ(n);
  for (std::size_t e = 0; e < wf.edges.size(); ++e) {
    const Edge& edge = wf.edges[e];
    const std::string path = "edges[" + std::to_string(e) + "]";
    const auto s = index.find(edge.source), t = index.find(edge.target);
    if (s == index.end()) err(path + ".source", "unknown node id \"" + edge.source + "\"");
    if (t == index.end()) err(path + ".target", "unknown node id \"" + edge.target + "\"");
    if (s == index.end() || t == index.end()) continue;
    succ[s->second].push_back(t->second);

    const Node& src = wf.nodes[s->second];
    if (const NodeType* st = type[s->second]) {
      const std::string_view port = edge.source_port;
      if (port == "error") {
        if (src.on_error != OnError::ErrorPort)
          err(path + ".sourcePort",
              "\"" + src.name + "\" has no error port (set onError to \"errorPort\")");
      } else if (!std::ranges::contains(st->outputs, port) &&
                 !(st->case_ports && is_case_port(port))) {
        err(path + ".sourcePort", "\"" + src.name + "\" (" + src.type + ") has no output port \"" +
                                      edge.source_port + "\"");
      }
    }
    if (const NodeType* tt = type[t->second];
        tt && tt->inputs >= 0 && edge.target_port >= tt->inputs) {
      const Node& dst = wf.nodes[t->second];
      err(path + ".targetPort",
          tt->inputs == 0
              ? "\"" + dst.name + "\" is a trigger and takes no input"
              : "\"" + dst.name + "\" has no input " + std::to_string(edge.target_port));
    }
  }

  // Cycles: Kahn from the sources, then peel off nodes that only lead out of the leftovers, so
  // what remains are the nodes on (or between) cycles.
  std::vector<int> indeg(n, 0), outdeg(n, 0);
  for (std::size_t i = 0; i < n; ++i)
    for (auto j : succ[i]) ++indeg[j];
  std::vector<bool> left(n, true);
  std::deque<std::size_t> q;
  for (std::size_t i = 0; i < n; ++i)
    if (indeg[i] == 0) q.push_back(i);
  while (!q.empty()) {
    const auto i = q.front();
    q.pop_front();
    left[i] = false;
    for (auto j : succ[i])
      if (--indeg[j] == 0) q.push_back(j);
  }
  std::vector<std::vector<std::size_t>> pred(n);
  for (std::size_t i = 0; i < n; ++i)
    if (left[i])
      for (auto j : succ[i])
        if (left[j]) ++outdeg[i], pred[j].push_back(i);
  for (std::size_t i = 0; i < n; ++i)
    if (left[i] && outdeg[i] == 0) q.push_back(i);
  while (!q.empty()) {
    const auto i = q.front();
    q.pop_front();
    left[i] = false;
    for (auto p : pred[i])
      if (--outdeg[p] == 0) q.push_back(p);
  }
  std::string cycle;
  for (std::size_t i = 0; i < n; ++i)
    if (left[i]) cycle += (cycle.empty() ? "" : ", ") + wf.nodes[i].name;
  if (!cycle.empty()) err("edges", "cycle through nodes: " + cycle);

  // Triggers and reachability.
  std::vector<bool> reached(n, false);
  for (std::size_t i = 0; i < n; ++i)
    if (type[i] && type[i]->trigger) reached[i] = true, q.push_back(i);
  if (q.empty()) err("nodes", "workflow has no trigger node");
  while (!q.empty()) {
    const auto i = q.front();
    q.pop_front();
    for (auto j : succ[i])
      if (!reached[j]) reached[j] = true, q.push_back(j);
  }
  const bool any_trigger = std::ranges::any_of(type, [](auto* t) { return t && t->trigger; });
  for (std::size_t i = 0; i < n && any_trigger; ++i)
    if (!reached[i])
      out.push_back({Severity::Warning, "nodes[" + std::to_string(i) + "]",
                     "\"" + wf.nodes[i].name + "\" is not reachable from any trigger"});
  return out;
}

std::vector<Diagnostic> validate_workflow(std::string_view json, const NodeTypeLookup& types) {
  try {
    return validate(parse_workflow(json), types);
  } catch (const WorkflowError& e) {
    std::string msg = e.what();
    if (!e.path().empty()) msg.erase(0, e.path().size() + 2);  // drop the "path: " prefix
    return {{Diagnostic::Severity::Error, e.path(), msg}};
  }
}

bool has_errors(const std::vector<Diagnostic>& diags) {
  return std::ranges::any_of(diags,
                             [](auto& d) { return d.severity == Diagnostic::Severity::Error; });
}

nlohmann::json diagnostics_json(const std::vector<Diagnostic>& diags) {
  auto out = nlohmann::json::array();
  for (const auto& d : diags)
    out.push_back({{"severity", d.severity == Diagnostic::Severity::Error ? "error" : "warning"},
                   {"path", d.path},
                   {"message", d.message}});
  return out;
}

}  // namespace sutra
