#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>

namespace sutra {
class ExecutionQueue;
namespace storage {
class Database;
class Writer;
}  // namespace storage
}  // namespace sutra

namespace sutra::server {

class Api;
class Telemetry;

struct ServerOptions {
  std::string host = "127.0.0.1";
  std::uint16_t port = 8080;
  unsigned threads = 0;                   // 0 = std::thread::hardware_concurrency()
  Api* api = nullptr;                     // serves /api/v1; null = 404
  const ExecutionQueue* queue = nullptr;  // /readyz: red when full; /metrics: depth
  storage::Writer* writer = nullptr;      // /readyz: red when stalled; /metrics
  storage::Database* db = nullptr;        // /metrics: executions by status
  std::size_t body_limit = 16u << 20;     // larger requests get 413
  Telemetry* telemetry = nullptr;         // serves /api/v1/ws; null = 404
  std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();  // logged
  std::stop_token stop;                                  // tests: stops it like a signal
  std::function<void(std::uint16_t port)> on_listening;  // tests: the bound port (for port 0)
};

// Blocks until SIGINT/SIGTERM, then stops accepting and drops open connections. Returns the
// process exit code.
int run_server(const ServerOptions& opts);

}  // namespace sutra::server
