#include "runtime/js.hpp"

#include <quickjs.h>

#include <cstdlib>
#include <memory>

namespace sutra::js {
namespace {

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxStack = 1 << 20;

struct Deadline {
  Clock::time_point at;
  std::stop_token stop;
};

int on_interrupt(JSRuntime*, void* opaque) {
  auto* d = static_cast<Deadline*>(opaque);
  return Clock::now() >= d->at || d->stop.stop_requested();
}

// One runtime per worker thread. Created on the thread that uses it: the stack limit is measured
// from the creating thread's stack.
struct Runtime {
  JSRuntime* rt = nullptr;
  Deadline deadline;
  Runtime() {
    rt = JS_NewRuntime();
    if (!rt) throw std::bad_alloc{};
    JS_SetMaxStackSize(rt, kMaxStack);
    JS_SetInterruptHandler(rt, on_interrupt, &deadline);
  }
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;
  ~Runtime() { JS_FreeRuntime(rt); }
};

thread_local std::unique_ptr<Runtime> tl_runtime;

struct Context {
  JSContext* ctx;
  explicit Context(JSRuntime* rt) : ctx(JS_NewContextRaw(rt)) {
    if (!ctx) throw std::bad_alloc{};
    // Only pure-language intrinsics: no std/os, no fetch, no module loader.
    if (JS_AddIntrinsicBaseObjects(ctx) || JS_AddIntrinsicDate(ctx) || JS_AddIntrinsicEval(ctx) ||
        JS_AddIntrinsicRegExp(ctx) || JS_AddIntrinsicJSON(ctx) || JS_AddIntrinsicMapSet(ctx) ||
        JS_AddIntrinsicTypedArrays(ctx) || JS_AddIntrinsicPromise(ctx) ||
        JS_AddIntrinsicBigInt(ctx)) {
      JS_FreeContext(ctx);
      throw std::bad_alloc{};
    }
    JS_AddIntrinsicRegExpCompiler(ctx);
  }
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
  ~Context() { JS_FreeContext(ctx); }
};

struct Value {
  JSContext* ctx;
  JSValue v;
  Value(JSContext* c, JSValue val) : ctx(c), v(val) {}
  Value(const Value&) = delete;
  Value& operator=(const Value&) = delete;
  ~Value() { JS_FreeValue(ctx, v); }
};

std::string to_string(JSContext* ctx, JSValueConst v) {
  const char* s = JS_ToCString(ctx, v);
  if (!s) return {};
  std::string out{s};
  JS_FreeCString(ctx, s);
  return out;
}

// When the heap is full even the "out of memory" error object cannot be allocated and the thrown
// value degrades (to null), so also go by how full the heap is.
bool near_limit(JSRuntime* rt) {
  JSMemoryUsage u;
  JS_ComputeMemoryUsage(rt, &u);
  return u.malloc_limit > 0 && u.malloc_size + u.malloc_limit / 16 >= u.malloc_limit;
}

JsError take_exception(JSContext* ctx) {
  Value exc{ctx, JS_GetException(ctx)};
  if (JS_IsUncatchableError(exc.v)) return JsTimeout{};  // our interrupt handler fired
  JsException e{.message = to_string(ctx, exc.v), .stack = {}, .line = 0};
  if (e.message == "InternalError: out of memory" || near_limit(JS_GetRuntime(ctx)))
    return JsOutOfMemory{};
  if (JS_IsError(exc.v)) {
    Value stack{ctx, JS_GetPropertyStr(ctx, exc.v, "stack")};
    if (JS_IsString(stack.v)) e.stack = to_string(ctx, stack.v);
    // innermost "<input>:LINE:COL" frame
    if (auto at = e.stack.find("<input>:"); at != std::string::npos)
      e.line = std::atoi(e.stack.c_str() + at + 8);
  }
  return e;
}

std::expected<json, JsError> run(JSContext* ctx, std::string_view code, const json& globals) {
  if (!globals.empty()) {
    const std::string text = globals.dump();
    Value obj{ctx, JS_ParseJSON(ctx, text.data(), text.size(), "<globals>")};
    if (JS_IsException(obj.v)) return std::unexpected(take_exception(ctx));
    Value global{ctx, JS_GetGlobalObject(ctx)};
    for (const auto& [key, _] : globals.items()) {
      if (JS_SetPropertyStr(ctx, global.v, key.c_str(),
                            JS_GetPropertyStr(ctx, obj.v, key.c_str())) < 0)
        return std::unexpected(take_exception(ctx));
    }
  }

  // JS_Eval needs a NUL-terminated buffer.
  const std::string src{code};
  Value result{ctx, JS_Eval(ctx, src.c_str(), src.size(), "<input>", JS_EVAL_TYPE_GLOBAL)};
  if (JS_IsException(result.v)) return std::unexpected(take_exception(ctx));
  if (JS_IsUndefined(result.v)) return json(nullptr);

  Value text{ctx, JS_JSONStringify(ctx, result.v, JS_UNDEFINED, JS_UNDEFINED)};
  if (JS_IsException(text.v)) return std::unexpected(take_exception(ctx));
  if (JS_IsUndefined(text.v)) return json(nullptr);  // functions, symbols
  return json::parse(to_string(ctx, text.v));
}

}  // namespace

std::expected<json, JsError> eval(std::string_view code, const json& globals, const Limits& limits,
                                  std::stop_token stop) {
  if (!tl_runtime) tl_runtime = std::make_unique<Runtime>();
  JSRuntime* rt = tl_runtime->rt;
  JS_SetMemoryLimit(rt, limits.memory);
  tl_runtime->deadline = {Clock::now() + limits.timeout, std::move(stop)};

  std::expected<json, JsError> out;
  {
    Context c{rt};
    out = run(c.ctx, code, globals);
  }
  // A failed allocation can leave the heap half-built; start the next eval on a clean runtime.
  if (!out && std::holds_alternative<JsOutOfMemory>(out.error()))
    tl_runtime.reset();
  else
    JS_RunGC(rt);  // collect cycles left by the freed context before the next eval
  return out;
}

}  // namespace sutra::js
