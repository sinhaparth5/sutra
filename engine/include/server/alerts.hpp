#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/executor.hpp"
#include "storage/db.hpp"

namespace sutra::security {
class OAuth2;
}

namespace sutra::server {

// Failure alerts (#87): a failed cron, webhook or error execution, or a cron fire MISSED because
// the queue was full, is sent to the channels in settings key "alerts":
//   {enabled, email (comma-separated, through the /settings/email sender), chatType (slack | teams
//   |
//    discord), chatUrl (its incoming webhook), webhookUrl (generic JSON POST), throttleMinutes,
//    baseUrl (for the /executions/{id} link)}
// Only the first alert per workflow per throttleMinutes goes out (0 = every one). Workflows with
// "alerts": false are skipped. Sending runs on one thread of its own; a channel that fails is
// logged and never retried.
class Alerts {
 public:
  struct Alert {
    std::string workflow_id, workflow_name, execution_id, status, node, error;
  };

  Alerts(storage::Database& db, security::OAuth2* oauth = nullptr);
  Alerts(const Alerts&) = delete;
  Alerts& operator=(const Alerts&) = delete;

  nlohmann::json settings();  // every field, defaults when unset
  // Checks and stores `body` (every field required); throws std::invalid_argument.
  void save(storage::Writer& writer, const nlohmann::json& body);

  // ExecutionQueue::on_finish: queues an alert for a FAILED cron, webhook or error run.
  void finished(const Workflow& wf, const ExecutionInfo& info, const ExecutionResult& res);
  // A run that never started (status MISSED); `wf` null when it could not be loaded.
  void missed(const std::string& workflow_id, const Workflow* wf, const std::string& error);
  // Sends a sample alert to every channel now -> the failures, one per channel; empty = all sent.
  std::vector<std::string> test();

 private:
  void raise(Alert a);
  std::vector<std::string> deliver(const nlohmann::json& cfg, const Alert& a);
  void loop(std::stop_token stop);

  storage::Database& db_;
  security::OAuth2* oauth_;
  std::mutex mu_;
  std::condition_variable_any cv_;
  std::deque<std::pair<nlohmann::json, Alert>> q_;  // settings at raise time, alert
  std::map<std::string, std::chrono::steady_clock::time_point> last_;  // by workflow id
  std::jthread thread_;  // last: stopped and joined first
};

}  // namespace sutra::server
