#pragma once

#include <condition_variable>
#include <map>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>

#include "core/executor.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::server {

struct ApiResponse {
  unsigned status = 200;
  std::string body;  // JSON; empty for 204
};

// REST API v1 (docs/api/openapi.yaml), transport-free so tests call it directly. Reads lease a
// connection from the pool; writes go through the writer queue.
// ponytail: handlers block their caller (an io thread) on SQLite; move them onto a pool if slow
// queries starve the acceptor.
class Api {
 public:
  // An empty token turns auth off; serve passes $SUTRA_API_TOKEN.
  Api(storage::Database& db, storage::Writer& writer, WorkerPool& pool, std::string token = "");
  ~Api();  // cancels running executions and waits for them
  Api(const Api&) = delete;
  Api& operator=(const Api&) = delete;

  // target: path under /api/v1 plus query string. authorization: the Authorization header.
  ApiResponse handle(std::string_view method, std::string_view target, std::string_view body,
                     std::string_view authorization = "");

 private:
  struct Running {
    std::string workflow_id;
    std::stop_source stop;
  };

  ApiResponse route(std::string_view method, std::string_view path, std::string_view query,
                    std::string_view body);
  std::string start(const std::string& workflow_id, Workflow wf);  // returns the execution id

  storage::Database& db_;
  storage::Writer& writer_;
  Executor executor_;
  std::string token_;

  std::mutex mu_;
  std::condition_variable idle_;
  std::map<std::string, Running, std::less<>> running_;  // by execution id
};

}  // namespace sutra::server
