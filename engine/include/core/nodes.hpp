#pragma once

#include <nlohmann/json.hpp>

#include "core/item.hpp"
#include "core/runner.hpp"

namespace sutra {

// Native nodes. Each throws std::runtime_error on bad parameters; run_node turns that into a
// NodeError.
Outputs manual_trigger(NodeContext& ctx);  // one empty item
Outputs if_node(NodeContext& ctx);         // items -> "true" / "false"
// rules mode: first matching rule i -> "case_i"; expression mode: parameters.output -> "case_N".
// No match goes to "fallback" when parameters.fallback is true, otherwise the item is dropped.
Outputs switch_node(NodeContext& ctx);
Outputs set_fields(NodeContext& ctx);  // set / rename / remove dot-path fields
// append: every input in input order. joinByKey: input 1 x input 2 where input1Field ==
// input2Field (missing or null never matches), each pair merged with input 2 winning; "left"
// also keeps unmatched input 1 items. waitForAll: input 1 unchanged. A skipped input is empty.
Outputs merge(NodeContext& ctx);

// One already-resolved condition {left, operator, right, type}. A value that cannot be coerced
// to `type` (missing field, null, "abc" as number) makes every operator false, except
// isEmpty/notExists, which are true for it.
bool condition_holds(const nlohmann::json& condition);

// ponytail: Phase 1 resolver: a string that is exactly "{{ $json }}" or "{{ $json.a.b }}" becomes
// that item value (null when missing); everything else is literal. QuickJS replaces it (#30).
nlohmann::json resolve_params(const nlohmann::json& params, const Item& item);

}  // namespace sutra
