#pragma once

#include <string>
#include <string_view>

#include "core/queue.hpp"
#include "scheduler/scheduler.hpp"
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
  Api(storage::Database& db, storage::Writer& writer, ExecutionQueue& queue,
      std::string token = "");

  // target: path under /api/v1 plus query string. authorization: the Authorization header.
  ApiResponse handle(std::string_view method, std::string_view target, std::string_view body,
                     std::string_view authorization = "");

  // Boot: registers the scheduleTriggers of every active workflow, honouring missedRuns since
  // each workflow's last cron run.
  void load_schedules();

 private:
  ApiResponse route(std::string_view method, std::string_view path, std::string_view query,
                    std::string_view body);
  std::string start(const std::string& workflow_id, Workflow wf);  // returns the execution id
  void fire_cron(const std::string& workflow_id, const std::string& trigger_id);

  storage::Database& db_;
  storage::Writer& writer_;
  ExecutionQueue& queue_;
  std::string token_;
  Scheduler scheduler_;  // last: its thread calls fire_cron, so it stops first
};

}  // namespace sutra::server
