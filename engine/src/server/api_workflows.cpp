// Node types, workflows (CRUD, validate, activate, run) and the schedules timeline.
#include "server/api.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <map>
#include <string>

#include "api_internal.hpp"
#include "core/node_types.hpp"
#include "core/uuid.hpp"
#include "core/validate.hpp"
#include "runtime/expr.hpp"
#include "storage/codec.hpp"

namespace sutra::server {

using namespace detail;

namespace {

// Versions kept per workflow besides those an execution ran: SUTRA_WORKFLOW_VERSIONS, default 50.
std::int64_t versions_kept() {
  static const std::int64_t n = [] {
    std::int64_t v = 50;
    const char* env = std::getenv("SUTRA_WORKFLOW_VERSIONS");
    const std::string_view e = env ? env : "";
    std::from_chars(e.data(), e.data() + e.size(), v);  // unparsable: keep default
    return std::max<std::int64_t>(v, 1);
  }();
  return n;
}

// Adds a version to the history (no-op if it is there) and prunes the old ones. Writer thread.
void keep_version(storage::Connection& c, const std::string& id, std::int64_t version,
                  std::string_view def, const std::string& at, std::string_view note) {
  const auto blob = storage::compress(def);
  auto q = c.query(
      "INSERT OR IGNORE INTO workflow_versions(workflow_id, version, definition_zst, saved_at, "
      "note) VALUES (?, ?, ?, ?, ?)");
  if (note.empty())
    q.bind(id, version, std::span{blob}, at, nullptr).run();
  else
    q.bind(id, version, std::span{blob}, at, note).run();
  c.query(
       "DELETE FROM workflow_versions WHERE workflow_id = ?1 AND version <= ?2 AND version NOT "
       "IN (SELECT workflow_version FROM executions WHERE workflow_id = ?1 AND "
       "workflow_version IS NOT NULL)")
      .bind(id, version - versions_kept())
      .run();
}

std::int64_t version_param(const std::string& seg) {
  std::int64_t v = 0;
  const auto [end, ec] = std::from_chars(seg.data(), seg.data() + seg.size(), v);
  if (ec != std::errc{} || end != seg.data() + seg.size() || v < 1)
    throw HttpError{404, "not_found", "version not found"};
  return v;
}

}  // namespace

ApiResponse Api::get_node_types(const Req&) { return reply(builtin_registry().schemas()); }

// Resolves one parameter value against a sample item for the inspector's live preview. A failing
// expression is a normal answer ({error}), not an HTTP error.
// ponytail: $json only; $input/$node see nothing until the inspector sends upstream run data.
ApiResponse Api::preview_expression(const Req& rq) {
  const auto body = parse_body(rq.body);
  const auto it = body.find("expression");
  if (it == body.end() || !it->is_string())
    throw HttpError{400, "bad_request", "\"expression\" must be a string"};
  const auto j = body.value("json", json::object());
  if (!j.is_object()) throw HttpError{400, "bad_request", "\"json\" must be an object"};
  const Node node;
  const NodeContext ctx{.node = node,
                        .inputs = {},
                        .parameters = {},
                        .execution = {},
                        .upstream = {},
                        .log = {},
                        .emit = {},
                        .respond = {},
                        .credential = {},
                        .run_workflow = {},
                        .workflow = {},
                        .tables = {}};
  // Runs on the HTTP thread: a short deadline keeps a runaway loop from stalling it.
  expr::Resolver r{ctx, {}, {.memory = 16 << 20, .timeout = std::chrono::milliseconds{250}}};
  try {
    return reply({{"value", r.resolve(*it, Item{.json = j, .binary = {}, .paired = {}}, 0)}});
  } catch (const std::exception& e) {
    std::string msg = e.what();
    if (msg.starts_with("parameters: ")) msg.erase(0, 12);
    return reply({{"error", msg}});
  }
}

ApiResponse Api::list_workflows(const Req& rq) {
  const auto cursor = param(rq.query, "cursor");  // "<updatedAt>,<id>" of the last item seen
  const auto comma = cursor.find(',');
  if (!cursor.empty() && comma == cursor.npos)
    throw HttpError{400, "bad_request", "malformed cursor"};
  const auto limit = limit_param(rq.query);
  auto r = db_.read();
  // Columns 7-8: the newest execution, one index seek each on executions_workflow_started.
  auto s = r->query(
      "SELECT id, name, active, version, created_at, updated_at, definition_json, "
      "(SELECT status FROM executions e WHERE e.workflow_id = w.id ORDER BY started_at DESC "
      "LIMIT 1), (SELECT started_at FROM executions e WHERE e.workflow_id = w.id ORDER BY "
      "started_at DESC LIMIT 1) FROM workflows w "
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
    auto item = workflow_row(s, false);
    const auto def = json::parse(s.text(6));
    json triggers = json::array();
    for (const auto& n : def["nodes"]) {
      const auto* t = builtin_node_type(n["type"].get<std::string>());
      if (t && t->trigger && !n.value("disabled", false) &&
          !std::ranges::contains(triggers, n["type"]))
        triggers.push_back(n["type"]);
    }
    item["triggers"] = triggers;
    item["nodeCount"] = def["nodes"].size();
    item["lastExecution"] =
        s.is_null(7) ? json(nullptr) : json{{"status", s.text(7)}, {"startedAt", s.text(8)}};
    items.push_back(std::move(item));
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
    keep_version(c, id, 1, def, at, "");
    return 0u;
  });
  return reply(get_workflow(id), 201);
}

