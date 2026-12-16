#pragma once

#include <chrono>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace sutra {
class ExecutionQueue;
namespace storage {
class Database;
class Writer;
}  // namespace storage
}  // namespace sutra

namespace sutra::server {

// What /readyz and /metrics look at; a null part is skipped.
struct Probes {
  storage::Writer* writer = nullptr;
  storage::Database* db = nullptr;
  const ExecutionQueue* queue = nullptr;
  std::optional<std::chrono::steady_clock::time_point> scheduler_heartbeat;
};

// {ready, reasons: [...]}. Ready = the writer committed within 1 s, or is idle and an empty op
// round-trips within 500 ms (a stall shows within 1.5 s); the scheduler loop beat within 5 s;
// the execution queue is not full.
nlohmann::json readiness(const Probes& p);

// Prometheus text exposition format 0.0.4.
std::string metrics_text(const Probes& p);

}  // namespace sutra::server
