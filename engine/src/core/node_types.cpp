#include "core/node_types.hpp"

namespace sutra {

void NodeRegistry::add(NodeSpec spec) {
  const std::string name{spec.type.type};
  const auto slot = specs_.insert_or_assign(name, std::move(spec)).first;
  slot->second.type.type = slot->first;
}

const NodeSpec* NodeRegistry::find(std::string_view type) const {
  const auto it = specs_.find(type);
  return it == specs_.end() ? nullptr : &it->second;
}

nlohmann::json NodeRegistry::schemas() const {
  auto out = nlohmann::json::array();
  for (const auto& [name, s] : specs_) {
    auto outputs = nlohmann::json::array();
    for (auto o : s.type.outputs) outputs.push_back(o);
    out.push_back({{"type", name},
                   {"trigger", s.type.trigger},
                   {"inputs", s.type.inputs},
                   {"outputs", std::move(outputs)},
                   {"casePorts", s.type.case_ports},
                   {"parameters", s.schema}});
  }
  return out;
}

const NodeRegistry& builtin_registry() {
  static const NodeRegistry kRegistry = [] {
    const std::vector<NodeType> types = {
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
    NodeRegistry r;
    for (const auto& t : types) {
      // ponytail: schemas only list required keys; each node brings its full schema with its
      // runner (#23-#26).
      nlohmann::json schema = {{"type", "object"}};
      if (!t.required.empty()) {
        auto req = nlohmann::json::array();
        for (auto k : t.required) req.push_back(k);
        schema["required"] = std::move(req);
      }
      r.add({.type = t, .schema = std::move(schema), .make = nullptr});
    }
    return r;
  }();
  return kRegistry;
}

const NodeType* builtin_node_type(std::string_view type) {
  const auto* s = builtin_registry().find(type);
  return s ? &s->type : nullptr;
}

}  // namespace sutra
