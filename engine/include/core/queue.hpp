#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/executor.hpp"

namespace sutra {

// Bounded FIFO in front of the executor; every daemon run (API, cron, webhook) goes through it.
// submit() writes a QUEUED row and returns false when the queue is full, so callers shed load
// (API 429, webhook 503, cron MISSED) instead of growing memory. Runner threads pick the oldest job
// whose workflow is below its maxConcurrency and run it (the executor flips the row to RUNNING).
class ExecutionQueue {
 public:
  struct Options {
    std::size_t capacity = 1024;  // queued jobs, not counting running ones
    // ponytail: fixed runner count = max concurrent executions; each blocks a thread while its
    // nodes run on the pool. Make it a setting if 2x cores is the wrong default.
    std::size_t runners = 0;  // 0 = 2 x hardware threads (min 4)
  };

  ExecutionQueue(Executor& executor, storage::Writer* writer, Options opts);
  // Queued jobs become INTERRUPTED, running ones are canceled and joined.
  ~ExecutionQueue();
  ExecutionQueue(const ExecutionQueue&) = delete;
  ExecutionQueue& operator=(const ExecutionQueue&) = delete;

  // Called once with the result when the execution ends, from a runner thread (or the caller of
  // cancel() / the destructor for a job that never ran: status CANCELED / INTERRUPTED).
  using Done = std::move_only_function<void(const ExecutionResult&)>;

  // Mints req.info.id when empty. Throws storage::Backpressure if the writer is saturated.
  // On false (queue full) `done` is dropped without a call.
  bool submit(Workflow wf, ExecutionRequest& req, Done done = {});
  // Queued: dropped and marked CANCELED. Running: stop requested. False if neither.
  bool cancel(std::string_view id);
  // Shutdown: later submits return false, queued jobs become INTERRUPTED (boot recovery retries
  // them), and running ones get up to `grace` to finish. Returns how many are still running; the
  // destructor cancels those.
  std::size_t drain(std::chrono::milliseconds grace);
  bool active(std::string_view id) const;  // queued or running
  bool workflow_active(std::string_view workflow_id) const;

  struct Stats {
    std::size_t depth, capacity, running;
  };
  Stats stats() const;

  // Called on the runner thread when a job that ran ends, before its Done (failure alerts). Set it
  // before the first submit; what it throws is logged.
  std::function<void(const Workflow&, const ExecutionInfo&, const ExecutionResult&)> on_finish;

 private:
  struct Job {
    Workflow wf;
    ExecutionRequest req;
    Done done;
    // Marks a job that never ran and tells its waiter.
    void drop(ExecutionQueue& q, const std::string& status, const std::string& error);
  };
  struct Run {
    std::string workflow_id;
    std::stop_source stop;
  };

  void loop(std::stop_token stop);
  void finish_queued(std::string id, std::string status, std::string error);  // via the writer
  // A failed cron/webhook run of a workflow with errorWorkflow: queue that workflow at its
  // errorTrigger with {execution: {id, mode, error, lastNodeExecuted}, workflow: {id, name}}.
  void start_error_workflow(const Workflow& wf, const ExecutionInfo& info,
                            const ExecutionResult& res);

  Executor& executor_;
  storage::Writer* writer_;
  std::size_t capacity_;
  bool draining_ = false;  // under mu_

  mutable std::mutex mu_;
  std::condition_variable_any cv_;
  std::deque<Job> queued_;
  std::map<std::string, Run, std::less<>> running_;           // by execution id
  std::map<std::string, std::size_t, std::less<>> per_flow_;  // running count by workflow id
  std::vector<std::jthread> runners_;                         // last: joined first
};

}  // namespace sutra
