#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/executor.hpp"

namespace sutra::server {

// Fans executor events out to /api/v1/ws clients as JSON frames:
//   {"type", "serverTime", "executionId", "workflowId", "nodeId"?, ...data}
// NODE_* frames carry status, durationMs, itemCount {port: n} and error (cut to 500 bytes), never
// items or logs: the UI fetches those on demand.
class Telemetry {
 public:
  using Frame = std::shared_ptr<const std::string>;

  // One connection's filter and outlet. send() is called under the hub's lock from executor
  // threads: it must only queue the frame.
  struct Subscriber {
    std::mutex mu;
    bool all = false;
    std::set<std::string, std::less<>> executions, workflows;
    std::function<void(Frame)> send;

    // {"type": "subscribe" | "unsubscribe", "executionId" | "workflowId": id or "*"}.
    // Returns an error message, or "" when applied.
    std::string apply(std::string_view message);
  };

  void add(std::weak_ptr<Subscriber> s);
  void publish(const Event& e);  // the executor's EventSink

  // A frame with no execution: {"type", "serverTime", ...extra}.
  static Frame frame(std::string_view type, nlohmann::json extra = nlohmann::json::object());

 private:
  std::mutex mu_;
  std::vector<std::weak_ptr<Subscriber>> subs_;  // expired ones are dropped on publish
};

}  // namespace sutra::server
