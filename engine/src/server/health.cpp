#include "server/health.hpp"

#include <unistd.h>

#include <format>
#include <fstream>

#include "core/metrics.hpp"
#include "core/queue.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::server {

using namespace std::chrono_literals;
using json = nlohmann::json;

json readiness(const Probes& p) {
  auto reasons = json::array();
  if (p.writer) {
    const bool fresh = std::chrono::system_clock::now() - p.writer->last_commit() < 1s;
    // A ping that times out stays queued behind the stall, so later probes fail on depth alone.
    const bool ok = fresh || (p.writer->depth() == 0 &&
                              p.writer->submit([](storage::Connection&) {}).wait_for(500ms) ==
                                  std::future_status::ready);
    if (!ok) reasons.push_back("writer: no commit for 1 s and a ping did not round-trip in 500 ms");
  }
  if (p.scheduler_heartbeat && std::chrono::steady_clock::now() - *p.scheduler_heartbeat > 5s)
    reasons.push_back("scheduler: loop heartbeat older than 5 s");
  if (p.queue) {
    const auto q = p.queue->stats();
    if (q.depth >= q.capacity)
      reasons.push_back(std::format("execution queue: full ({}/{})", q.depth, q.capacity));
  }
  return {{"ready", reasons.empty()}, {"reasons", reasons}};
}

std::string metrics_text(const Probes& p) {
  std::string out;
  const auto gauge = [&](std::string_view name, std::string_view help, auto v) {
    out += std::format("# HELP {0} {1}\n# TYPE {0} gauge\n{0} {2}\n", name, help, v);
  };
  if (p.db) {
    out +=
        "# HELP sutra_executions Stored executions by status.\n"
        "# TYPE sutra_executions gauge\n";
    auto r = p.db->read();
    auto s = r->query("SELECT status, count(*) FROM executions GROUP BY status ORDER BY status");
    while (s.step())
      out += std::format("sutra_executions{{status=\"{}\"}} {}\n", s.text(0), s.int64(1));
  }
  auto& m = metrics();
  m.node_seconds.render(out, "sutra_node_duration_seconds", "Node run time.");
  if (p.writer) gauge("sutra_writer_queue_depth", "Ops waiting for the writer.", p.writer->depth());
  m.batch_ops.render(out, "sutra_writer_batch_ops", "Ops per writer transaction.");
  m.commit_seconds.render(out, "sutra_writer_commit_seconds", "Writer transaction latency.");
  if (p.queue) {
    const auto q = p.queue->stats();
    gauge("sutra_execution_queue_depth", "Executions waiting for a runner.", q.depth);
    gauge("sutra_execution_queue_capacity", "Execution queue size limit.", q.capacity);
    gauge("sutra_executions_running", "Executions running now.", q.running);
  }
  out +=
      "# HELP sutra_webhook_requests_total Webhook requests by response status.\n"
      "# TYPE sutra_webhook_requests_total counter\n";
  for (const auto& [code, n] : m.webhook_counts())
    out += std::format("sutra_webhook_requests_total{{code=\"{}\"}} {}\n", code, n);
  // ponytail: Linux only (/proc); the line is left out elsewhere.
  long pages = 0, rss = 0;
  if (std::ifstream statm{"/proc/self/statm"}; statm >> pages >> rss)
    gauge("process_resident_memory_bytes", "Resident memory size in bytes.",
          rss * sysconf(_SC_PAGESIZE));
  return out;
}

}  // namespace sutra::server
