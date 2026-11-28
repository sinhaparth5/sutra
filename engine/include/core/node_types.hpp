#pragma once

#include <string_view>
#include <vector>

namespace sutra {

// What the validator needs to know about a node type.
struct NodeType {
  std::string_view type;
  bool trigger = false;
  int inputs = 1;                            // number of input indexes; -1 = any (merge)
  std::vector<std::string_view> outputs{};   // plus "error" on any node with onError=errorPort
  bool case_ports = false;                   // accepts case_0..case_N
  std::vector<std::string_view> required{};  // parameter keys that must be present
};

// ponytail: static catalog of the planned v1 nodes; #21's NodeRegistry replaces it.
const NodeType* builtin_node_type(std::string_view type);

}  // namespace sutra
