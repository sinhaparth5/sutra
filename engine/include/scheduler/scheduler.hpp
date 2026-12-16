#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace sutra {

using SysMs = std::chrono::sys_time<std::chrono::milliseconds>;

// A scheduleTrigger's parameters: {"cron": "0 9 * * MON-FRI", "timezone": "Asia/Kolkata"} or
// {"interval": 300} (seconds), plus "missedRuns": "skip" (default) | "runOnce".
struct Schedule {
  std::string cron;  // 6 fields, seconds first (5-field input gets "0 " prepended)
  const std::chrono::time_zone* tz = nullptr;
  std::chrono::seconds interval{0};  // > 0: interval mode, cron unused
  bool run_missed = false;
};

// Throws std::invalid_argument naming the bad parameter.
Schedule parse_schedule(const nlohmann::json& params);

// First fire time strictly after `after`, or SysMs::max() if there is none. Cron times are wall
// times in s.tz: a time skipped by a DST gap fires at the end of the gap; a time repeated by a DST
// overlap fires once, at its first occurrence (the repeated hour does not fire again).
SysMs next_fire(const Schedule& s, SysMs after);

// One jthread sleeping until the earliest fire time (min-heap); set() wakes it. Updates bump the
// workflow's generation instead of removing heap entries: stale entries are dropped when they reach
// the top. fire() runs on the scheduler thread and must not block for long.
class Scheduler {
 public:
  using Fire = std::function<void(const std::string& workflow_id, const std::string& trigger_id)>;
  using Clock = std::function<SysMs()>;

  explicit Scheduler(Fire fire, Clock now = {});
  Scheduler(const Scheduler&) = delete;
  Scheduler& operator=(const Scheduler&) = delete;

  // Replaces the workflow's schedules; empty removes it. With last_run set (boot), a runOnce
  // trigger that missed a slot in (last_run, now] fires right away.
  void set(const std::string& workflow_id, std::vector<std::pair<std::string, Schedule>> triggers,
           std::optional<SysMs> last_run = {});

  // Every scheduled workflow, with up to `cap` fire times per trigger in [from, to), sorted.
  using Fires = std::vector<std::pair<SysMs, std::string>>;  // (at, trigger id)
  std::map<std::string, Fires> upcoming(SysMs from, SysMs to, std::size_t cap) const;

  // When the loop last went round; it wakes at least every second, so an old one means it is stuck
  // (e.g. in fire()). Real time, whatever the Clock.
  std::chrono::steady_clock::time_point heartbeat() const {
    return std::chrono::steady_clock::time_point{
        std::chrono::steady_clock::duration{heartbeat_.load()}};
  }

 private:
  struct Entry {
    SysMs at;
    std::string workflow_id, trigger_id;
    std::uint64_t gen;
    bool operator>(const Entry& o) const { return at > o.at; }
  };
  struct Trigger {
    Schedule s;
    SysMs next;
  };
  struct Flow {
    std::uint64_t gen;
    std::map<std::string, Trigger> triggers;
  };

  void loop(std::stop_token stop);

  Fire fire_;
  Clock now_;
  mutable std::mutex mu_;
  std::condition_variable_any cv_;
  // ponytail: stale entries linger until they surface; compact if updates outpace fires.
  std::priority_queue<Entry, std::vector<Entry>, std::greater<>> heap_;
  std::map<std::string, Flow> flows_;
  std::uint64_t gen_ = 0;
  bool wake_ = false;
  std::atomic<std::chrono::steady_clock::rep> heartbeat_{
      std::chrono::steady_clock::now().time_since_epoch().count()};
  std::jthread thread_;  // last: joined first
};

}  // namespace sutra
