#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <ctime>
#include <format>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "scheduler/scheduler.hpp"

using namespace std::chrono;
using json = nlohmann::json;
using sutra::next_fire;
using sutra::parse_schedule;
using sutra::Schedule;
using sutra::Scheduler;
using sutra::SysMs;

namespace {

SysMs at(const std::string& iso) {  // "2026-03-08T07:00:00Z"
  std::istringstream in{iso};
  SysMs t;
  in >> parse("%FT%TZ", t);
  REQUIRE(in);
  return t;
}

std::string str(SysMs t) { return std::format("{:%FT%TZ}", floor<seconds>(t)); }

Schedule cron(const std::string& expr, const std::string& tz = "UTC") {
  return parse_schedule({{"cron", expr}, {"timezone", tz}});
}

// Records fires; the injectable clock is a counter the test moves.
struct Harness {
  std::atomic<std::int64_t> now_ms{at("2026-12-14T10:00:00Z").time_since_epoch().count()};
  std::mutex mu;
  std::vector<std::string> fired;  // workflow ids
  Scheduler sched{[this](const std::string& w, const std::string&) {
                    std::lock_guard l{mu};
                    fired.push_back(w);
                  },
                  [this] { return SysMs{milliseconds{now_ms.load()}}; }};

  void advance(seconds d) { now_ms += duration_cast<milliseconds>(d).count(); }
  std::vector<std::string> wait_fired(std::size_t n) {  // up to 2 s of real time
    for (int i = 0; i < 200; ++i) {
      {
        std::lock_guard l{mu};
        if (fired.size() >= n) return fired;
      }
      std::this_thread::sleep_for(10ms);
    }
    std::lock_guard l{mu};
    return fired;
  }
};

}  // namespace

TEST_CASE("schedule: parameters", "[scheduler]") {
  CHECK(cron("*/5 * * * *").cron == "0 */5 * * * *");
  CHECK(cron("30 */5 * * * *").cron == "30 */5 * * * *");
  CHECK(parse_schedule({{"interval", 90}}).interval == 90s);
  CHECK(parse_schedule({{"interval", 90}, {"missedRuns", "runOnce"}}).run_missed);
  CHECK_THROWS_AS(cron("* * *"), std::invalid_argument);
  CHECK_THROWS_AS(cron("61 * * * *"), std::invalid_argument);
  CHECK_THROWS_AS(cron("* * * * *", "Mars/Olympus"), std::invalid_argument);
  CHECK_THROWS_AS(parse_schedule({{"interval", 0}}), std::invalid_argument);
  CHECK_THROWS_AS(parse_schedule(json::object()), std::invalid_argument);
  CHECK_THROWS_AS(parse_schedule({{"interval", 5}, {"missedRuns", "all"}}), std::invalid_argument);
}

TEST_CASE("schedule: next fire times", "[scheduler]") {
  SECTION("every minute") {
    const auto s = cron("* * * * *");
    CHECK(str(next_fire(s, at("2026-12-14T10:00:30Z"))) == "2026-12-14T10:01:00Z");
    CHECK(str(next_fire(s, at("2026-12-14T10:01:00Z"))) == "2026-12-14T10:02:00Z");
  }
  SECTION("weekdays at 09:00 in Asia/Kolkata (UTC+05:30)") {
    const auto s = cron("0 9 * * MON-FRI", "Asia/Kolkata");
    // Thu 08:00 IST -> Thu 09:00 IST; Fri 09:30 IST -> Mon 09:00 IST.
    CHECK(str(next_fire(s, at("2026-12-17T02:30:00Z"))) == "2026-12-17T03:30:00Z");
    CHECK(str(next_fire(s, at("2026-12-18T04:00:00Z"))) == "2026-12-21T03:30:00Z");
  }
  SECTION("America/New_York across DST") {
    // 2026-03-08 02:00 EST -> 03:00 EDT: 02:30 does not exist and fires at the end of the gap.
    const auto gap = cron("30 2 * * *", "America/New_York");
    CHECK(str(next_fire(gap, at("2026-03-07T12:00:00Z"))) == "2026-03-08T07:00:00Z");
    CHECK(str(next_fire(gap, at("2026-03-08T07:00:00Z"))) == "2026-03-09T06:30:00Z");
    // A fixed wall time keeps it: 09:00 EST is 14:00Z, 09:00 EDT is 13:00Z.
    const auto nine = cron("0 9 * * *", "America/New_York");
    CHECK(str(next_fire(nine, at("2026-03-07T15:00:00Z"))) == "2026-03-08T13:00:00Z");
    // 2026-11-01 02:00 EDT -> 01:00 EST: 01:30 happens twice and fires once, the first time.
    const auto overlap = cron("30 1 * * *", "America/New_York");
    CHECK(str(next_fire(overlap, at("2026-11-01T00:00:00Z"))) == "2026-11-01T05:30:00Z");
    CHECK(str(next_fire(overlap, at("2026-11-01T05:30:00Z"))) == "2026-11-02T06:30:00Z");
    // Starting inside the repeated hour (01:10 EST) still moves forward.
    const auto minute = cron("* * * * *", "America/New_York");
    CHECK(str(next_fire(minute, at("2026-11-01T06:10:00Z"))) == "2026-11-01T06:11:00Z");
  }
  SECTION("interval") {
    CHECK(next_fire(parse_schedule({{"interval", 90}}), at("2026-12-14T10:00:00Z")) ==
          at("2026-12-14T10:01:30Z"));
  }
}