ApiResponse Api::read_workflow(const Req& rq) { return reply(get_workflow(rq.seg[1])); }

ApiResponse Api::update_workflow(const Req& rq) {
  const auto b = parse_body(rq.body);
  if (!b.contains("version") || !b["version"].is_number_integer())
    throw HttpError{400, "bad_request", "missing integer \"version\""};
  return reply(save_workflow(rq.seg[1], b["version"].get<std::int64_t>(), parse_definition(b), ""));
}

json Api::save_workflow(const std::string& id, std::int64_t version, const Workflow& wf,
                        std::string_view note) {
  const auto def = serialize_workflow(wf);
  const auto schedules = schedules_of(wf);
  auto hooks = webhooks_of(wf, secrets(id));
  const auto old = get_workflow(id);  // 404
  const auto before = parse_workflow(old["definition"].dump());
  bool active = false;
  write(writer_, "workflow was changed by someone else", [&](storage::Connection& c) {
    auto s =
        c.query("SELECT version, active, definition_json, updated_at FROM workflows WHERE id = ?");
    s.bind(id);
    if (!s.step()) return 404u;
    const auto current = s.int64(0);
    active = s.int64(1) != 0;
    if (current != version) return 409u;
    // Workflows saved before the history existed get their current version recorded first.
    keep_version(c, id, current, s.text(2), std::string{s.text(3)}, "");
    const auto at = now_iso();
    c.query(
         "UPDATE workflows SET name = ?, definition_json = ?, version = version + 1, "
         "updated_at = ? WHERE id = ?")
        .bind(wf.name, def, at, id)
        .run();
    keep_version(c, id, current + 1, def, at, note);
    return 0u;
  });
  if (active) {
    set_webhooks(id, wf, std::move(hooks));
    scheduler_.set(id, schedules);
    poll_now(id, wf);
    mqtt_.set(id, std::make_shared<const Workflow>(wf));
    sync_remote(id, &before, &wf);  // after the save, so a 409 changes nothing remote
  }
  return get_workflow(id);
}

// Newest first. A workflow saved before the history existed lists only its current version.
ApiResponse Api::list_versions(const Req& rq) {
  const auto wf = get_workflow(rq.seg[1]);  // 404
  auto r = db_.read();
  auto s = r->query(
      "SELECT version, saved_at, note, definition_zst FROM workflow_versions "
      "WHERE workflow_id = ? ORDER BY version DESC");
  s.bind(rq.seg[1]);
  json items = json::array();
  while (s.step()) {
    const auto def = json::parse(storage::decompress(s.blob(3)));
    items.push_back({{"version", s.int64(0)},
                     {"savedAt", s.text(1)},
                     {"note", text_or_null(s, 2)},
                     {"nodeCount", def["nodes"].size()}});
  }
  if (items.empty() || items[0]["version"] != wf["version"])
    items.insert(items.begin(), json{{"version", wf["version"]},
                                     {"savedAt", wf["updatedAt"]},
                                     {"note", nullptr},
                                     {"nodeCount", wf["definition"]["nodes"].size()}});
  return reply({{"items", items}});
}

