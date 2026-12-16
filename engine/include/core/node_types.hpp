#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace sutra {

struct NodeRunner;  // core/runner.hpp

// What the validator needs to know about a node type.
struct NodeType {
  std::string_view type;
  bool trigger = false;
  int inputs = 1;                            // number of input indexes; -1 = any (merge)
  std::vector<std::string_view> outputs{};   // plus "error" on any node with onError=errorPort
  bool case_ports = false;                   // accepts case_0..case_N
  std::vector<std::string_view> required{};  // parameter keys that must be present
};

struct NodeSpec {
  NodeType type;
  nlohmann::json schema;  // JSON Schema of `parameters`; drives the UI form renderer
  std::function<std::unique_ptr<NodeRunner>()> make;  // null until the node is implemented
  // {source: builtin|manifest|custom}, plus for manifest nodes {displayName, icon, category,
  // credentialType}; merged into schemas().
  nlohmann::json meta = nlohmann::json::object();
};

class NodeRegistry {
 public:
  // Replaces any spec of the same type. type.type is re-pointed at the registry's own copy of
  // the name; ponytail: outputs/required views must still outlive the registry (static data).
  void add(NodeSpec spec);
  const NodeSpec* find(std::string_view type) const;
  // [{type, trigger, inputs, outputs, casePorts, parameters: <schema>, ...meta}] sorted by type.
  nlohmann::json schemas() const;

 private:
  std::map<std::string, NodeSpec, std::less<>> specs_;
};

// The v1 node catalog: native nodes, the manifests embedded from nodes/*.json, and whatever
// load_custom_nodes added.
const NodeRegistry& builtin_registry();
// Adds every <dir>/*.json manifest (core/manifest.hpp). Invalid ones are logged and skipped; a
// type that already exists throws. Call at boot, before any execution or API thread starts.
void load_custom_nodes(const std::filesystem::path& dir);
const NodeType* builtin_node_type(std::string_view type);

}  // namespace sutra
