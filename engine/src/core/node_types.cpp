#include "core/node_types.hpp"

#include <algorithm>

namespace sutra {

const NodeType* builtin_node_type(std::string_view type) {
  static const std::vector<NodeType> kTypes = {
      {.type = "manualTrigger", .trigger = true, .inputs = 0, .outputs = {"main"}},
      {.type = "scheduleTrigger", .trigger = true, .inputs = 0, .outputs = {"main"}},
      {.type = "webhookTrigger",
       .trigger = true,
       .inputs = 0,
       .outputs = {"main"},
       .required = {"path"}},
      {.type = "if", .outputs = {"true", "false"}, .required = {"conditions"}},
      {.type = "switch", .outputs = {"fallback"}, .case_ports = true},
      {.type = "setFields", .outputs = {"main"}},
      {.type = "merge", .inputs = -1, .outputs = {"main"}},
      {.type = "httpRequest", .outputs = {"main"}, .required = {"url"}},
      {.type = "code", .outputs = {"main"}, .required = {"code"}},
      {.type = "executeCommand", .outputs = {"main"}, .required = {"command"}},
      {.type = "respondToWebhook", .outputs = {"main"}},
  };
  const auto it = std::ranges::find(kTypes, type, &NodeType::type);
  return it == kTypes.end() ? nullptr : &*it;
}

}  // namespace sutra
