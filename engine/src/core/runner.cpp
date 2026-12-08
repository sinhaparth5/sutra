#include "core/runner.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <random>
#include <thread>

namespace sutra {

namespace {

using std::chrono::milliseconds;

// Sleeps for `d`; true if `stop` fired first.
bool interrupted(std::stop_token stop, milliseconds d) {
  std::mutex m;
  std::condition_variable_any cv;
  std::unique_lock lock{m};
  cv.wait_for(lock, stop, d, [] { return false; });
  return stop.stop_requested();
}

// Delay before attempt `n + 1`: base * 2^(n-1) capped, with equal jitter (half fixed, half random).
milliseconds backoff_delay(const Backoff& b, std::int64_t n) {
  const auto exp = b.base.count() << std::min<std::int64_t>(n - 1, 20);
  const auto d = std::min(exp, b.cap.count());
  thread_local std::mt19937_64 rng{std::random_device{}()};
  return milliseconds{d / 2 + std::uniform_int_distribution<std::int64_t>{0, d - d / 2}(rng)};
}

NodeResult attempt(NodeRunner& runner, NodeContext& ctx, std::stop_token cancel) {
  std::stop_source stop;
  std::stop_callback forward{cancel, [&] { stop.request_stop(); }};
  std::atomic<bool> timed_out = false;
  std::jthread watchdog;
  // ponytail: one watchdog thread per timed attempt; a shared timer wheel if this shows up.
  if (ctx.node.timeout_ms > 0) {
    watchdog = std::jthread{[&, timeout = milliseconds{ctx.node.timeout_ms}](std::stop_token done) {
      if (!interrupted(done, timeout)) {
        timed_out = true;
        stop.request_stop();
      }
    }};
  }

  NodeResult res;
  try {
    res = runner.run(ctx, stop.get_token());
  } catch (const std::exception& e) {
    res = std::unexpected(NodeError{e.what()});
  } catch (...) {
    res = std::unexpected(NodeError{"unknown error"});
  }
  if (watchdog.joinable()) {
    watchdog.request_stop();
    watchdog.join();
  }

  if (cancel.stop_requested()) return std::unexpected(NodeError{"cancelled", true});
  if (timed_out)
    return std::unexpected(
        NodeError{"timed out after " + std::to_string(ctx.node.timeout_ms) + " ms"});
  return res;
}

// Every input item, tagged with where it came from.
Items pass_inputs(const NodeContext& ctx, const std::string* error) {
  Items out;
  for (std::size_t in = 0; in < ctx.inputs.size(); ++in) {
    for (std::size_t i = 0; i < ctx.inputs[in].size(); ++i) {
      Item item = ctx.inputs[in][i];
      item.paired = PairedItem{static_cast<int>(i), static_cast<int>(in)};
      if (error) {
        if (!item.json.is_object()) item.json = nlohmann::json::object();
        item.json["error"] = *error;
      }
      out.push_back(std::move(item));
    }
  }
  return out;
}

}  // namespace

NodeResult run_node(NodeRunner& runner, NodeContext& ctx, const NodeType& type,
                    std::stop_token cancel, Backoff backoff) {
  const auto tries = ctx.node.retry_on_fail ? std::max<std::int64_t>(1, ctx.node.max_tries) : 1;
  NodeResult res;
  for (std::int64_t n = 1;; ++n) {
    res = attempt(runner, ctx, cancel);
    if (res || res.error().cancelled || n >= tries) break;
    if (ctx.log) {
      ctx.log("attempt " + std::to_string(n) + "/" + std::to_string(tries) +
              " failed: " + res.error().message);
    }
    if (interrupted(cancel, backoff_delay(backoff, n)))
      return std::unexpected(NodeError{"cancelled", true});
  }
  if (res || res.error().cancelled) return res;

  switch (ctx.node.on_error) {
    case OnError::Stop:
      return res;
    case OnError::Continue: {
      const Port port{type.outputs.empty() ? "main" : type.outputs.front()};
      return Outputs{{port, pass_inputs(ctx, nullptr)}};
    }
    case OnError::ErrorPort: {
      Items items = pass_inputs(ctx, &res.error().message);
      if (items.empty()) {
        items.emplace_back();
        items.back().json["error"] = res.error().message;
      }
      return Outputs{{"error", std::move(items)}};
    }
  }
  return res;
}

}  // namespace sutra
