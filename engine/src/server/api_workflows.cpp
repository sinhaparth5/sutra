// Node types, workflows (CRUD, validate, activate, run) and the schedules timeline.
#include "server/api.hpp"

#include <chrono>
#include <map>
#include <string>

#include "api_internal.hpp"
#include "core/uuid.hpp"
#include "core/validate.hpp"

namespace sutra::server {

using namespace detail;

ApiResponse Api::get_node_types(const Req&) { return reply(builtin_registry().schemas()); }

ApiResponse Api::list_workflows(const Req& rq) {
  const auto cursor = param(rq.query, "cursor");  // "<updatedAt>,<id>" of the last item seen
  const auto comma = cursor.find(',');
  if (!cursor.empty() && comma == cursor.npos)
    throw HttpError{400, "bad_request", "malformed cursor"};
  const auto limit = limit_param(rq.query);
  auto r = db_.read();
  auto s = r->query(std::string{kWorkflowSelect} +
                    "WHERE ?1 = '' OR (updated_at, id) < (?1, ?2) "
                    "ORDER BY updated_at DESC, id DESC LIMIT ?3");
  s.bind(cursor.substr(0, comma), comma == cursor.npos ? "" : cursor.substr(comma + 1), limit + 1);
  json items = json::array(), next = nullptr;
  while (s.step()) {
    if (std::ssize(items) == limit) {
      next = items.back()["updatedAt"].get<std::string>() + "," +
             items.back()["id"].get<std::string>();
      break;
    }
    items.push_back(workflow_row(s, false));
  }
  return reply({{"items", items}, {"nextCursor", next}});
}

ApiResponse Api::check_workflow(const Req& rq) {
  const auto b = parse_body(rq.body);
  if (!b.contains("definition")) throw HttpError{400, "bad_request", "missing \"definition\""};
  const auto diags = validate_workflow(b["definition"].dump());
  return reply({{"valid", !has_errors(diags)}, {"diagnostics", diagnostics_json(diags)}});
}

ApiResponse Api::create_workflow(const Req& rq) {
  const auto wf = parse_definition(parse_body(rq.body));
  const auto id = uuid_v7(), at = now_iso(), def = serialize_workflow(wf);
  write(writer_, "workflow", [&](storage::Connection& c) {
    c.query(
         "INSERT INTO workflows(id, name, active, definition_json, version, created_at, "
         "updated_at) VALUES (?, ?, 0, ?, 1, ?, ?)")
        .bind(id, wf.name, def, at, at)
        .run();
    return 0u;
  });
  return reply(get_workflow(id), 201);
}

ApiResponse Api::read_workflow(const Req& rq) { return reply(get_workflow(rq.seg[1])); }

ApiResponse Api::update_workflow(const Req& rq) {
  const auto b = parse_body(rq.body);
  if (!b.contains("version") || !b["version"].is_number_integer())
    throw HttpError{400, "bad_request", "missing integer \"version\""};
  const auto version = b["version"].get<std::int64_t>();
  const auto wf = parse_definition(b);
  const auto def = serialize_workflow(wf);
  const auto schedules = schedules_of(wf);
  auto hooks = webhooks_of(wf);
  bool active = false;
  std::int64_t current = 0;
  write(writer_, "workflow was changed by someone else", [&](storage::Connection& c) {
    auto s = c.query("SELECT version, active FROM workflows WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) return 404u;
    current = s.int64(0);
    active = s.int64(1) != 0;
    if (current != version) return 409u;
    c.query(
         "UPDATE workflows SET name = ?, definition_json = ?, version = version + 1, "
         "updated_at = ? WHERE id = ?")
        .bind(wf.name, def, now_iso(), rq.seg[1])
        .run();
    return 0u;
  });
  if (active) {
    set_webhooks(rq.seg[1], wf, std::move(hooks));
    scheduler_.set(rq.seg[1], schedules);
  }
  return reply(get_workflow(rq.seg[1]));
}

ApiResponse Api::delete_workflow(const Req& rq) {
  if (queue_.workflow_active(rq.seg[1]))
    throw HttpError{409, "running", "workflow has queued or running executions"};
  write(writer_, "workflow", [&](storage::Connection& c) {
    auto s = c.query("SELECT 1 FROM workflows WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) return 404u;
    c.query("DELETE FROM workflows WHERE id = ?").bind(rq.seg[1]).run();
    return 0u;
  });
  scheduler_.set(rq.seg[1], {});
  router_.set(false, rq.seg[1], nullptr);
  router_.set(true, rq.seg[1], nullptr);
  return {204, ""};
}

ApiResponse Api::toggle_workflow(const Req& rq) {
  const bool on = rq.seg[2] == "activate";
  std::vector<std::pair<std::string, Schedule>> schedules;
  std::vector<std::pair<std::string, Webhook>> hooks;
  Workflow wf;
  if (on) {
    wf = parse_workflow(get_workflow(rq.seg[1])["definition"].dump());
    require_valid(wf);
    schedules = schedules_of(wf);
    hooks = webhooks_of(wf);
  }
  write(writer_, "workflow", [&](storage::Connection& c) {
    auto s = c.query("SELECT 1 FROM workflows WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) return 404u;
    c.query("UPDATE workflows SET active = ?, updated_at = ? WHERE id = ?")
        .bind(on ? 1 : 0, now_iso(), rq.seg[1])
        .run();
    return 0u;
  });
  set_webhooks(rq.seg[1], wf, std::move(hooks));
  scheduler_.set(rq.seg[1], std::move(schedules));
  return reply(get_workflow(rq.seg[1]));
}

ApiResponse Api::run_workflow(const Req& rq) {
  auto wf = parse_workflow(get_workflow(rq.seg[1])["definition"].dump());
  require_valid(wf);
  return reply({{"executionId", start(rq.seg[1], std::move(wf))}}, 202);
}

ApiResponse Api::list_schedules(const Req& rq) {
  const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
  const auto time_param = [&](std::string_view name, SysMs fallback) {
    const auto v = param(rq.query, name);
    if (v.empty()) return fallback;
    const auto t = parse_iso(v);
    if (!t) throw HttpError{400, "bad_request", std::string{name} + " must be a UTC ISO-8601 time"};
    return *t;
  };
  const auto from = time_param("from", now - std::chrono::hours{24});
  const auto to = time_param("to", now + std::chrono::hours{24});
  if (to <= from) throw HttpError{400, "bad_request", "to must be after from"};
  // ponytail: 500 fires per trigger; an every-second cron over a week is 600k.
  const auto upcoming = scheduler_.upcoming(from, to, 500);
  auto r = db_.read();
  std::map<std::string, json, std::less<>> runs;
  auto s = r->query(std::string{kExecutionSelect} +
                    "WHERE mode = 'cron' AND started_at >= ? AND started_at < ? "
                    "ORDER BY started_at");
  s.bind(iso(from), iso(to));
  while (s.step()) runs[std::string{s.text(1)}].push_back(execution_row(s));
  json items = json::array();
  auto w = r->query("SELECT id, name FROM workflows WHERE active = 1 ORDER BY name, id");
  while (w.step()) {
    const auto it = upcoming.find(std::string{w.text(0)});
    if (it == upcoming.end()) continue;
    json next = json::array();
    for (const auto& [at, tid] : it->second) next.push_back({{"at", iso(at)}, {"triggerId", tid}});
    const auto rr = runs.find(it->first);
    items.push_back({{"workflowId", it->first},
                     {"name", w.text(1)},
                     {"runs", rr == runs.end() ? json::array() : rr->second},
                     {"upcoming", std::move(next)}});
  }
  return reply({{"from", iso(from)}, {"to", iso(to)}, {"items", std::move(items)}});
}

}  // namespace sutra::server
