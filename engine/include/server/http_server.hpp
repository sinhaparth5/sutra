#pragma once

#include <cstdint>
#include <string>

namespace sutra::server {

struct ServerOptions {
  std::string host = "127.0.0.1";
  std::uint16_t port = 8080;
  unsigned threads = 0;  // 0 = std::thread::hardware_concurrency()
};

// Blocks until SIGINT/SIGTERM. Returns the process exit code.
int run_server(const ServerOptions& opts);

}  // namespace sutra::server
