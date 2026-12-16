#pragma once

#include <span>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/node_types.hpp"

namespace sutra {

// A declarative REST node (format: nodes/schema.json, docs/workflow-format.md) -> its registry
// entry. Throws std::invalid_argument naming the first problem. The node runs one request per
// input item: the node's parameters are resolved as usual, then `request` is resolved with
// $parameter (those parameters plus manifest defaults) and $credential (the decrypted data of the
// credential parameter, which must be of credentialType), and sent like an httpRequest. Every
// page (`pagination`) is split into items by the `output` path.
NodeSpec manifest_spec(const nlohmann::json& manifest);

// {file name, JSON text} of every nodes/*.json but schema.json, built into the binary.
std::span<const std::pair<std::string_view, std::string_view>> embedded_manifests();

}  // namespace sutra
