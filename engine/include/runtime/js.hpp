#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>

#include <nlohmann/json.hpp>

namespace sutra::js {

struct Limits {
  std::size_t memory = 32 << 20;
  std::chrono::milliseconds timeout{5000};
};

struct JsTimeout {};      // deadline passed or the stop token fired
struct JsOutOfMemory {};  // memory limit hit; the thread's runtime has been recreated
struct JsException {
  std::string message;  // "TypeError: x is not a function"
  std::string stack;
  int line = 0;  // 1-based, 0 if unknown
};
using JsError = std::variant<JsTimeout, JsOutOfMemory, JsException>;

// Evaluates `code` as a global script in a fresh, sandboxed context on this thread's runtime and
// returns its completion value. Each key of `globals` (an object) becomes a global variable.
// No std/os modules, no fetch, no require, no module loader.
// ponytail: values cross the boundary through JSON text both ways, so undefined/NaN become
// null and BigInt throws; add a walking converter if #30's type preservation needs more.
std::expected<nlohmann::json, JsError> eval(
    std::string_view code, const nlohmann::json& globals = nlohmann::json::object(),
    const Limits& limits = {}, std::stop_token stop = {});

}  // namespace sutra::js
