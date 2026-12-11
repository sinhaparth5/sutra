#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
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

// A fresh, sandboxed context on this thread's runtime: no std/os modules, no fetch, no require,
// no module loader. One deadline (limits.timeout or `stop`) covers the scope's whole life. Use it
// on the creating thread only, one at a time per thread; dropping it frees the context (and
// recreates the runtime after an out-of-memory error).
// ponytail: values cross the boundary as JSON text both ways, so undefined/NaN become null and
// BigInt throws; add a walking converter if a node needs more.
class Scope {
 public:
  explicit Scope(const Limits& limits = {}, std::stop_token stop = {});
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

  // Sets global variable `name` to `value`.
  std::expected<void, JsError> set(const std::string& name, const nlohmann::json& value);
  // Sets global function `name`: its first argument goes in as JSON, the return value comes back
  // as JSON, and a thrown std::exception becomes a JS Error with what() as its message.
  using Native = std::function<nlohmann::json(const nlohmann::json& arg)>;
  std::expected<void, JsError> function(const std::string& name, Native fn);
  // Compiles `code` as a global script without running it (cached by source text).
  std::expected<void, JsError> compile(std::string_view code);
  // Runs `code` (compiled once per scope) and returns its completion value.
  std::expected<nlohmann::json, JsError> eval(std::string_view code);

  struct Impl;  // opaque; public so the native-call trampoline can reach it

 private:
  std::unique_ptr<Impl> p_;
};

// One-shot: a Scope with each key of `globals` (an object) set, then eval(code).
std::expected<nlohmann::json, JsError> eval(
    std::string_view code, const nlohmann::json& globals = nlohmann::json::object(),
    const Limits& limits = {}, std::stop_token stop = {});

}  // namespace sutra::js
