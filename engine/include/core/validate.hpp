#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/node_types.hpp"
#include "core/workflow.hpp"

namespace sutra {

struct Diagnostic {
  enum class Severity { Error, Warning } severity;
  std::string path;  // JSON path, e.g. "edges[2].sourcePort"; "" for the whole document
  std::string message;
};

using NodeTypeLookup = std::function<const NodeType*(std::string_view)>;

// Graph checks: unknown node types, missing required parameters, edges to unknown nodes/ports,
// edges into triggers, cycles (naming the nodes on them), no trigger, {{ }} that do not parse, and
// (warning) nodes unreachable from any trigger. Valid = no Error diagnostics.
std::vector<Diagnostic> validate(const Workflow& wf,
                                 const NodeTypeLookup& types = builtin_node_type);

// Parse + validate. A parse failure comes back as a single Error diagnostic.
std::vector<Diagnostic> validate_workflow(std::string_view json,
                                          const NodeTypeLookup& types = builtin_node_type);

bool has_errors(const std::vector<Diagnostic>& diags);

// [{severity: "error"|"warning", path, message}], as `sutra validate --json` and the API print.
nlohmann::json diagnostics_json(const std::vector<Diagnostic>& diags);

}  // namespace sutra
