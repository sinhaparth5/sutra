#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <thread>

#include "core/metrics.hpp"
#include "server/health.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {
struct Db {
  fs::path dir =
      fs::temp_directory_path() / ("sutra-health-" + std::to_string(std::random_device{}()));
  sutra::storage::Database db{dir};
  sutra::storage::Writer writer{db.writer()};
  ~Db() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};
}  // namespace

TEST_CASE("health: a stalled writer flips readiness within 2 s", "[server][health]") {
  Db d;
  const sutra::server::Probes p{
      .writer = &d.writer, .db = nullptr, .queue = nullptr, .scheduler_heartbeat = {}};
  REQUIRE(sutra::server::readiness(p)["ready"] == true);

  std::atomic<bool> release{false};
  const auto t0 = std::chrono::steady_clock::now();
  d.writer.post([&](sutra::storage::Connection&) {
    while (!release) std::this_thread::sleep_for(10ms);
  });
  nlohmann::json r;
  while ((r = sutra::server::readiness(p))["ready"] == true) std::this_thread::sleep_for(50ms);
  CHECK(std::chrono::steady_clock::now() - t0 < 2s);
  CHECK_THAT(r["reasons"][0].get<std::string>(), ContainsSubstring("writer"));

  release = true;
  for (int i = 0; i < 40 && sutra::server::readiness(p)["ready"] == false; ++i)
    std::this_thread::sleep_for(50ms);
  CHECK(sutra::server::readiness(p)["ready"] == true);
}

TEST_CASE("health: stale scheduler heartbeat is not ready", "[server][health]") {
  sutra::server::Probes p;
  p.scheduler_heartbeat = std::chrono::steady_clock::now();
  CHECK(sutra::server::readiness(p)["ready"] == true);
  p.scheduler_heartbeat = std::chrono::steady_clock::now() - 6s;
  const auto r = sutra::server::readiness(p);
  CHECK(r["ready"] == false);
  CHECK_THAT(r["reasons"][0].get<std::string>(), ContainsSubstring("scheduler"));
}

TEST_CASE("health: metrics text", "[server][health]") {
  Db d;
  d.writer
      .submit([](sutra::storage::Connection& c) {
        c.exec(
            "INSERT INTO workflows(id, name, definition_json) VALUES ('w', 'w', '{}');"
            "INSERT INTO executions(id, workflow_id, status, mode, started_at) VALUES "
            "('e1', 'w', 'SUCCESS', 'manual', '2026-01-01'), "
            "('e2', 'w', 'SUCCESS', 'manual', '2026-01-01'), "
            "('e3', 'w', 'FAILED', 'manual', '2026-01-01')");
      })
      .get();
  sutra::metrics().node_seconds.observe(0.003);
  sutra::metrics().webhook(200);
  const auto t = sutra::server::metrics_text(
      {.writer = &d.writer, .db = &d.db, .queue = nullptr, .scheduler_heartbeat = {}});
  CHECK_THAT(t, ContainsSubstring("sutra_executions{status=\"SUCCESS\"} 2\n"));
  CHECK_THAT(t, ContainsSubstring("sutra_executions{status=\"FAILED\"} 1\n"));
  CHECK_THAT(t, ContainsSubstring("# TYPE sutra_node_duration_seconds histogram\n"));
  CHECK_THAT(t, ContainsSubstring("sutra_node_duration_seconds_bucket{le=\"+Inf\"}"));
  CHECK_THAT(t, ContainsSubstring("sutra_writer_commit_seconds_count"));
  CHECK_THAT(t, ContainsSubstring("sutra_webhook_requests_total{code=\"200\"}"));
  CHECK_THAT(t, ContainsSubstring("process_resident_memory_bytes "));
}
