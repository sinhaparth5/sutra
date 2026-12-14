#include "runtime/js.hpp"

#include <quickjs.h>

#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <vector>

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
        JS_AddIntrinsicProxy(ctx) || JS_AddIntrinsicBigInt(ctx)) {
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
  // A thrown null is how quickjs reports OOM when the error object itself cannot be allocated; by
  // then the frame's locals may be freed and the heap no longer looks full.
  // ponytail: a user's own `throw null` also reads as OOM; a counting JSMallocFunctions allocator
  // with its own limit flag would tell them apart.
  if (e.message == "InternalError: out of memory" || JS_IsNull(exc.v) ||
      near_limit(JS_GetRuntime(ctx)))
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

std::expected<json, JsError> to_json(JSContext* ctx, JSValueConst v) {
  if (JS_IsUndefined(v)) return json(nullptr);
  Value text{ctx, JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED)};
  if (JS_IsException(text.v)) return std::unexpected(take_exception(ctx));
  if (JS_IsUndefined(text.v)) return json(nullptr);  // functions, symbols
  return json::parse(to_string(ctx, text.v));
}

JSValue to_js(JSContext* ctx, const json& v) {
  const std::string text = v.dump();
  return JS_ParseJSON(ctx, text.data(), text.size(), "<json>");
}

JSValue call_native(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic);

}  // namespace

struct Scope::Impl {
  Context c;
  std::unordered_map<std::string, JSValue> compiled;  // code -> function, owned
  std::vector<Native> natives;                        // indexed by the JS function's magic
  bool oom = false;
  explicit Impl(JSRuntime* rt) : c{rt} { JS_SetContextOpaque(c.ctx, this); }
  ~Impl() {
    for (auto& [_, fn] : compiled) JS_FreeValue(c.ctx, fn);
  }
  template <class T>
  std::expected<T, JsError> fail() {
    JsError e = take_exception(c.ctx);
    oom = oom || std::holds_alternative<JsOutOfMemory>(e);
    return std::unexpected(std::move(e));
  }
};

namespace {

JSValue call_native(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
  auto* impl = static_cast<Scope::Impl*>(JS_GetContextOpaque(ctx));
  auto arg = to_json(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
  if (!arg) return JS_ThrowTypeError(ctx, "argument is not JSON");
  try {
    return to_js(ctx, impl->natives[static_cast<std::size_t>(magic)](*arg));
  } catch (const std::exception& e) {
    return JS_ThrowPlainError(ctx, "%s", e.what());
  }
}

}  // namespace

Scope::Scope(const Limits& limits, std::stop_token stop) {
  if (!tl_runtime) tl_runtime = std::make_unique<Runtime>();
  JSRuntime* rt = tl_runtime->rt;
  JS_SetMemoryLimit(rt, limits.memory);
  tl_runtime->deadline = {Clock::now() + limits.timeout, std::move(stop)};
  p_ = std::make_unique<Impl>(rt);
}

Scope::~Scope() {
  const bool oom = p_->oom;
  JSRuntime* rt = tl_runtime->rt;
  p_.reset();
  // A failed allocation can leave the heap half-built; start the next scope on a clean runtime.
  if (oom)
    tl_runtime.reset();
  else
    JS_RunGC(rt);  // collect cycles left by the freed context
}

std::expected<void, JsError> Scope::set(const std::string& name, const json& value) {
  JSContext* ctx = p_->c.ctx;
  JSValue v = to_js(ctx, value);
  if (JS_IsException(v)) return p_->fail<void>();
  Value global{ctx, JS_GetGlobalObject(ctx)};
  if (JS_SetPropertyStr(ctx, global.v, name.c_str(), v) < 0) return p_->fail<void>();  // takes v
  return {};
}

std::expected<void, JsError> Scope::function(const std::string& name, Native fn) {
  JSContext* ctx = p_->c.ctx;
  p_->natives.push_back(std::move(fn));
  JSValue f = JS_NewCFunctionMagic(ctx, call_native, name.c_str(), 1, JS_CFUNC_generic_magic,
                                   static_cast<int>(p_->natives.size() - 1));
  if (JS_IsException(f)) return p_->fail<void>();
  Value global{ctx, JS_GetGlobalObject(ctx)};
  if (JS_SetPropertyStr(ctx, global.v, name.c_str(), f) < 0) return p_->fail<void>();  // takes f
  return {};
}

std::expected<void, JsError> Scope::compile(std::string_view code) {
  auto& cache = p_->compiled;
  std::string src{code};  // JS_Eval needs a NUL-terminated buffer
  if (cache.contains(src)) return {};
  JSContext* ctx = p_->c.ctx;
  JSValue fn = JS_Eval(ctx, src.c_str(), src.size(), "<input>",
                       JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(fn)) return p_->fail<void>();
  cache.emplace(std::move(src), fn);
  return {};
}

std::expected<json, JsError> Scope::eval(std::string_view code) {
  if (auto ok = compile(code); !ok) return std::unexpected(std::move(ok.error()));
  JSContext* ctx = p_->c.ctx;
  // JS_EvalFunction consumes its argument; the cache keeps its own reference.
  Value result{
      ctx, JS_EvalFunction(ctx, JS_DupValue(ctx, p_->compiled.find(std::string{code})->second))};
  if (JS_IsException(result.v)) return p_->fail<json>();
  auto out = to_json(ctx, result.v);
  if (!out) p_->oom = p_->oom || std::holds_alternative<JsOutOfMemory>(out.error());
  return out;
}

std::expected<json, JsError> eval(std::string_view code, const json& globals, const Limits& limits,
                                  std::stop_token stop) {
  Scope s{limits, std::move(stop)};
  for (const auto& [key, value] : globals.items())
    if (auto ok = s.set(key, value); !ok) return std::unexpected(std::move(ok.error()));
  return s.eval(code);
}

}  // namespace sutra::js