ApiResponse Api::read_version(const Req& rq) {
  const auto v = version_param(rq.seg[3]);
  const auto wf = get_workflow(rq.seg[1]);  // 404
  if (v == wf["version"].get<std::int64_t>())
    return reply({{"version", v},
                  {"savedAt", wf["updatedAt"]},
                  {"note", nullptr},
                  {"definition", wf["definition"]}});
  auto r = db_.read();
  auto s = r->query(
      "SELECT saved_at, note, definition_zst FROM workflow_versions "
      "WHERE workflow_id = ? AND version = ?");
  s.bind(rq.seg[1], v);
  if (!s.step()) throw HttpError{404, "not_found", "version not found"};
  return reply({{"version", v},
                {"savedAt", s.text(0)},
                {"note", text_or_null(s, 1)},
                {"definition", json::parse(storage::decompress(s.blob(2)))}});
}

// Saves the old definition as a new version; history is never rewritten.
ApiResponse Api::restore_version(const Req& rq) {
  const auto old = json::parse(read_version(rq).body);
  const auto current = get_workflow(rq.seg[1])["version"].get<std::int64_t>();
  const auto v = old["version"].get<std::int64_t>();
  return reply(save_workflow(rq.seg[1], current, parse_definition(old),
                             "restored from v" + std::to_string(v)));
}

