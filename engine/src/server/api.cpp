#include "server/api.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <format>
#include <map>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/nodes.hpp"
#include "core/uuid.hpp"
#include "core/validate.hpp"
#include "core/workflow.hpp"
#include "storage/codec.hpp"

namespace sutra::server {
namespace {

using json = nlohmann::json;

constexpr std::string_view kPrefix = "/api/v1";

struct HttpError : std::runtime_error {
  HttpError(unsigned status, std::string code, const std::string& message, json details = nullptr)
      : std::runtime_error(message),
        status(status),
        code(std::move(code)),
        details(std::move(details)) {}
  unsigned status;
  std::string code;
  json details;
};

HttpError not_found(std::string_view what) {
  return {404, "not_found", std::string{what} + " not found"};
}

ApiResponse reply(const json& j, unsigned status = 200) { return {status, j.dump()}; }

std::string now_iso() {
  return std::format(
      "{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
}

std::string iso(SysMs t) { return std::format("{:%FT%TZ}", t); }

std::optional<SysMs> parse_iso(const std::string& s) {
  std::istringstream in{s};
  SysMs t;
  in >> std::chrono::parse("%FT%TZ", t);
  if (!in || in.peek() != std::char_traits<char>::eof()) return std::nullopt;
  return t;
}

// The workflow's enabled scheduleTriggers, parsed; a bad one is a 400 naming its parameters.
std::vector<std::pair<std::string, Schedule>> schedules_of(const Workflow& wf) {
  std::vector<std::pair<std::string, Schedule>> out;
  for (std::size_t i = 0; i < wf.nodes.size(); ++i) {
    const auto& n = wf.nodes[i];
    if (n.type != "scheduleTrigger" || n.disabled) continue;
    try {
      out.emplace_back(n.id, parse_schedule(n.parameters));
    } catch (const std::invalid_argument& e) {
      throw HttpError{400,
                      "invalid_workflow",
                      "\"" + n.name + "\": " + e.what(),
                      {{"path", std::format("nodes[{}].parameters", i)}}};
    }
  }
  return out;
}

bool same(std::string_view a, std::string_view b) {  // constant time for equal lengths
  if (a.size() != b.size()) return false;
  unsigned char d = 0;
  for (std::size_t i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
  return d == 0;
}

std::string url_decode(std::string_view s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    unsigned char c = 0;
    if (s[i] == '%' && i + 2 < s.size() &&
        std::from_chars(s.data() + i + 1, s.data() + i + 3, c, 16).ptr == s.data() + i + 3) {
      out += static_cast<char>(c);
      i += 2;
    } else {
      out += s[i] == '+' ? ' ' : s[i];
    }
  }
  return out;
}

std::string param(std::string_view query, std::string_view name) {
  while (!query.empty()) {
    const auto amp = query.find('&');
    const auto kv = query.substr(0, amp);
    const auto eq = kv.find('=');
    if (kv.substr(0, eq) == name) return eq == kv.npos ? "" : url_decode(kv.substr(eq + 1));
    query = amp == query.npos ? "" : query.substr(amp + 1);
  }
  return "";
}

std::int64_t limit_param(std::string_view query) {
  const auto s = param(query, "limit");
  std::int64_t n = 50;
  if (!s.empty() && std::from_chars(s.data(), s.data() + s.size(), n).ptr != s.data() + s.size())
    throw HttpError{400, "bad_request", "limit must be an integer"};
  return std::clamp<std::int64_t>(n, 1, 200);
}

json parse_body(std::string_view body) {
  auto j = json::parse(body, nullptr, false);
  if (j.is_discarded()) throw HttpError{400, "invalid_json", "request body is not valid JSON"};
  if (!j.is_object()) throw HttpError{400, "bad_request", "request body must be a JSON object"};
  return j;
}

Workflow parse_definition(const json& body) {
  if (!body.contains("definition")) throw HttpError{400, "bad_request", "missing \"definition\""};
  try {
    return parse_workflow(body["definition"].dump());
  } catch (const WorkflowError& e) {
    throw HttpError{400, "invalid_workflow", e.what(), {{"path", e.path()}}};
  }
}

void require_valid(const Workflow& wf) {
  const auto diags = validate(wf);
  if (has_errors(diags))
    throw HttpError{400, "invalid_workflow", "workflow has errors", diagnostics_json(diags)};
}

json text_or_null(const storage::Stmt& s, int col) {  // NULL and "" (no error) both read as null
  return s.text(col).empty() ? json(nullptr) : json(std::string{s.text(col)});
}

json items_blob(std::span<const unsigned char> blob) {
  return blob.empty() ? json::array() : json::parse(storage::decompress(blob));
}

constexpr std::string_view kWorkflowSelect =
    "SELECT id, name, active, version, created_at, updated_at, definition_json FROM workflows ";

json workflow_row(const storage::Stmt& s, bool definition) {
  json j{{"id", s.text(0)},       {"name", s.text(1)},      {"active", s.int64(2) != 0},
         {"version", s.int64(3)}, {"createdAt", s.text(4)}, {"updatedAt", s.text(5)}};
  if (definition) j["definition"] = json::parse(s.text(6));
  return j;
}

constexpr std::string_view kExecutionSelect =
    "SELECT id, workflow_id, mode, status, started_at, finished_at, error FROM executions ";

json execution_row(const storage::Stmt& s) {
  return {{"id", s.text(0)},
          {"workflowId", text_or_null(s, 1)},
          {"mode", s.text(2)},
          {"status", s.text(3)},
          {"startedAt", s.text(4)},
          {"finishedAt", text_or_null(s, 5)},
          {"error", text_or_null(s, 6)}};
}

// Runs a write on the writer thread and waits for its commit. f returns 0, or an HTTP status that
// is turned into an error after the transaction (so a 404 does not roll back the whole batch).
void write(storage::Writer& w, std::string_view what, auto f) {
  switch (w.submit(std::move(f)).get()) {
    case 0:
      return;
    case 404:
      throw not_found(what);
    default:
      throw HttpError{409, "version_conflict", std::string{what}};
  }
}

}  // namespace

Api::Api(storage::Database& db, storage::Writer& writer, ExecutionQueue& queue, std::string token)
    : db_(db),
      writer_(writer),
      queue_(queue),
      token_(std::move(token)),
      scheduler_([this](const std::string& w, const std::string& t) { fire_cron(w, t); }) {}

void Api::load_schedules() {
  auto r = db_.read();
  auto s = r->query(
      "SELECT w.id, w.definition_json, COALESCE((SELECT MAX(started_at) FROM executions e "
      "WHERE e.workflow_id = w.id AND e.mode = 'cron'), w.updated_at) FROM workflows w "
      "WHERE w.active = 1");
  while (s.step()) {
    const std::string id{s.text(0)};
    try {
      scheduler_.set(id, schedules_of(parse_workflow(s.text(1))),
                     parse_iso(std::string{s.text(2)}));
    } catch (const std::exception& e) {
      std::fprintf(stderr, "sutra: workflow %s not scheduled: %s\n", id.c_str(), e.what());
    }
  }
}

void Api::fire_cron(const std::string& workflow_id, const std::string& trigger_id) {
  try {
    auto r = db_.read();
    auto s = r->query("SELECT definition_json FROM workflows WHERE id = ? AND active = 1");
    s.bind(workflow_id);
    if (!s.step()) return;  // deactivated or deleted while the fire was due
    auto wf = parse_workflow(s.text(0));
    Item tick;
    tick.json = {{"timestamp", now_iso()}};
    ExecutionRequest req{
        .info = {.id = "", .workflow_id = workflow_id, .mode = "cron", .workflow_name = ""},
        .start = trigger_id,
        .trigger_items = Items{std::move(tick)},
        .pinned = {}};
    if (!queue_.submit(std::move(wf), req))
      std::fprintf(stderr, "sutra: cron %s MISSED: execution queue is full\n", workflow_id.c_str());
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra: cron %s MISSED: %s\n", workflow_id.c_str(), e.what());
  }
}

ApiResponse Api::handle(std::string_view method, std::string_view target, std::string_view body,
                        std::string_view authorization) {
  const auto q = target.find('?');
  const auto path = target.substr(0, q);
  const auto query = q == target.npos ? std::string_view{} : target.substr(q + 1);
  try {
    if (!token_.empty() && !same(authorization, "Bearer " + token_))
      throw HttpError{401, "unauthorized", "missing or wrong bearer token"};
    if (!path.starts_with(kPrefix)) throw not_found("route");
    return route(method, path.substr(kPrefix.size()), query, body);
  } catch (const HttpError& e) {
    return reply({{"error", {{"code", e.code}, {"message", e.what()}, {"details", e.details}}}},
                 e.status);
  } catch (const storage::Backpressure& e) {
    return reply({{"error", {{"code", "busy"}, {"message", e.what()}, {"details", nullptr}}}}, 503);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra: api %.*s %.*s: %s\n", static_cast<int>(method.size()),
                 method.data(), static_cast<int>(path.size()), path.data(), e.what());
    return reply({{"error", {{"code", "internal"}, {"message", e.what()}, {"details", nullptr}}}},
                 500);
  }
}

ApiResponse Api::route(std::string_view method, std::string_view path, std::string_view query,
                       std::string_view body) {
  std::vector<std::string> seg;  // "/workflows/42/run" -> {workflows, 42, run}
  for (std::size_t i = 1; i <= path.size();) {
    const auto j = std::min(path.find('/', i), path.size());
    seg.push_back(url_decode(path.substr(i, j - i)));
    i = j + 1;
  }
  const auto is = [&](std::string_view m, std::initializer_list<std::string_view> pattern) {
    if (method != m || seg.size() != pattern.size()) return false;
    std::size_t i = 0;
    for (const auto p : pattern) {
      if (p != "*" && seg[i] != p) return false;
      ++i;
    }
    return true;
  };

  const auto get_workflow = [&](const std::string& id) {
    auto r = db_.read();
    auto s = r->query(std::string{kWorkflowSelect} + "WHERE id = ?");
    s.bind(id);
    if (!s.step()) throw not_found("workflow");
    return workflow_row(s, true);
  };

  // --- node types
  if (is("GET", {"node-types"})) return reply(builtin_registry().schemas());

  // --- workflows
  if (is("GET", {"workflows"})) {
    const auto cursor = param(query, "cursor");  // "<updatedAt>,<id>" of the last item seen
    const auto comma = cursor.find(',');
    if (!cursor.empty() && comma == cursor.npos)
      throw HttpError{400, "bad_request", "malformed cursor"};
    const auto limit = limit_param(query);
    auto r = db_.read();
    auto s = r->query(std::string{kWorkflowSelect} +
                      "WHERE ?1 = '' OR (updated_at, id) < (?1, ?2) "
                      "ORDER BY updated_at DESC, id DESC LIMIT ?3");
    s.bind(cursor.substr(0, comma), comma == cursor.npos ? "" : cursor.substr(comma + 1),
           limit + 1);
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

  if (is("POST", {"workflows", "validate"})) {
    const auto b = parse_body(body);
    if (!b.contains("definition")) throw HttpError{400, "bad_request", "missing \"definition\""};
    const auto diags = validate_workflow(b["definition"].dump());
    return reply({{"valid", !has_errors(diags)}, {"diagnostics", diagnostics_json(diags)}});
  }

  if (is("POST", {"workflows"})) {
    const auto wf = parse_definition(parse_body(body));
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

  if (is("GET", {"workflows", "*"})) return reply(get_workflow(seg[1]));

  if (is("PUT", {"workflows", "*"})) {
    const auto b = parse_body(body);
    if (!b.contains("version") || !b["version"].is_number_integer())
      throw HttpError{400, "bad_request", "missing integer \"version\""};
    const auto version = b["version"].get<std::int64_t>();
    const auto wf = parse_definition(b);
    const auto def = serialize_workflow(wf);
    const auto schedules = schedules_of(wf);
    bool active = false;
    std::int64_t current = 0;
    write(writer_, "workflow was changed by someone else", [&](storage::Connection& c) {
      auto s = c.query("SELECT version, active FROM workflows WHERE id = ?");
      s.bind(seg[1]);
      if (!s.step()) return 404u;
      current = s.int64(0);
      active = s.int64(1) != 0;
      if (current != version) return 409u;
      c.query(
           "UPDATE workflows SET name = ?, definition_json = ?, version = version + 1, "
           "updated_at = ? WHERE id = ?")
          .bind(wf.name, def, now_iso(), seg[1])
          .run();
      return 0u;
    });
    if (active) scheduler_.set(seg[1], schedules);
    return reply(get_workflow(seg[1]));
  }

  if (is("DELETE", {"workflows", "*"})) {
    if (queue_.workflow_active(seg[1]))
      throw HttpError{409, "running", "workflow has queued or running executions"};
    write(writer_, "workflow", [&](storage::Connection& c) {
      auto s = c.query("SELECT 1 FROM workflows WHERE id = ?");
      s.bind(seg[1]);
      if (!s.step()) return 404u;
      c.query("DELETE FROM workflows WHERE id = ?").bind(seg[1]).run();
      return 0u;
    });
    scheduler_.set(seg[1], {});
    return {204, ""};
  }

  if (is("POST", {"workflows", "*", "activate"}) || is("POST", {"workflows", "*", "deactivate"})) {
    const bool on = seg[2] == "activate";
    std::vector<std::pair<std::string, Schedule>> schedules;
    if (on) {
      const auto wf = parse_workflow(get_workflow(seg[1])["definition"].dump());
      require_valid(wf);
      schedules = schedules_of(wf);
    }
    // #37: (un)register the workflow's webhook triggers here.
    write(writer_, "workflow", [&](storage::Connection& c) {
      auto s = c.query("SELECT 1 FROM workflows WHERE id = ?");
      s.bind(seg[1]);
      if (!s.step()) return 404u;
      c.query("UPDATE workflows SET active = ?, updated_at = ? WHERE id = ?")
          .bind(on ? 1 : 0, now_iso(), seg[1])
          .run();
      return 0u;
    });
    scheduler_.set(seg[1], std::move(schedules));
    return reply(get_workflow(seg[1]));
  }

  if (is("POST", {"workflows", "*", "run"})) {
    auto wf = parse_workflow(get_workflow(seg[1])["definition"].dump());
    require_valid(wf);
    return reply({{"executionId", start(seg[1], std::move(wf))}}, 202);
  }

  // --- schedules: per scheduled workflow, cron runs and projected fires in [from, to)
  if (is("GET", {"schedules"})) {
    const auto now =
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    const auto time_param = [&](std::string_view name, SysMs fallback) {
      const auto v = param(query, name);
      if (v.empty()) return fallback;
      const auto t = parse_iso(v);
      if (!t)
        throw HttpError{400, "bad_request", std::string{name} + " must be a UTC ISO-8601 time"};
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
      for (const auto& [at, tid] : it->second)
        next.push_back({{"at", iso(at)}, {"triggerId", tid}});
      const auto rr = runs.find(it->first);
      items.push_back({{"workflowId", it->first},
                       {"name", w.text(1)},
                       {"runs", rr == runs.end() ? json::array() : rr->second},
                       {"upcoming", std::move(next)}});
    }
    return reply({{"from", iso(from)}, {"to", iso(to)}, {"items", std::move(items)}});
  }

  // --- executions
  if (is("GET", {"executions"})) {
    const auto limit = limit_param(query);
    auto r = db_.read();
    // UUIDv7 ids sort by start time, so the last id seen is the cursor.
    // ponytail: the ''-OR filters defeat the (workflow_id, started_at) index; split the query if
    // execution history gets large.
    auto s = r->query(std::string{kExecutionSelect} +
                      "WHERE (?1 = '' OR workflow_id = ?1) AND (?2 = '' OR status = ?2) "
                      "AND (?3 = '' OR id < ?3) ORDER BY id DESC LIMIT ?4");
    s.bind(param(query, "workflowId"), param(query, "status"), param(query, "cursor"), limit + 1);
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

  if (is("GET", {"executions", "*"})) {
    auto r = db_.read();
    json e;
    {
      auto s = r->query(std::string{kExecutionSelect} + "WHERE id = ?");
      s.bind(seg[1]);
      if (!s.step()) throw not_found("execution");
      e = execution_row(s);
    }
    e["nodes"] = json::array();
    auto s = r->query(
        "SELECT node_id, status, started_at, duration_ms, item_count, error "
        "FROM node_runs WHERE execution_id = ? ORDER BY id");
    s.bind(seg[1]);
    while (s.step())
      e["nodes"].push_back({{"nodeId", s.text(0)},
                            {"status", s.text(1)},
                            {"startedAt", s.text(2)},
                            {"durationMs", s.int64(3)},
                            {"itemCount", s.int64(4)},
                            {"error", text_or_null(s, 5)}});
    return reply(e);
  }

  if (is("GET", {"executions", "*", "nodes", "*"})) {
    auto r = db_.read();
    auto s = r->query(
        "SELECT status, started_at, duration_ms, item_count, error, input_zst, "
        "output_zst FROM node_runs WHERE execution_id = ? AND node_id = ?");
    s.bind(seg[1], seg[3]);
    if (!s.step()) throw not_found("node run");
    return reply({{"nodeId", seg[3]},
                  {"status", s.text(0)},
                  {"startedAt", s.text(1)},
                  {"durationMs", s.int64(2)},
                  {"itemCount", s.int64(3)},
                  {"error", text_or_null(s, 4)},
                  {"input", items_blob(s.blob(5))},
                  {"output", items_blob(s.blob(6))}});
  }

  const auto exists = [&](const std::string& id) {
    auto r = db_.read();
    return r->query("SELECT 1 FROM executions WHERE id = ?").bind(id).step();
  };

  if (is("POST", {"executions", "*", "cancel"})) {
    if (queue_.cancel(seg[1])) return reply({{"id", seg[1]}, {"status", "canceling"}}, 202);
    if (!exists(seg[1])) throw not_found("execution");
    throw HttpError{409, "not_running", "execution is not running"};
  }

  if (is("DELETE", {"executions", "*"})) {
    if (queue_.active(seg[1]))
      throw HttpError{409, "running", "cancel the execution before deleting it"};
    write(writer_, "execution", [&](storage::Connection& c) {
      auto s = c.query("SELECT 1 FROM executions WHERE id = ?");
      s.bind(seg[1]);
      if (!s.step()) return 404u;
      c.query("DELETE FROM executions WHERE id = ?").bind(seg[1]).run();
      return 0u;
    });
    return {204, ""};
  }

  throw not_found("route");
}

std::string Api::start(const std::string& workflow_id, Workflow wf) {
  const auto trigger = std::ranges::find_if(wf.nodes, [](const Node& n) {
    const auto* t = builtin_node_type(n.type);
    return t && t->trigger;
  });
  ExecutionRequest req{
      .info = {.id = "", .workflow_id = workflow_id, .mode = "manual", .workflow_name = ""},
      .start = trigger->id,
      .trigger_items = Items{Item{}},
      .pinned = {}};
  if (!queue_.submit(std::move(wf), req))
    throw HttpError{429, "queue_full", "execution queue is full, retry later"};
  return req.info.id;
}

}  // namespace sutra::server