TEST_CASE("scheduler: fires due triggers, wakes on update, drops stale entries", "[scheduler]") {
  Harness h;
  h.sched.set("a", {{"t", parse_schedule({{"interval", 3600}})}});
  std::this_thread::sleep_for(50ms);  // let the thread pick up set() before the clock moves
  // The thread now sleeps ~1h of real time. Moving the clock does not wake it; set() does.
  h.advance(3600s);
  std::this_thread::sleep_for(50ms);
  CHECK(h.wait_fired(0).empty());
  h.sched.set("b", {{"t", parse_schedule({{"interval", 3600}})}});
  CHECK(h.wait_fired(1) == std::vector<std::string>{"a"});

  // Rescheduling "a" leaves its old heap entry stale: it must not fire.
  h.sched.set("a", {{"t", parse_schedule({{"interval", 7200}})}});
  h.advance(3600s);  // a's stale entry and b are due
  h.sched.set("c", {});
  CHECK(h.wait_fired(2) == std::vector<std::string>{"a", "b"});
  std::this_thread::sleep_for(50ms);
  CHECK(h.wait_fired(3).size() == 2);

  h.sched.set("a", {});  // removed: never fires again
  h.advance(7200s);
  h.sched.set("c", {});
  CHECK(h.wait_fired(3) == std::vector<std::string>{"a", "b", "b"});
}

TEST_CASE("scheduler: missed runs on boot", "[scheduler]") {
  Harness h;
  const auto hourly = [](std::string policy) {
    return parse_schedule({{"cron", "0 * * * *"}, {"missedRuns", std::move(policy)}});
  };
  const auto last = SysMs{milliseconds{h.now_ms.load()}} - 2h;
  h.sched.set("skip", {{"t", hourly("skip")}}, last);
  h.sched.set("once", {{"t", hourly("runOnce")}}, last);
  h.sched.set("recent", {{"t", hourly("runOnce")}}, SysMs{milliseconds{h.now_ms.load()}});
  CHECK(h.wait_fired(1) == std::vector<std::string>{"once"});  // one run for two missed slots
  std::this_thread::sleep_for(50ms);
  CHECK(h.wait_fired(2).size() == 1);
}

TEST_CASE("scheduler: projects upcoming fires and idles with 1k schedules", "[scheduler]") {
  Harness h;
  for (int i = 0; i < 1000; ++i)
    h.sched.set("w" + std::to_string(i), {{"t", cron(std::to_string(i % 60) + " 3 * * *")}});
  h.sched.set("m", {{"t", cron("* * * * *")}});
  const auto from = SysMs{milliseconds{h.now_ms.load()}};
  const auto up = h.sched.upcoming(from, from + 5min, 100);
  CHECK(up.size() == 1001);
  CHECK(up.at("m").size() == 4);  // 10:01..10:04; `to` is exclusive
  CHECK(up.at("w0").empty());     // 03:00 is outside the window, the row is still listed
  CHECK(h.sched.upcoming(from, from + 1h, 3).at("m").size() == 3);

  const auto cpu = std::clock();
  std::this_thread::sleep_for(300ms);
  CHECK(std::clock() - cpu < CLOCKS_PER_SEC / 50);  // < 20 ms of CPU while asleep
  CHECK(h.wait_fired(1).empty());
}
