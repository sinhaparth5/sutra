// Executions: list, dashboard stats, detail, node runs, cancel, delete.
#include "server/api.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <stdexcept>
#include <string>
#include <vector>

#include "api_internal.hpp"
#include "storage/codec.hpp"

namespace sutra::server {

using namespace detail;

ApiResponse Api::list_executions(const Req& rq) {
  const auto limit = limit_param(rq.query);
  auto r = db_.read();
  // UUIDv7 ids sort by start time, so the last id seen is the cursor, and a from/to window is
  // also an id range: ids open with their creation time (12 hex digits, a dash after 8). The id
  // is minted a moment before started_at is stamped, so the range gets a second of slack each
  // side and started_at decides the exact edge.
  const auto id_at = [&](std::string_view name, std::chrono::seconds slack) -> std::string {
    const auto v = param(rq.query, name);
    if (v.empty()) return "";
    const auto t = parse_iso(v);
    if (!t) throw HttpError{400, "bad_request", std::string{name} + " must be an ISO 8601 time"};
    const auto h = std::format("{:012x}", (*t + slack).time_since_epoch().count());
    return h.substr(0, 8) + "-" + h.substr(8);
  };
  const std::string wid = param(rq.query, "workflowId"), status = param(rq.query, "status");
  // A filter left out becomes `?N = ''` (always true) rather than `(?N = '' OR col = ?N)`, which
  // would hide col's index from the planner. With no stats to go on it would pick any (col, id)
  // index, so a unary + takes the weaker ones out of the running: workflow, then status, then
  // mode, which has only seven values.
  // ponytail: status=SUCCESS&mode=<rare> still walks every SUCCESS row; ANALYZE with stat4 or
  // a (status, mode, id) index if that combination matters.
  const std::pair<std::string, std::string> filters[] = {
      {wid, "workflow_id = ?"},
      {status, wid.empty() ? "status = ?" : "+status = ?"},
      {param(rq.query, "cursor"), "id < ?"},
      {param(rq.query, "mode"), wid.empty() && status.empty() ? "mode = ?" : "+mode = ?"},
      {param(rq.query, "from"), "started_at >= ?"},
      {param(rq.query, "to"), "started_at < ?"},
      {id_at("from", -std::chrono::seconds{1}), "id >= ?"},
      {id_at("to", std::chrono::seconds{1}), "id < ?"}};
  std::string sql{kExecutionSelect};
  std::size_t n = 0;
  for (const auto& [value, clause] : filters) {
    sql += ++n == 1 ? "WHERE " : " AND ";
    sql += value.empty() ? std::format("?{} = ''", n) : std::format("{}{}", clause, n);
  }
  auto s = r->query(sql + " ORDER BY id DESC LIMIT ?");
  const auto& v = filters;
  s.bind(v[0].first, v[1].first, v[2].first, v[3].first, v[4].first, v[5].first, v[6].first,
         v[7].first, limit + 1);
  json items = json::array(), next = nullptr;
  while (s.step()) {
    if (std::ssize(items) == limit) {
      next = items.back()["id"];
      break;
    }
    items.push_back(execution_row(s));
  }
  return reply({{"items", items}, {"nextCursor", next}});
}

ApiResponse Api::get_stats(const Req&) {
  using namespace std::chrono;
  const auto now = floor<milliseconds>(system_clock::now());
  const auto since = iso(now - hours{24});
  const auto today = floor<days>(now);
  const auto month = std::format("{:%F}", today - days{29});  // 30 UTC days, today included
  auto r = db_.read();
  auto s = r->query(
      "SELECT (SELECT COUNT(*) FROM workflows WHERE active = 1), COUNT(*), "
      "COUNT(*) FILTER (WHERE status = 'SUCCESS'), COUNT(*) FILTER (WHERE status = 'FAILED') "
      "FROM executions WHERE started_at >= ?");
  s.bind(since);
  s.step();
  json out = {{"since", since},
              {"activeWorkflows", s.int64(0)},
              {"executions", s.int64(1)},
              {"succeeded", s.int64(2)},
              {"failed", s.int64(3)}};

  // Runs per UTC day. Index-only over executions_started_status (v13).
  // ponytail: UTC days, so a day boundary sits off local midnight; pass a tz offset if it matters.
  json perDay = json::array();
  for (int i = 29; i >= 0; --i)
    perDay.push_back({{"date", std::format("{:%F}", today - days{i})},
                      {"succeeded", 0},
                      {"failed", 0},
                      {"canceled", 0}});
  auto d = r->query(
      "SELECT substr(started_at, 1, 10) AS day, COUNT(*) FILTER (WHERE status = 'SUCCESS'), "
      "COUNT(*) FILTER (WHERE status = 'FAILED'), COUNT(*) FILTER (WHERE status = 'CANCELED') "
      "FROM executions WHERE started_at >= ? GROUP BY day");
  d.bind(month);
  while (d.step())
    for (auto& day : perDay)
      if (day["date"] == d.text(0)) {
        day["succeeded"] = d.int64(1);
        day["failed"] = d.int64(2);
        day["canceled"] = d.int64(3);
      }
  out["days"] = perDay;

  // Duration percentiles over the last 24 h of finished runs.
  // ponytail: reads every duration into memory (~35k on a run every 2.5 s); a histogram table
  // if 24 h ever holds millions.
  std::vector<double> ms;
  auto p = r->query(
      "SELECT (julianday(finished_at) - julianday(started_at)) * 86400000.0 FROM executions "
      "WHERE started_at >= ? AND status IN ('SUCCESS', 'FAILED') AND finished_at IS NOT NULL");
  p.bind(since);
  while (p.step()) ms.push_back(p.real(0));
  const auto pct = [&](double q) -> json {
    if (ms.empty()) return nullptr;
    auto it = ms.begin() + static_cast<std::ptrdiff_t>(q * static_cast<double>(ms.size() - 1));
    std::ranges::nth_element(ms, it);
    return std::llround(*it);
  };
  out["p50Ms"] = pct(0.5);
  out["p95Ms"] = pct(0.95);

  // Workflows with the most failures in 7 days, and their newest failure to link to.
  json failing = json::array();
  auto f = r->query(
      "SELECT e.workflow_id, w.name, COUNT(*), MAX(e.id), MAX(e.started_at) FROM executions e "
      "JOIN workflows w ON w.id = e.workflow_id WHERE e.status = 'FAILED' AND e.started_at >= ? "
      "GROUP BY e.workflow_id ORDER BY 3 DESC, 5 DESC LIMIT 5");
  f.bind(iso(now - days{7}));
  while (f.step())
    failing.push_back({{"workflowId", f.text(0)},
                       {"name", f.text(1)},
                       {"failed", f.int64(2)},
                       {"lastExecutionId", f.text(3)},
                       {"lastFailedAt", f.text(4)}});
  out["failing"] = failing;
  return reply(out);
}

ApiResponse Api::read_execution(const Req& rq) {
  auto r = db_.read();
  json e;
  {
    auto s = r->query(std::string{kExecutionSelect} + "WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) throw not_found("execution");
    e = execution_row(s);
  }
  e["nodes"] = json::array();
  auto s = r->query(
      "SELECT node_id, status, started_at, duration_ms, item_count, error "
      "FROM node_runs WHERE execution_id = ? ORDER BY id");
  s.bind(rq.seg[1]);
  while (s.step())
    e["nodes"].push_back({{"nodeId", s.text(0)},
                          {"status", s.text(1)},
                          {"startedAt", s.text(2)},
                          {"durationMs", s.int64(3)},
                          {"itemCount", s.int64(4)},
                          {"error", text_or_null(s, 5)}});
  return reply(e);
}

ApiResponse Api::read_node_run(const Req& rq) {
  auto r = db_.read();
  auto s = r->query(
      "SELECT status, started_at, duration_ms, item_count, error, input_zst, "
      "output_zst, coalesce(logs, '') FROM node_runs WHERE execution_id = ? AND node_id = ?");
  s.bind(rq.seg[1], rq.seg[3]);
  if (!s.step()) throw not_found("node run");
  return reply({{"nodeId", rq.seg[3]},
                {"status", s.text(0)},
                {"startedAt", s.text(1)},
                {"durationMs", s.int64(2)},
                {"itemCount", s.int64(3)},
                {"error", text_or_null(s, 4)},
                {"input", items_blob(s.blob(5))},
                {"output", items_blob(s.blob(6))},
                {"logs", s.text(7)}});
}

ApiResponse Api::cancel_execution(const Req& rq) {
  if (queue_.cancel(rq.seg[1])) return reply({{"id", rq.seg[1]}, {"status", "canceling"}}, 202);
  if (!db_.read()->query("SELECT 1 FROM executions WHERE id = ?").bind(rq.seg[1]).step())
    throw not_found("execution");
  throw HttpError{409, "not_running", "execution is not running"};
}

ApiResponse Api::retry_execution(const Req& rq) {
  std::string wid, mode, start, trigger;
  {
    auto r = db_.read();
    auto s = r->query(
        "SELECT coalesce(workflow_id, ''), mode, coalesce(start_node, ''), trigger_zst "
        "FROM executions WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) throw not_found("execution");
    wid = s.text(0), mode = s.text(1), start = s.text(2);
    if (!s.blob(3).empty()) trigger = storage::decompress(s.blob(3));
  }
  if (wid.empty() || start.empty())
    throw HttpError{409, "not_retryable", "only runs of a saved workflow can be retried"};
  auto wf = parse_workflow(get_workflow(wid)["definition"].dump());
  require_valid(wf);
  if (!wf.node(start))
    throw HttpError{409, "not_retryable", "the run's trigger node is no longer in the workflow"};
  return reply({{"executionId", resubmit(rq.seg[1], wid, mode, start, trigger, std::move(wf))}},
               202);
}

// ponytail: pins are left out, so a retried manual run executes pinned nodes for real.
std::string Api::resubmit(const std::string& of, const std::string& workflow_id,
                          const std::string& mode, const std::string& start,
                          const std::string& trigger, Workflow wf) {
  Items items;
  for (auto& j : json::parse(trigger.empty() ? "[{}]" : trigger))
    items.push_back({.json = std::move(j), .binary = {}, .paired = {}});
  ExecutionRequest req{
      .info = {.id = "", .workflow_id = workflow_id, .mode = mode, .workflow_name = ""},
      .start = start,
      .trigger_items = std::move(items),
      .pinned = {},
      .respond = {}};
  if (!queue_.submit(std::move(wf), req))
    throw HttpError{429, "queue_full", "execution queue is full, retry later"};
  writer_.post([id = req.info.id, of](storage::Connection& c) {
    c.query("UPDATE executions SET retry_of = ? WHERE id = ?").bind(of, id).run();
  });
  return req.info.id;
}

ApiResponse Api::delete_execution(const Req& rq) {
  if (queue_.active(rq.seg[1]))
    throw HttpError{409, "running", "cancel the execution before deleting it"};
  write(writer_, "execution", [&](storage::Connection& c) {
    auto s = c.query("SELECT 1 FROM executions WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) return 404u;
    c.query("DELETE FROM executions WHERE id = ?").bind(rq.seg[1]).run();
    return 0u;
  });
  return no_content();
}

std::size_t Api::recover() {
  struct Orphan {
    std::string id, workflow_id, mode, start, trigger, definition;
  };
  std::vector<Orphan> found;
  {
    auto r = db_.read();
    auto s = r->query(
        "SELECT e.id, coalesce(e.workflow_id, ''), e.mode, coalesce(e.start_node, ''), "
        "e.trigger_zst, coalesce(w.definition_json, '') FROM executions e LEFT JOIN workflows w "
        "ON w.id = e.workflow_id WHERE e.status IN ('QUEUED', 'RUNNING')");
    while (s.step())
      found.push_back({.id = std::string{s.text(0)},
                       .workflow_id = std::string{s.text(1)},
                       .mode = std::string{s.text(2)},
                       .start = std::string{s.text(3)},
                       .trigger = s.blob(4).empty() ? "" : storage::decompress(s.blob(4)),
                       .definition = std::string{s.text(5)}});
  }
  if (found.empty()) return 0;
  // node_runs rows are written when a node finishes, so there are none left open to close.
  const auto at = now_iso();
  write(writer_, "execution", [&](storage::Connection& c) {
    c.query(
         "UPDATE executions SET status = 'INTERRUPTED', finished_at = ?, error = ? "
         "WHERE status IN ('QUEUED', 'RUNNING')")
        .bind(at, "process exited during execution (recovered at " + at + ")")
        .run();
    return 0u;
  });
  for (const auto& o : found) {
    if (o.definition.empty() || o.start.empty()) continue;
    try {
      // ponytail: re-runs the definition saved now, not the one that was running.
      auto wf = parse_workflow(o.definition);
      if (!wf.retry_on_crash || !wf.node(o.start)) continue;
      resubmit(o.id, o.workflow_id, o.mode, o.start, o.trigger, std::move(wf));
    } catch (const std::exception& e) {
      log::warn("execution {} not retried: {}", o.id, e.what());
    }
  }
  return found.size();
}

std::size_t Api::prune(SysMs now, std::chrono::days max_age, std::int64_t max_count) {
  constexpr std::size_t kBatch = 500;  // ~10 ms per op under ASan; 1000 hit 26 ms
  const auto cutoff = iso(now - max_age);
  std::size_t total = 0;
  for (;;) {
    // One bounded op at a time, so other writes queue behind at most one batch.
    const auto n = writer_
                       .submit([&](storage::Connection& c) {
                         auto s = c.query(
                             "DELETE FROM executions WHERE id IN (SELECT id FROM executions "
                             "WHERE status NOT IN ('QUEUED', 'RUNNING') AND started_at < max(?1, "
                             "coalesce((SELECT started_at FROM executions ORDER BY started_at "
                             "DESC LIMIT 1 OFFSET ?2 - 1), '')) LIMIT ?3) RETURNING id");
                         s.bind(cutoff, max_count, kBatch);
                         std::size_t rows = 0;
                         while (s.step()) ++rows;
                         c.exec("PRAGMA incremental_vacuum");
                         return rows;
                       })
                       .get();
    total += n;
    if (n < kBatch) return total;
  }
}

}  // namespace sutra::server