ApiResponse Api::delete_workflow(const Req& rq) {
  if (queue_.workflow_active(rq.seg[1]))
    throw HttpError{409, "running", "workflow has queued or running executions"};
  if (const auto old = get_workflow(rq.seg[1]); old["active"].get<bool>()) {
    const auto before = parse_workflow(old["definition"].dump());
    sync_remote(rq.seg[1], &before, nullptr);
  }
  write(writer_, "workflow", [&](storage::Connection& c) {
    auto s = c.query("SELECT 1 FROM workflows WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) return 404u;
    c.query("DELETE FROM workflows WHERE id = ?").bind(rq.seg[1]).run();
    return 0u;
  });
  scheduler_.set(rq.seg[1], {});
  mqtt_.set(rq.seg[1], nullptr);
  router_.set(false, rq.seg[1], nullptr);
  router_.set(true, rq.seg[1], nullptr);
  return no_content();
}

ApiResponse Api::toggle_workflow(const Req& rq) {
  const bool on = rq.seg[2] == "activate";
  std::vector<std::pair<std::string, Schedule>> schedules;
  std::vector<std::pair<std::string, Webhook>> hooks;
  const auto cur = get_workflow(rq.seg[1]);  // 404
  Workflow wf = parse_workflow(cur["definition"].dump());
  if (on) {
    require_valid(wf);
    schedules = schedules_of(wf);
    hooks = webhooks_of(wf, secrets(rq.seg[1]));
    sync_remote(rq.seg[1], nullptr, &wf);
  } else if (cur["active"].get<bool>()) {
    sync_remote(rq.seg[1], &wf, nullptr);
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
  if (on) poll_now(rq.seg[1], wf);
  mqtt_.set(rq.seg[1], on ? std::make_shared<const Workflow>(wf) : nullptr);
  return reply(get_workflow(rq.seg[1]));
}

ApiResponse Api::run_workflow(const Req& rq) {
  auto wf = parse_workflow(get_workflow(rq.seg[1])["definition"].dump());
  require_valid(wf);
  return reply({{"executionId", start(rq.seg[1], std::move(wf))}}, 202);
}

ApiResponse Api::list_pins(const Req& rq) {
  get_workflow(rq.seg[1]);  // 404
  auto r = db_.read();
  auto s = r->query("SELECT node_id, data_zst FROM pinned_data WHERE workflow_id = ?");
  s.bind(rq.seg[1]);
  auto out = json::object();
  while (s.step()) out[std::string{s.text(0)}] = items_blob(s.blob(1));
  return reply(out);
}

// Body: [{json: {...}}, ...], the shape of a node run's output.
ApiResponse Api::put_pin(const Req& rq) {
  const auto b = json::parse(rq.body, nullptr, false);
  if (b.is_discarded()) throw HttpError{400, "invalid_json", "request body is not valid JSON"};
  if (!b.is_array() || !std::ranges::all_of(b, [](const json& it) {
        return it.is_object() && it.contains("json") && it["json"].is_object();
      }))
    throw HttpError{400, "bad_request", "body must be an array of {\"json\": {...}} items"};
  auto items = json::array();
  for (const auto& it : b) items.push_back({{"json", it["json"]}});
  const auto blob = storage::compress(items.dump());
  write(writer_, "workflow", [&](storage::Connection& c) {
    if (!c.query("SELECT 1 FROM workflows WHERE id = ?").bind(rq.seg[1]).step()) return 404u;
    c.query("INSERT OR REPLACE INTO pinned_data(workflow_id, node_id, data_zst) VALUES (?, ?, ?)")
        .bind(rq.seg[1], rq.seg[3], std::span{blob})
        .run();
    return 0u;
  });
  return reply(items);
}

ApiResponse Api::delete_pin(const Req& rq) {
  write(writer_, "workflow", [&](storage::Connection& c) {
    if (!c.query("SELECT 1 FROM workflows WHERE id = ?").bind(rq.seg[1]).step()) return 404u;
    c.query("DELETE FROM pinned_data WHERE workflow_id = ? AND node_id = ?")
        .bind(rq.seg[1], rq.seg[3])
        .run();
    return 0u;
  });
  return no_content();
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
  auto w = r->query(
      "SELECT id, name, definition_json, updated_at FROM workflows WHERE active = 1 "
      "ORDER BY name, id");
  // A past fire is missed when no cron run started within a minute of it, counting only fires
  // since the workflow was last activated or saved and more than a minute ago.
  const auto until = std::min(to, now - std::chrono::minutes{1});
  while (w.step()) {
    const auto it = upcoming.find(std::string{w.text(0)});
    if (it == upcoming.end()) continue;
    json next = json::array();
    for (const auto& [at, tid] : it->second) next.push_back({{"at", iso(at)}, {"triggerId", tid}});
    const auto rr = runs.find(it->first);
    static const json kNone = json::array();
    const json& wf_runs = rr == runs.end() ? kNone : rr->second;
    const auto wf = parse_workflow(std::string{w.text(2)});
    json triggers = json::array();
    for (const auto& n : wf.nodes)
      if (n.type == "scheduleTrigger" && !n.disabled)
        triggers.push_back({{"id", n.id},
                            {"cron", n.parameters.value("cron", json{})},
                            {"interval", n.parameters.value("interval", json{})},
                            {"timezone", n.parameters.value("timezone", "UTC")}});
    json missed = json::array();
    const auto since = std::max(from, parse_iso(std::string{w.text(3)}).value_or(from));
    for (const auto& [tid, sch] : schedules_of(wf)) {
      // ponytail: looks at 2000 fires per trigger; an every-second cron only checks its first ~33m.
      std::size_t n = 0;
      for (auto at = next_fire(sch, since); at < until && n < 2000 && missed.size() < 500;
           at = next_fire(sch, at), ++n) {
        const auto lo = iso(at), hi = iso(at + std::chrono::minutes{1});
        const auto started = [](const json& e) -> const std::string& {
          return e["startedAt"].get_ref<const std::string&>();
        };
        const auto i = std::ranges::lower_bound(wf_runs, lo, {}, started);  // runs are sorted
        if (i == wf_runs.end() || started(*i) >= hi)
          missed.push_back({{"at", lo}, {"triggerId", tid}});
      }
    }
    items.push_back({{"workflowId", it->first},
                     {"name", w.text(1)},
                     {"triggers", std::move(triggers)},
                     {"runs", wf_runs},
                     {"upcoming", std::move(next)},
                     {"missed", std::move(missed)}});
  }
  return reply({{"from", iso(from)}, {"to", iso(to)}, {"items", std::move(items)}});
}

}  // namespace sutra::server
