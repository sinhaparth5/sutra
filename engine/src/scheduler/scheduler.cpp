#include "scheduler/scheduler.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <stdexcept>

#include <croncpp.h>

namespace sutra {

using namespace std::chrono;

namespace {

// croncpp computes on std::tm through mktime/localtime. Under TZ=UTC those map wall time 1:1, and
// the zone math is done with <chrono> instead.
// ponytail: forces TZ=UTC process-wide on first use; nothing else in sutra reads local time.
void utc_once() {
  [[maybe_unused]] static const bool once = [] {
    const char* tz = std::getenv("TZ");
    if (!tz || std::string_view{tz} != "UTC") ::setenv("TZ", "UTC", 1);
    ::tzset();
    return true;
  }();
}

}  // namespace

Schedule parse_schedule(const nlohmann::json& p) {
  utc_once();
  const auto bad = [](const std::string& what) { throw std::invalid_argument(what); };
  if (!p.is_object()) bad("parameters must be an object");
  Schedule s;
  const auto missed = p.value("missedRuns", std::string{"skip"});
  if (missed != "skip" && missed != "runOnce") bad("missedRuns must be \"skip\" or \"runOnce\"");
  s.run_missed = missed == "runOnce";

  if (p.contains("interval")) {
    if (!p["interval"].is_number_integer() || p["interval"].get<std::int64_t>() < 1)
      bad("interval must be an integer >= 1 (seconds)");
    s.interval = seconds{p["interval"].get<std::int64_t>()};
    return s;
  }
  if (!p.contains("cron") || !p["cron"].is_string()) bad("cron (string) or interval is required");
  s.cron = p["cron"].get<std::string>();
  std::size_t fields = 0;
  for (std::size_t i = 0; i < s.cron.size(); ++i)
    fields += s.cron[i] != ' ' && (i == 0 || s.cron[i - 1] == ' ');
  if (fields == 5)
    s.cron = "0 " + s.cron;
  else if (fields != 6)
    bad("cron must have 5 or 6 fields");
  try {
    cron::make_cron(s.cron);
  } catch (const cron::bad_cronexpr& e) {
    bad(std::string{"cron: "} + e.what());
  }
  const auto zone = p.value("timezone", std::string{"UTC"});
  try {
    s.tz = locate_zone(zone);
  } catch (const std::runtime_error&) {
    bad("unknown timezone \"" + zone + "\"");
  }
  return s;
}

SysMs next_fire(const Schedule& s, SysMs after) {
  if (s.interval > 0s) return after + s.interval;
  // ponytail: re-parses the expression per call (microseconds); cache it if profiling says so.
  const auto cex = cron::make_cron(s.cron);
  auto local = s.tz->to_local(floor<seconds>(after));
  for (int i = 0; i < 4; ++i) {  // bounded: only an already-passed ambiguous slot repeats
    const auto t = cron::cron_next(cex, static_cast<std::time_t>(local.time_since_epoch().count()));
    if (t == static_cast<std::time_t>(-1)) break;
    local = local_seconds{seconds{t}};
    auto at = s.tz->to_sys(local, choose::earliest);  // a gap maps to its end
    if (at <= after) at = s.tz->to_sys(local, choose::latest);
    if (at > after) return at;
  }
  return SysMs::max();
}

Scheduler::Scheduler(Fire fire, Clock now)
    : fire_(std::move(fire)),
      now_(now ? std::move(now) : [] { return floor<milliseconds>(system_clock::now()); }),
      thread_([this](std::stop_token st) { loop(st); }) {}

void Scheduler::set(const std::string& workflow_id,
                    std::vector<std::pair<std::string, Schedule>> triggers,
                    std::optional<SysMs> last_run) {
  std::lock_guard lock{mu_};
  if (triggers.empty()) {
    flows_.erase(workflow_id);
  } else {
    auto& f = flows_[workflow_id];
    f.gen = ++gen_;
    f.triggers.clear();
    const auto now = now_();
    for (auto& [id, s] : triggers) {
      const bool missed = last_run && s.run_missed && next_fire(s, *last_run) <= now;
      const auto next = missed ? now : next_fire(s, now);
      if (next != SysMs::max()) heap_.push({next, workflow_id, id, f.gen});
      f.triggers[id] = {std::move(s), next};
    }
  }
  wake_ = true;
  cv_.notify_one();
}

std::map<std::string, Scheduler::Fires> Scheduler::upcoming(SysMs from, SysMs to,
                                                            std::size_t cap) const {
  std::lock_guard lock{mu_};
  std::map<std::string, Fires> out;
  for (const auto& [wid, f] : flows_) {
    auto& fires = out[wid];
    for (const auto& [tid, t] : f.triggers) {
      std::size_t n = 0;
      for (auto at = t.next; at < to && n < cap; at = next_fire(t.s, at))
        if (at >= from) fires.emplace_back(at, tid), ++n;
    }
    std::ranges::sort(fires);
  }
  return out;
}

void Scheduler::loop(std::stop_token stop) {
  std::unique_lock lock{mu_};
  while (!stop.stop_requested()) {
    const auto now = now_();
    std::optional<SysMs> wait_until;
    while (!heap_.empty()) {
      const auto e = heap_.top();
      const auto f = flows_.find(e.workflow_id);
      if (f == flows_.end() || f->second.gen != e.gen) {  // stale: updated or removed since
        heap_.pop();
        continue;
      }
      if (e.at > now) {
        wait_until = e.at;
        break;
      }
      heap_.pop();
      auto& t = f->second.triggers.at(e.trigger_id);
      t.next = next_fire(t.s, e.at);  // keep cadence; skip slots missed while busy
      if (t.next <= now) t.next = next_fire(t.s, now);
      if (t.next != SysMs::max()) heap_.push({t.next, e.workflow_id, e.trigger_id, e.gen});
      lock.unlock();
      fire_(e.workflow_id, e.trigger_id);
      lock.lock();
    }
    heartbeat_ = std::chrono::steady_clock::now().time_since_epoch().count();
    constexpr SysMs::duration kBeat{1000};
    if (!wake_)
      cv_.wait_for(lock, stop, wait_until ? std::min(*wait_until - now, kBeat) : kBeat,
                   [&] { return wake_; });
    wake_ = false;
  }
}

}  // namespace sutra
