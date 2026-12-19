#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <nlohmann/json.hpp>

#include "core/node_types.hpp"
#include "core/queue.hpp"
#include "mock_server.hpp"
#include "server/api.hpp"
#include "storage/codec.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

struct Server {
  fs::path dir =
      fs::temp_directory_path() / ("sutra-api-" + std::to_string(std::random_device{}()));
  sutra::storage::Database db{dir};
  sutra::storage::Writer writer{db.writer()};
  sutra::DataTables tables{db, writer};
  sutra::WorkerPool pool{2};
  sutra::Executor executor{pool, sutra::builtin_registry(), &writer};
  sutra::server::Alerts alerts{db};
  sutra::ExecutionQueue queue;
  sutra::server::Api api;
  bool keep = false;  // leave `dir` for the next Server (a restart)
  explicit Server(sutra::ExecutionQueue::Options q = {})
      : queue{executor, &writer, q}, api{db, writer, queue, nullptr, nullptr, nullptr, &alerts} {
    wire();
  }
  Server(fs::path d, bool keep_dir)
      : dir{std::move(d)},
        queue{executor, &writer, {}},
        api{db, writer, queue, nullptr, nullptr, nullptr, &alerts},
        keep{keep_dir} {
    wire();
  }
  void wire() {
    executor.tables = &tables;
    queue.on_finish = [this](const sutra::Workflow& w, const sutra::ExecutionInfo& i,
                             const sutra::ExecutionResult& r) { alerts.finished(w, i, r); };
  }
  ~Server() {
    // Members are destroyed after this body; remove the directory last.
    std::error_code ec;
    if (!keep) fs::remove_all(dir, ec);
  }

  std::pair<unsigned, json> call(std::string_view method, std::string_view target,
                                 const json& body = nullptr) {
    auto r = api.handle(method, target, body.is_null() ? "" : body.dump());
    return {r.status, r.body.empty() ? json() : json::parse(r.body)};
  }

  // Polls until the execution exists and has a status other than QUEUED/RUNNING (or `want`).
  json wait_for(const std::string& id, std::string_view want) {
    for (int i = 0; i < 500; ++i) {
      auto [st, e] = call("GET", "/api/v1/executions/" + id);
      if (st == 200 && e["status"] == want) return e;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    FAIL("execution " << id << " never reached " << want);
    return {};
  }

  // Polls until the execution exists and has left QUEUED/RUNNING.
  json finished(const std::string& id) {
    for (int i = 0; i < 500; ++i) {
      auto [st, e] = call("GET", "/api/v1/executions/" + id);
      if (st == 200 && e["status"] != "RUNNING" && e["status"] != "QUEUED") return e;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    FAIL("execution " << id << " did not finish");
    return {};
  }
};

json workflow(std::string name, json second = {{"id", "c"},
                                               {"name", "Code"},
                                               {"type", "code"},
                                               {"parameters", {{"code", "return [{n: 1}]"}}}}) {
  return {{"version", 1},
          {"name", std::move(name)},
          {"nodes", {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}}, second}},
          {"edges", {{{"source", "t"}, {"target", second["id"]}}}}};
}

std::string code(const json& j) { return j["error"]["code"]; }

#if defined(__SANITIZE_THREAD__)
constexpr bool kTsan = true;
#elif defined(__has_feature)
constexpr bool kTsan = __has_feature(thread_sanitizer);
#else
constexpr bool kTsan = false;
#endif

}  // namespace

TEST_CASE("api: node types, routing and auth", "[api]") {
  Server s;
  auto [st, types] = s.call("GET", "/api/v1/node-types");
  CHECK(st == 200);
  CHECK(std::ranges::any_of(types, [](const json& t) { return t["type"] == "code"; }));

  CHECK(s.call("GET", "/api/v1/nope").first == 404);
  CHECK(code(s.call("PATCH", "/api/v1/workflows").second) == "not_found");

  const auto preview = [&](json body) {
    return s.call("POST", "/api/v1/expressions/preview", body);
  };
  CHECK(preview({{"expression", "{{ $json.a * 2 }}"}, {"json", {{"a", 21}}}}).second ==
        json{{"value", 42}});
  CHECK(preview({{"expression", "hi {{ $json.n }}"}, {"json", {{"n", "x"}}}}).second ==
        json{{"value", "hi x"}});
  CHECK(preview({{"expression", "{{ nope }}"}})
            .second["error"]
            .get<std::string>()
            .starts_with("ReferenceError"));
  CHECK(preview({{"expression", "{{ while(true){} }}"}}).second.contains("error"));
  CHECK(preview({{"expression", 1}}).first == 400);
}

TEST_CASE("api: workflow CRUD with optimistic concurrency", "[api]") {
  Server s;
  const auto garbled = s.api.handle("POST", "/api/v1/workflows", "{nope");
  CHECK(garbled.status == 400);
  CHECK(code(json::parse(garbled.body)) == "invalid_json");
  CHECK(s.call("POST", "/api/v1/workflows", json::object()).first == 400);
  auto [bad_st, bad] = s.call("POST", "/api/v1/workflows", {{"definition", {{"version", 1}}}});
  CHECK(bad_st == 400);
  CHECK(code(bad) == "invalid_workflow");

  auto [st, wf] = s.call("POST", "/api/v1/workflows", {{"definition", workflow("first")}});
  REQUIRE(st == 201);
  CHECK(wf["version"] == 1);
  CHECK(wf["active"] == false);
  CHECK(wf["name"] == "first");
  const std::string id = wf["id"];
  const auto url = "/api/v1/workflows/" + id;

  auto [get_st, got] = s.call("GET", url);
  CHECK(get_st == 200);
  CHECK(got["definition"]["nodes"][1]["parameters"]["code"] == "return [{n: 1}]");
  CHECK(s.call("GET", "/api/v1/workflows/missing").first == 404);

  auto [put_st, put] = s.call("PUT", url, {{"version", 1}, {"definition", workflow("renamed")}});
  CHECK(put_st == 200);
  CHECK(put["version"] == 2);
  CHECK(put["name"] == "renamed");
  auto [stale_st, stale] = s.call("PUT", url, {{"version", 1}, {"definition", workflow("x")}});
  CHECK(stale_st == 409);
  CHECK(code(stale) == "version_conflict");
  CHECK(s.call("PUT", url, {{"definition", workflow("x")}}).first == 400);
  CHECK(s.call("PUT", "/api/v1/workflows/missing", {{"version", 1}, {"definition", workflow("x")}})
            .first == 404);

  CHECK(s.call("DELETE", url).first == 204);
  CHECK(s.call("GET", url).first == 404);
  CHECK(s.call("DELETE", url).first == 404);
}

TEST_CASE("api: workflow list pages by updatedAt, id", "[api]") {
  Server s;
  for (const auto* n : {"a", "b", "c"})
    REQUIRE(s.call("POST", "/api/v1/workflows", {{"definition", workflow(n)}}).first == 201);

  auto [st, page1] = s.call("GET", "/api/v1/workflows?limit=2");
  REQUIRE(st == 200);
  REQUIRE(page1["items"].size() == 2);
  CHECK(page1["items"][0]["name"] == "c");  // newest first
  CHECK_FALSE(page1["items"][0].contains("definition"));
  CHECK(page1["items"][0]["triggers"] == json{"manualTrigger"});
  CHECK(page1["items"][0]["nodeCount"] == 2);
  CHECK(page1["items"][0]["lastExecution"].is_null());
  REQUIRE(page1["nextCursor"].is_string());

  const std::string cursor = page1["nextCursor"];
  auto [st2, page2] = s.call("GET", "/api/v1/workflows?limit=2&cursor=" + cursor);
  CHECK(st2 == 200);
  REQUIRE(page2["items"].size() == 1);
  CHECK(page2["items"][0]["name"] == "a");
  CHECK(page2["nextCursor"].is_null());

  CHECK(s.call("GET", "/api/v1/workflows?cursor=garbage").first == 400);
  CHECK(s.call("GET", "/api/v1/workflows?limit=x").first == 400);
}

TEST_CASE("api: validate, activate and deactivate", "[api]") {
  Server s;
  auto no_trigger = workflow("bad");
  no_trigger["nodes"].erase(0);
  no_trigger["edges"] = json::array();

  auto [st, ok] = s.call("POST", "/api/v1/workflows/validate", {{"definition", workflow("ok")}});
  CHECK(st == 200);
  CHECK(ok["valid"] == true);
  auto [st2, bad] = s.call("POST", "/api/v1/workflows/validate", {{"definition", no_trigger}});
  CHECK(st2 == 200);
  CHECK(bad["valid"] == false);
  CHECK(bad["diagnostics"][0]["severity"] == "error");

  const std::string good_id =
      s.call("POST", "/api/v1/workflows", {{"definition", workflow("ok")}}).second["id"];
  const std::string bad_id =
      s.call("POST", "/api/v1/workflows", {{"definition", no_trigger}}).second["id"];

  auto [act_st, act] = s.call("POST", "/api/v1/workflows/" + good_id + "/activate");
  CHECK(act_st == 200);
  CHECK(act["active"] == true);
  CHECK(act["version"] == 1);  // activation is not an edit
  CHECK(s.call("POST", "/api/v1/workflows/" + good_id + "/deactivate").second["active"] == false);

  auto [inv_st, inv] = s.call("POST", "/api/v1/workflows/" + bad_id + "/activate");
  CHECK(inv_st == 400);
  CHECK(code(inv) == "invalid_workflow");
  CHECK(inv["error"]["details"].is_array());
  CHECK(s.call("POST", "/api/v1/workflows/missing/activate").first == 404);
  CHECK(s.call("POST", "/api/v1/workflows/missing/deactivate").first == 404);
}

TEST_CASE("api: run a workflow and read its execution", "[api]") {
  Server s;
  const std::string wid =
      s.call("POST", "/api/v1/workflows", {{"definition", workflow("run")}}).second["id"];
  CHECK(s.call("POST", "/api/v1/workflows/missing/run").first == 404);

  auto [st, started] = s.call("POST", "/api/v1/workflows/" + wid + "/run");
  REQUIRE(st == 202);
  const std::string eid = started["executionId"];

  const auto e = s.finished(eid);
  CHECK(e["status"] == "SUCCESS");
  CHECK(e["workflowId"] == wid);
  CHECK(e["mode"] == "manual");
  CHECK(e["error"].is_null());
  REQUIRE(e["nodes"].size() == 2);

  auto [node_st, node] = s.call("GET", "/api/v1/executions/" + eid + "/nodes/c");
  CHECK(node_st == 200);
  CHECK(node["output"][0]["json"]["n"] == 1);
  CHECK(node["output"][0]["port"] == "main");
  CHECK(s.call("GET", "/api/v1/executions/" + eid + "/nodes/zzz").first == 404);
  CHECK(s.call("GET", "/api/v1/executions/missing").first == 404);

  const auto last = s.call("GET", "/api/v1/workflows").second["items"][0]["lastExecution"];
  CHECK(last["status"] == "SUCCESS");
  CHECK(last["startedAt"] == e["startedAt"]);

  auto [list_st, list] = s.call("GET", "/api/v1/executions?workflowId=" + wid + "&status=SUCCESS");
  CHECK(list_st == 200);
  REQUIRE(list["items"].size() == 1);
  CHECK(list["items"][0]["id"] == eid);
  CHECK(s.call("GET", "/api/v1/executions?status=FAILED").second["items"].empty());
  CHECK(s.call("GET", "/api/v1/executions?mode=manual").second["items"].size() == 1);
  CHECK(s.call("GET", "/api/v1/executions?mode=cron").second["items"].empty());
  const std::string at = e["startedAt"];
  CHECK(s.call("GET", "/api/v1/executions?from=" + at).second["items"].size() == 1);
  CHECK(s.call("GET", "/api/v1/executions?to=" + at).second["items"].empty());

  // Retry: a new run with retryOf pointing back.
  auto [retry_st, retry] = s.call("POST", "/api/v1/executions/" + eid + "/retry");
  CHECK(retry_st == 202);
  const std::string rid = retry["executionId"];
  CHECK(s.wait_for(rid, "SUCCESS")["retryOf"] == eid);
  CHECK(s.call("POST", "/api/v1/executions/missing/retry").first == 404);
  CHECK(s.call("DELETE", "/api/v1/executions/" + rid).first == 204);

  CHECK(code(s.call("POST", "/api/v1/executions/" + eid + "/cancel").second) == "not_running");
  CHECK(s.call("POST", "/api/v1/executions/missing/cancel").first == 404);

  CHECK(s.call("DELETE", "/api/v1/executions/" + eid).first == 204);
  CHECK(s.call("GET", "/api/v1/executions/" + eid).first == 404);
  CHECK(s.call("DELETE", "/api/v1/executions/" + eid).first == 404);
}

TEST_CASE("api: pinned httpRequest output feeds downstream with no outbound call", "[api]") {
  Server s;
  // Port 1 refuses connections: an unpinned run fails in the HTTP call itself.
  auto def = workflow("pins", {{"id", "h"},
                               {"name", "Fetch"},
                               {"type", "httpRequest"},
                               {"parameters", {{"url", "http://127.0.0.1:1/"}}}});
  def["nodes"].push_back({{"id", "c"},
                          {"name", "Code"},
                          {"type", "code"},
                          {"parameters",
                           {{"code",
                             "console.log('saw', items.length); "
                             "return items.map(i => ({ n: i.json.id + 1 }));"}}}});
  def["edges"].push_back({{"source", "h"}, {"target", "c"}});
  const std::string wid = s.call("POST", "/api/v1/workflows", {{"definition", def}}).second["id"];
  const auto run = [&] {
    return s.finished(s.call("POST", "/api/v1/workflows/" + wid + "/run").second["executionId"]);
  };
  CHECK(run()["status"] == "FAILED");

  const auto pins = "/api/v1/workflows/" + wid + "/pins";
  CHECK(s.call("PUT", pins + "/h", json{{"id", 41}}).first == 400);
  CHECK(s.call("PUT", "/api/v1/workflows/missing/pins/h", json::array()).first == 404);
  auto [st, stored] = s.call("PUT", pins + "/h", {{{"json", {{"id", 41}}}, {"port", "x"}}});
  CHECK(st == 200);
  CHECK(stored == json{{{"json", {{"id", 41}}}}});
  CHECK(s.call("GET", pins).second == json{{"h", stored}});

  const auto e = run();
  REQUIRE(e["status"] == "SUCCESS");
  const auto c = s.call("GET", "/api/v1/executions/" + e["id"].get<std::string>() + "/nodes/c");
  CHECK(c.second["output"][0]["json"]["n"] == 42);
  CHECK(c.second["logs"] == "saw 1\n");

  CHECK(s.call("DELETE", pins + "/h").first == 204);
  CHECK(s.call("GET", pins).second == json::object());
  CHECK(run()["status"] == "FAILED");
}

TEST_CASE("api: cancel a running execution", "[api]") {
  Server s;
  const json sleep = {{"id", "s"},
                      {"name", "Sleep"},
                      {"type", "executeCommand"},
                      {"parameters", {{"command", "sleep"}, {"args", {"30"}}}}};
  const std::string wid =
      s.call("POST", "/api/v1/workflows", {{"definition", workflow("slow", sleep)}}).second["id"];
  const std::string eid = s.call("POST", "/api/v1/workflows/" + wid + "/run").second["executionId"];

  CHECK(code(s.call("DELETE", "/api/v1/executions/" + eid).second) == "running");
  CHECK(code(s.call("DELETE", "/api/v1/workflows/" + wid).second) == "running");
  CHECK(s.call("POST", "/api/v1/executions/" + eid + "/cancel").first == 202);
  CHECK(s.finished(eid)["status"] == "CANCELED");
}

static json sleeper(std::string name, std::int64_t max_concurrency = 0) {
  auto wf = workflow(std::move(name), {{"id", "s"},
                                       {"name", "Sleep"},
                                       {"type", "executeCommand"},
                                       {"parameters", {{"command", "sleep"}, {"args", {"30"}}}}});
  if (max_concurrency) wf["maxConcurrency"] = max_concurrency;
  return wf;
}

TEST_CASE("api: full execution queue sheds load with 429", "[api][queue]") {
  Server s{{.capacity = 16, .runners = 1}};
  const std::string wid =
      s.call("POST", "/api/v1/workflows", {{"definition", sleeper("flood")}}).second["id"];
  const auto run = [&] { return s.call("POST", "/api/v1/workflows/" + wid + "/run"); };

  const std::string first = run().second["executionId"];
  s.wait_for(first, "RUNNING");  // the only runner is now busy

  // Flood: exactly `capacity` more are accepted, the rest bounce without growing the queue.
  std::vector<std::string> queued;
  int rejected = 0;
  for (int i = 0; i < 2000; ++i) {
    auto [st, body] = run();
    if (st == 202)
      queued.push_back(body["executionId"]);
    else if (st == 429 && code(body) == "queue_full")
      ++rejected;
  }
  CHECK(queued.size() == 16);
  CHECK(rejected == 2000 - 16);
  CHECK(s.queue.stats().depth == 16);
  CHECK(s.wait_for(queued[0], "QUEUED")["status"] == "QUEUED");

  // Canceling a queued run frees its slot at once.
  CHECK(s.call("POST", "/api/v1/executions/" + queued[0] + "/cancel").first == 202);
  CHECK(s.finished(queued[0])["status"] == "CANCELED");
  CHECK(s.queue.stats().depth == 15);
  CHECK(run().first == 202);
  CHECK(run().first == 429);

  // Queued runs still block deleting their workflow.
  CHECK(code(s.call("DELETE", "/api/v1/workflows/" + wid).second) == "running");

  // Canceling the running one lets the next queued run start.
  CHECK(s.call("POST", "/api/v1/executions/" + first + "/cancel").first == 202);
  CHECK(s.finished(first)["status"] == "CANCELED");
  s.wait_for(queued[1], "RUNNING");
  // The rest are canceled (queued) or interrupted (shutdown) when `s` goes away.
}

TEST_CASE("api: maxConcurrency holds runs in the queue", "[api][queue]") {
  Server s{{.capacity = 8, .runners = 4}};
  const std::string wid =
      s.call("POST", "/api/v1/workflows", {{"definition", sleeper("one at a time", 1)}})
          .second["id"];
  CHECK(s.call("GET", "/api/v1/workflows/" + wid).second["definition"]["maxConcurrency"] == 1);
  const auto run = [&]() -> std::string {
    return s.call("POST", "/api/v1/workflows/" + wid + "/run").second["executionId"];
  };
  const auto a = run(), b = run();
  s.wait_for(a, "RUNNING");
  std::this_thread::sleep_for(std::chrono::milliseconds(200));  // free runners must not take b
  CHECK(s.call("GET", "/api/v1/executions/" + b).second["status"] == "QUEUED");

  CHECK(s.call("POST", "/api/v1/executions/" + a + "/cancel").first == 202);
  s.wait_for(b, "RUNNING");
  CHECK(s.call("POST", "/api/v1/executions/" + b + "/cancel").first == 202);
  CHECK(s.finished(b)["status"] == "CANCELED");

  auto bad = sleeper("bad");
  bad["maxConcurrency"] = -1;
  CHECK(code(s.call("POST", "/api/v1/workflows", {{"definition", bad}}).second) ==
        "invalid_workflow");
}

TEST_CASE("queue: drain lets running executions finish within the grace", "[api][queue]") {
  Server s{{.capacity = 8, .runners = 2}};
  auto quick = sleeper("quick");
  quick["nodes"][1]["parameters"]["args"] = {"0.3"};
  const auto id = [&](const json& wf) -> std::string {
    return s.call("POST", "/api/v1/workflows", {{"definition", wf}}).second["id"];
  };
  const auto run = [&](const std::string& wid) -> std::string {
    return s.call("POST", "/api/v1/workflows/" + wid + "/run").second["executionId"];
  };
  const auto q = id(quick), slow = id(sleeper("slow"));
  const auto a = run(q), b = run(slow);
  s.wait_for(a, "RUNNING");
  s.wait_for(b, "RUNNING");
  const auto c = run(q);  // both runners busy: stays queued

  const auto t0 = std::chrono::steady_clock::now();
  CHECK(s.queue.drain(std::chrono::seconds{2}) == 1);  // a finished, b outlived the grace
  CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::seconds{2});
  CHECK(s.call("POST", "/api/v1/workflows/" + q + "/run").first == 429);  // closed to new runs
  CHECK(s.finished(a)["status"] == "SUCCESS");
  CHECK(s.finished(c)["status"] == "INTERRUPTED");
  CHECK(s.queue.cancel(b));  // what ~ExecutionQueue does to the rest
  CHECK(s.finished(b)["status"] == "CANCELED");
}

TEST_CASE("api: activating a scheduleTrigger workflow runs it on its cron", "[api][scheduler]") {
  Server s;
  const auto tick = [](std::string cron) {
    return json{{"version", 1},
                {"name", "tick"},
                {"nodes",
                 {{{"id", "t"},
                   {"name", "Tick"},
                   {"type", "scheduleTrigger"},
                   {"parameters", {{"cron", std::move(cron)}}}}}},
                {"edges", json::array()}};
  };
  const std::string bad =
      s.call("POST", "/api/v1/workflows", {{"definition", tick("nope")}}).second["id"];
  auto [bad_st, bad_body] = s.call("POST", "/api/v1/workflows/" + bad + "/activate");
  CHECK(bad_st == 400);
  CHECK(code(bad_body) == "invalid_workflow");
  CHECK(bad_body["error"]["details"]["path"] == "nodes[0].parameters");
  CHECK(s.call("GET", "/api/v1/workflows/" + bad).second["active"] == false);

  const std::string id =
      s.call("POST", "/api/v1/workflows", {{"definition", tick("* * * * * *")}}).second["id"];
  CHECK(s.call("POST", "/api/v1/workflows/" + id + "/activate").first == 200);
  json item;
  for (int i = 0; i < 300 && (item.is_null() || item["runs"].empty()); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto [st, sched] = s.call("GET", "/api/v1/schedules");
    REQUIRE(st == 200);
    REQUIRE(sched["items"].size() == 1);
    item = sched["items"][0];
  }
  CHECK(item["workflowId"] == id);
  CHECK(item["name"] == "tick");
  REQUIRE(!item["runs"].empty());
  CHECK(item["runs"][0]["mode"] == "cron");
  CHECK(item["upcoming"].size() == 500);  // capped per trigger
  CHECK(item["upcoming"][0]["triggerId"] == "t");

  CHECK(
      s.call("GET", "/api/v1/schedules?from=2026-01-01T00:00:00Z&to=2025-01-01T00:00:00Z").first ==
      400);
  CHECK(s.call("GET", "/api/v1/schedules?from=yesterday").first == 400);

  CHECK(s.call("POST", "/api/v1/workflows/" + id + "/deactivate").first == 200);
  CHECK(s.call("GET", "/api/v1/schedules").second["items"].empty());
}

TEST_CASE("api: schedules list triggers and missed fires", "[api][scheduler]") {
  Server s;
  const json hourly{{"version", 1},
                    {"name", "hourly"},
                    {"nodes",
                     {{{"id", "t"},
                       {"name", "Tick"},
                       {"type", "scheduleTrigger"},
                       {"parameters", {{"cron", "0 * * * *"}, {"timezone", "Asia/Tokyo"}}}}}},
                    {"edges", json::array()}};
  const std::string id = s.call("POST", "/api/v1/workflows", {{"definition", hourly}}).second["id"];
  REQUIRE(s.call("POST", "/api/v1/workflows/" + id + "/activate").first == 200);
  using namespace std::chrono;
  const auto now = floor<milliseconds>(system_clock::now());
  const auto iso = [](auto t) { return std::format("{:%FT%TZ}", floor<milliseconds>(t)); };
  std::vector<sys_time<milliseconds>> fires;  // hour boundaries in (now - 3h, now - 1m)
  for (auto h = ceil<hours>(now - hours{3}); h < now - minutes{1}; h += hours{1})
    fires.push_back(h);
  REQUIRE(fires.size() >= 2);
  s.writer
      .submit([&](sutra::storage::Connection& c) {
        c.query("UPDATE workflows SET updated_at = ? WHERE id = ?")
            .bind(iso(now - hours{3}), id)
            .run();
        c.query(
             "INSERT INTO executions(id, workflow_id, mode, status, started_at) "
             "VALUES ('c1', ?, 'cron', 'SUCCESS', ?)")
            .bind(id, iso(fires[0] + seconds{5}))
            .run();
        return 0;
      })
      .get();
  auto [st, body] = s.call("GET", "/api/v1/schedules?from=" + iso(now - hours{4}));
  REQUIRE(st == 200);
  const auto& item = body["items"][0];
  CHECK(item["triggers"] ==
        json::parse(R"([{"id":"t","cron":"0 * * * *","interval":null,"timezone":"Asia/Tokyo"}])"));
  CHECK(item["runs"].size() == 1);
  REQUIRE(item["missed"].size() == fires.size() - 1);  // fires[0] ran
  CHECK(item["missed"][0]["at"] == iso(fires[1]));
}

TEST_CASE("api: stats count the last 24 hours", "[api]") {
  Server s;
  const json hourly{{"version", 1},
                    {"name", "hourly"},
                    {"nodes",
                     {{{"id", "t"},
                       {"name", "Tick"},
                       {"type", "scheduleTrigger"},
                       {"parameters", {{"cron", "0 0 * * * *"}}}}}},
                    {"edges", json::array()}};
  const std::string id = s.call("POST", "/api/v1/workflows", {{"definition", hourly}}).second["id"];
  REQUIRE(s.call("POST", "/api/v1/workflows/" + id + "/activate").first == 200);
  REQUIRE(s.call("POST", "/api/v1/workflows", {{"definition", workflow("idle")}}).first == 201);
  const auto ago = [](int h) {
    return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(
                                        std::chrono::system_clock::now() - std::chrono::hours{h}));
  };
  s.writer
      .submit([&](sutra::storage::Connection& c) {
        for (const auto& [eid, status, at] : {std::tuple{"e1", "SUCCESS", ago(1)},
                                              {"e2", "SUCCESS", ago(2)},
                                              {"e3", "FAILED", ago(3)},
                                              {"e4", "RUNNING", ago(0)},
                                              {"e5", "FAILED", ago(25)}})
          c.query(
               "INSERT INTO executions(id, workflow_id, mode, status, started_at) "
               "VALUES (?, ?, 'manual', ?, ?)")
              .bind(eid, id, status, at)
              .run();
        return 0;
      })
      .get();
  auto [st, stats] = s.call("GET", "/api/v1/stats");
  REQUIRE(st == 200);
  CHECK(stats["activeWorkflows"] == 1);
  CHECK(stats["executions"] == 4);  // e5 is older than 24 h
  CHECK(stats["succeeded"] == 2);
  CHECK(stats["failed"] == 1);
  CHECK(stats["p50Ms"].is_null());  // nothing has finished_at
  REQUIRE(stats["days"].size() == 30);
  json total = {{"succeeded", 0}, {"failed", 0}};
  for (const auto& d : stats["days"]) {
    total["succeeded"] = total["succeeded"].get<int>() + d["succeeded"].get<int>();
    total["failed"] = total["failed"].get<int>() + d["failed"].get<int>();
  }
  CHECK(total == json{{"succeeded", 2}, {"failed", 2}});  // e5 is within 30 days
  const json last = stats["days"].back();
  CHECK(last["date"] == ago(0).substr(0, 10));
  REQUIRE(stats["failing"].size() == 1);
  CHECK(stats["failing"][0]["name"] == "hourly");
  CHECK(stats["failing"][0]["failed"] == 2);
  CHECK(stats["failing"][0]["lastExecutionId"] == "e5");  // MAX(id): test ids aren't UUIDv7

  s.writer
      .submit([&](sutra::storage::Connection& c) {
        // e1 took 100 ms, e2 300 ms, e3 2 s.
        for (const auto& [eid, ms] : {std::pair{"e1", 100}, {"e2", 300}, {"e3", 2000}})
          c.query(
               "UPDATE executions SET finished_at = strftime('%Y-%m-%dT%H:%M:%fZ', "
               "julianday(started_at) + ? / 86400000.0) WHERE id = ?")
              .bind(ms, eid)
              .run();
        return 0;
      })
      .get();
  stats = s.call("GET", "/api/v1/stats").second;
  CHECK(stats["p50Ms"] == 300);
  CHECK(stats["p95Ms"] == 300);  // nearest-rank below: index floor(0.95 * 2) = 1
}

TEST_CASE("api: stats stay fast over 1M executions", "[api][.bench]") {
  Server s;
  // One run every 2.6 s for 30 days, all inside the chart's window: the worst case.
  s.writer
      .submit([](sutra::storage::Connection& c) {
        c.exec(
            "WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < 999999) "
            "INSERT INTO executions(id, mode, status, started_at, finished_at) "
            "SELECT printf('x%07d', i), 'cron', "
            "CASE WHEN i % 50 = 0 THEN 'FAILED' WHEN i % 97 = 0 THEN 'CANCELED' ELSE 'SUCCESS' "
            "END, strftime('%Y-%m-%dT%H:%M:%fZ', 'now', printf('-%.1f seconds', i * 2.6)), "
            "strftime('%Y-%m-%dT%H:%M:%fZ', 'now', printf('-%.1f seconds', i * 2.6 - 1.5)) "
            "FROM n");
        return 0;
      })
      .get();
  long long ms = 1'000'000;  // best of three, as above
  json stats;
  for (int i = 0; i < 3; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    stats = s.call("GET", "/api/v1/stats").second;
    ms = std::min<long long>(ms, std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - t0)
                                     .count());
  }
  INFO("stats took " << ms << " ms");
  CHECK(stats["p50Ms"] == 1500);
  CHECK(stats["executions"].get<int>() > 30'000);
  // About 300 ms optimized (the day counts scan every run in the window); ASan and -O0 make
  // it ~10x. ponytail: trigger-kept daily counters if the 30-day window outgrows this.
#ifdef NDEBUG
  CHECK(ms < 1000);
#else
  CHECK(ms < 8000);
#endif
}

namespace {

// Calls api.webhook and waits for its one reply.
sutra::server::WebhookReply raw_hook(Server& s, std::string_view method, std::string_view target,
                                     std::string_view body = "", json headers = json::object()) {
  auto p = std::make_shared<std::promise<sutra::server::WebhookReply>>();
  auto f = p->get_future();
  s.api.webhook(method, target, headers, body,
                [p](sutra::server::WebhookReply r) { p->set_value(std::move(r)); });
  REQUIRE(f.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
  return f.get();
}

std::pair<unsigned, json> hook(Server& s, std::string_view method, std::string_view target,
                               std::string_view body = "", json headers = json::object()) {
  auto r = raw_hook(s, method, target, body, std::move(headers));
  const auto j = json::parse(r.body, nullptr, false);
  return {r.status, j.is_discarded() ? json(r.body) : j};
}

json webhook_flow(json trigger, std::vector<json> more_nodes = {}, std::vector<json> edges = {}) {
  json nodes = json::array({{{"id", "w"},
                             {"name", "Hook"},
                             {"type", "webhookTrigger"},
                             {"parameters", std::move(trigger)}}});
  for (auto& n : more_nodes) nodes.push_back(std::move(n));
  return {{"version", 1}, {"name", "hook"}, {"nodes", nodes}, {"edges", edges}};
}

}  // namespace

TEST_CASE("api: webhookTrigger routes, response modes and auth", "[api][webhook]") {
  Server s;
  const auto create = [&](const json& def) -> std::string {
    return s.call("POST", "/api/v1/workflows", {{"definition", def}}).second["id"];
  };

  CHECK(hook(s, "POST", "/webhook/nope/x").first == 404);
  CHECK(code(hook(s, "POST", "/webhook/nope/x").second) == "not_found");

  // Two triggers answering the same request: 409 at activation, stays inactive.
  const auto dup =
      create(webhook_flow({{"path", "a/:id"}},
                          {{{"id", "w2"},
                            {"name", "Hook 2"},
                            {"type", "webhookTrigger"},
                            {"parameters", {{"path", "a/:other"}, {"method", {"get", "post"}}}}}}));
  auto [dup_st, dup_body] = s.call("POST", "/api/v1/workflows/" + dup + "/activate");
  CHECK(dup_st == 409);
  CHECK(code(dup_body) == "webhook_conflict");
  CHECK(s.call("GET", "/api/v1/workflows/" + dup).second["active"] == false);
  CHECK(s.call("POST", "/api/v1/workflows/" +
                           create(webhook_flow({{"path", "x"}, {"method", "BREW"}})) + "/activate")
            .first == 400);

  // immediately: 200 {executionId}; the item carries headers, params, query and parsed body.
  const auto id = create(webhook_flow({{"path", "users/:uid"}, {"method", "POST"}}));
  CHECK(hook(s, "POST", "/webhook/" + id + "/users/7").first == 404);  // not active yet
  REQUIRE(s.call("POST", "/api/v1/workflows/" + id + "/activate").first == 200);
  auto [st, body] = hook(s, "POST", "/webhook/" + id + "/users/7?x=1&y=a%20b", R"({"n": 2})",
                         {{"content-type", "application/json"}});
  REQUIRE(st == 200);
  const auto e = s.finished(body["executionId"]);
  CHECK(e["status"] == "SUCCESS");
  CHECK(e["mode"] == "webhook");
  auto [nst, run] =
      s.call("GET", "/api/v1/executions/" + body["executionId"].get<std::string>() + "/nodes/w");
  REQUIRE(nst == 200);
  const auto item = run["output"][0]["json"];
  CHECK(item["params"] == json{{"uid", "7"}});
  CHECK(item["query"] == json{{"x", "1"}, {"y", "a b"}});
  CHECK(item["body"] == json{{"n", 2}});
  CHECK(item["headers"]["content-type"] == "application/json");
  CHECK(hook(s, "GET", "/webhook/" + id + "/users/7").first == 404);  // method not routed
  CHECK(hook(s, "POST", "/webhook/" + id + "/users/7", "{", {{"content-type", "application/json"}})
            .first == 400);
  CHECK(hook(s, "POST", "/webhook/" + id + "/users/7", "a=1&b=2",
             {{"content-type", "application/x-www-form-urlencoded"}})
            .first == 200);

  // responseNode: the respondToWebhook node shapes the reply; HMAC checked first.
  const auto resp = create(webhook_flow({{"path", "r"},
                                         {"responseMode", "responseNode"},
                                         {"hmac", {{"header", "X-Sig"}, {"secret", "k"}}}},
                                        {{{"id", "rr"},
                                          {"name", "Reply"},
                                          {"type", "respondToWebhook"},
                                          {"parameters",
                                           {{"status", 201},
                                            {"headers", {{"X-Done", "yes"}}},
                                            {"respondWith", "json"},
                                            {"body", {{"got", "{{ $json.body.n }}"}}}}}}},
                                        {{{"source", "w"}, {"target", "rr"}}}));
  REQUIRE(s.call("POST", "/api/v1/workflows/" + resp + "/activate").first == 200);
  const std::string payload = R"({"n":5})";
  // HMAC-SHA256("k", payload), from `printf '{"n":5}' | openssl dgst -sha256 -hmac k`.
  const std::string sig = "sha256=" + [&] {
    unsigned char md[32];
    unsigned len = 0;
    HMAC(EVP_sha256(), "k", 1, reinterpret_cast<const unsigned char*>(payload.data()),
         payload.size(), md, &len);
    std::string hex;
    for (unsigned i = 0; i < len; ++i) hex += std::format("{:02x}", md[i]);
    return hex;
  }();
  CHECK(hook(s, "POST", "/webhook/" + resp + "/r", payload, {{"content-type", "application/json"}})
            .first == 401);
  auto [rst, rbody] = hook(s, "POST", "/webhook/" + resp + "/r", payload,
                           {{"content-type", "application/json"}, {"x-sig", sig}});
  CHECK(rst == 201);
  CHECK(rbody == json{{"got", 5}});

  // lastNode: first item of the node that finished last.
  const auto last = create(
      webhook_flow({{"path", "l"},
                    {"method", "GET"},
                    {"responseMode", "lastNode"},
                    {"headerAuth", {{"name", "X-Token"}, {"value", "t0k"}}}},
                   {{{"id", "c"},
                     {"name", "Code"},
                     {"type", "code"},
                     {"parameters", {{"code", "return [{q: $input.first().json.query.a}]"}}}}},
                   {{{"source", "w"}, {"target", "c"}}}));
  REQUIRE(s.call("POST", "/api/v1/workflows/" + last + "/activate").first == 200);
  CHECK(hook(s, "GET", "/webhook/" + last + "/l?a=1", "", {{"x-token", "nope"}}).first == 401);
  auto [lst, lbody] = hook(s, "GET", "/webhook/" + last + "/l?a=hi", "", {{"x-token", "t0k"}});
  CHECK(lst == 200);
  CHECK(lbody == json{{"q", "hi"}});

  // Deactivate drops the route; the test listener answers the saved definition under
  // /webhook-test even while the workflow is inactive.
  REQUIRE(s.call("POST", "/api/v1/workflows/" + last + "/deactivate").first == 200);
  CHECK(hook(s, "GET", "/webhook/" + last + "/l", "", {{"x-token", "t0k"}}).first == 404);
  CHECK(hook(s, "GET", "/webhook-test/" + last + "/l", "", {{"x-token", "t0k"}}).first == 404);
  auto [tst, listen] = s.call("POST", "/api/v1/workflows/" + last + "/webhook-test");
  REQUIRE(tst == 200);
  CHECK(listen["webhooks"][0]["path"] == "/webhook-test/" + last + "/l");
  CHECK(listen["webhooks"][0]["methods"] == json{"GET"});
  auto [t2, tbody] = hook(s, "GET", "/webhook-test/" + last + "/l?a=t", "", {{"x-token", "t0k"}});
  CHECK(t2 == 200);
  CHECK(tbody == json{{"q", "t"}});
  CHECK(s.call("POST", "/api/v1/workflows/" + id + "/webhook-test").first == 200);
  CHECK(s.call("POST", "/api/v1/workflows/" + create(workflow("plain")) + "/webhook-test").first ==
        400);
}

TEST_CASE("api: respondToWebhook answers mid-execution, first one wins", "[api][webhook]") {
  Server s;
  const auto create = [&](const json& def) -> std::string {
    return s.call("POST", "/api/v1/workflows", {{"definition", def}}).second["id"];
  };
  const auto reply = [](std::string id, int status, json more = json::object()) {
    json p = {{"status", status}, {"headers", {{"X-Custom", "c1"}}}};
    p.update(more);
    return json{{"id", id}, {"name", id}, {"type", "respondToWebhook"}, {"parameters", p}};
  };

  // Webhook -> Code -> Respond(201) -> Respond(202, ignored) -> sleep 1 s.
  const auto id = create(
      webhook_flow({{"path", "r"}, {"responseMode", "responseNode"}},
                   {{{"id", "c"},
                     {"name", "Code"},
                     {"type", "code"},
                     {"parameters", {{"code", "return [{v: $input.first().json.body.n * 2}]"}}}},
                    reply("r1", 201),
                    reply("r2", 202, {{"respondWith", "text"}, {"body", "late"}}),
                    {{"id", "z"},
                     {"name", "Sleep"},
                     {"type", "executeCommand"},
                     {"parameters", {{"command", "sleep"}, {"args", {"1"}}}}}},
                   {{{"source", "w"}, {"target", "c"}},
                    {{"source", "c"}, {"target", "r1"}},
                    {{"source", "r1"}, {"target", "r2"}},
                    {{"source", "r2"}, {"target", "z"}}}));
  REQUIRE(s.call("POST", "/api/v1/workflows/" + id + "/activate").first == 200);
  const auto r = raw_hook(s, "POST", "/webhook/" + id + "/r", R"({"n":5})",
                          {{"content-type", "application/json"}});
  CHECK(r.status == 201);
  CHECK(r.headers.at("X-Custom") == "c1");
  CHECK(r.content_type == "application/json");
  CHECK(json::parse(r.body) == json{{"v", 10}});
  // Answered before the 1 s sleep finished: the execution has not ended yet.
  json list;
  for (int i = 0; i < 100 && list["items"].empty(); ++i) {
    if (i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    list = s.call("GET", "/api/v1/executions?workflowId=" + id).second;
  }
  REQUIRE(list["items"].size() == 1);
  CHECK(list["items"][0]["status"] != "SUCCESS");
  CHECK(s.wait_for(list["items"][0]["id"], "SUCCESS")["status"] == "SUCCESS");

  // allItems / text with contentType.
  const auto all = create(webhook_flow({{"path", "a"}, {"responseMode", "responseNode"}},
                                       {reply("r", 200,
                                              {{"respondWith", "text"},
                                               {"body", "hi {{ $json.query.x }}"},
                                               {"contentType", "text/csv"}})},
                                       {{{"source", "w"}, {"target", "r"}}}));
  REQUIRE(s.call("POST", "/api/v1/workflows/" + all + "/activate").first == 200);
  const auto t = raw_hook(s, "POST", "/webhook/" + all + "/a?x=yo");
  CHECK(t.body == "hi yo");
  CHECK(t.content_type == "text/csv");

  // The respond node is never reached: lastNode fallback when the execution ends.
  const auto miss =
      create(webhook_flow({{"path", "m"}, {"responseMode", "responseNode"}},
                          {{{"id", "f"},
                            {"name", "If"},
                            {"type", "if"},
                            {"parameters",
                             {{"conditions",
                               {{{"left", "{{ $json.body.n }}"},
                                 {"operator", "gt"},
                                 {"right", 100},
                                 {"type", "number"}}}}}}},
                           reply("r", 201)},
                          {{{"source", "w"}, {"target", "f"}},
                           {{"source", "f"}, {"sourcePort", "true"}, {"target", "r"}}}));
  REQUIRE(s.call("POST", "/api/v1/workflows/" + miss + "/activate").first == 200);
  auto [mst, mbody] = hook(s, "POST", "/webhook/" + miss + "/m", R"({"n":5})",
                           {{"content-type", "application/json"}});
  CHECK(mst == 200);
  CHECK(mbody["body"] == json{{"n", 5}});
}

// Every route the Api serves is in docs/api/openapi.yaml and vice versa.
TEST_CASE("api: routes match the OpenAPI spec", "[api]") {
  std::ifstream in{fs::path{SUTRA_FIXTURES_DIR} / "../../../docs/api/openapi.yaml"};
  REQUIRE(in);
  std::set<std::string> spec;
  std::string line, path;
  bool in_paths = false;
  while (std::getline(in, line)) {
    if (!line.empty() && line[0] != ' ') in_paths = line == "paths:";
    if (!in_paths) continue;
    if (line.starts_with("  /") && line.ends_with(":")) path = line.substr(2, line.size() - 3);
    for (const std::string m : {"get", "post", "put", "patch", "delete"})
      if (line == "    " + m + ":") {
        std::string up = m;
        std::ranges::transform(up, up.begin(), [](unsigned char c) { return std::toupper(c); });
        spec.insert(up + " " + path);
      }
  }
  const auto list = sutra::server::Api::route_list();
  const std::set<std::string> code{list.begin(), list.end()};
  CHECK(list.size() == code.size());  // no route twice
  CHECK(code == spec);
}

// What kill -9 leaves behind: rows still QUEUED / RUNNING. recover() runs at the next boot.
TEST_CASE("api: boot recovery interrupts orphans and retries with retryOnCrash", "[api]") {
  Server s;
  const auto create = [&](json def) -> std::string {
    return s.call("POST", "/api/v1/workflows", {{"definition", def}}).second["id"];
  };
  auto def =
      workflow("retry", {{"id", "c"},
                         {"name", "Code"},
                         {"type", "code"},
                         {"parameters", {{"code", "return [{got: $input.first().json.x}]"}}}});
  def["retryOnCrash"] = true;
  const auto wa = create(def);
  const auto wb = create(workflow("plain"));
  CHECK(s.call("GET", "/api/v1/workflows/" + wa).second["definition"]["retryOnCrash"] == true);

  const auto trigger = sutra::storage::compress(R"([{"x":7}])");
  s.writer
      .submit([&](sutra::storage::Connection& c) {
        const auto add = [&](const char* id, const std::string& wid, const char* mode,
                             const char* status) {
          c.query(
               "INSERT INTO executions(id, workflow_id, mode, status, started_at, start_node, "
               "trigger_zst) VALUES (?, ?, ?, ?, '2026-01-01T00:00:00.000Z', 't', ?)")
              .bind(id, wid, mode, status, trigger)
              .run();
        };
        add("e1", wa, "webhook", "RUNNING");
        add("e2", wb, "cron", "QUEUED");
        add("e3", wa, "manual", "SUCCESS");
        return 0;
      })
      .get();

  CHECK(s.api.recover() == 2);
  for (const auto* id : {"e1", "e2"}) {
    const auto e = s.call("GET", std::string{"/api/v1/executions/"} + id).second;
    CHECK(e["status"] == "INTERRUPTED");
    CHECK(e["error"].get<std::string>().starts_with(
        "process exited during execution (recovered at "));
    CHECK(e["finishedAt"].is_string());
  }
  CHECK(s.call("GET", "/api/v1/executions/e3").second["status"] == "SUCCESS");

  // wa: a new execution, same mode and trigger items, pointing back at e1.
  json retry;
  for (int i = 0; i < 200 && retry.is_null(); ++i) {
    const auto page = s.call("GET", "/api/v1/executions?workflowId=" + wa).second;  // named:
    for (const auto& e : page["items"])  // gcc 14 ends a range-for temporary before the body
      if (e["retryOf"] == "e1") retry = e;
    if (retry.is_null()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  REQUIRE(retry.is_object());
  CHECK(retry["mode"] == "webhook");
  const std::string rid = retry["id"];
  CHECK(s.wait_for(rid, "SUCCESS")["status"] == "SUCCESS");
  CHECK(s.call("GET", "/api/v1/executions/" + rid + "/nodes/c").second["output"][0]["json"] ==
        json{{"got", 7}});
  // wb has no retryOnCrash: nothing new.
  CHECK(s.call("GET", "/api/v1/executions?workflowId=" + wb).second["items"].size() == 1);
  CHECK(s.api.recover() == 0);  // nothing left over
}

TEST_CASE("api: execution list pages stay fast over 100k rows", "[api][perf]") {
  Server s;
  s.writer
      .submit([](sutra::storage::Connection& c) {
        using namespace std::chrono;
        static constexpr const char* kModes[] = {"cron", "webhook", "manual", "test"};
        const sutra::SysMs t0 = sys_days{2026y / 1 / 1};
        for (int i = 0; i < 100'000; ++i) {  // one run every 4 minutes from Jan 1 to Oct 13
          const auto at = t0 + minutes{4 * i};
          const auto h = std::format("{:012x}", at.time_since_epoch().count());
          c.query("INSERT INTO executions(id, mode, status, started_at) VALUES (?, ?, ?, ?)")
              .bind(std::format("{}-{}-7000-8000-{:012}", h.substr(0, 8), h.substr(8), i),
                    kModes[i % 4], i % 10'000 == 7 ? "FAILED" : "SUCCESS",
                    std::format("{:%FT%TZ}", at))
              .run();
        }
        return 0;
      })
      .get();
  // Worst cases: no match at all (full scan), rare matches, a date window deep in history.
  for (const auto* query :
       {"", "workflowId=missing", "status=FAILED", "status=FAILED&mode=test", "mode=test",
        "mode=cron&from=2026-02-01T00:00:00.000Z&to=2026-02-02T00:00:00.000Z",
        "from=2026-02-01T00:00:00.000Z", "to=2026-02-01T00:00:00.000Z",
        "status=CANCELED&mode=cron"}) {
    // Best of three: a bad plan is slow every time, a busy CI box only sometimes.
    long long ms = 1'000'000;
    unsigned st = 0;
    for (int i = 0; i < 3; ++i) {
      const auto t0 = std::chrono::steady_clock::now();
      st = s.call("GET", std::string{"/api/v1/executions?"} + query).first;
      ms = std::min<long long>(ms, std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - t0)
                                       .count());
    }
    INFO(query << " took " << ms << " ms");
    CHECK(st == 200);
    CHECK(ms < 200);
  }
  CHECK(s.call("GET", "/api/v1/executions?status=FAILED").second["items"].size() == 10);
  // One day is 360 runs, a quarter of them cron; the id range and started_at agree.
  const auto day =
      "/api/v1/executions?limit=200&mode=cron&from=2026-02-01T00:00:00.000Z"
      "&to=2026-02-02T00:00:00.000Z";
  CHECK(s.call("GET", day).second["items"].size() == 90);
  CHECK(s.call("GET", "/api/v1/executions?from=nope").first == 400);
}

TEST_CASE("api: prune deletes by age and count, in small writer ops", "[api][retention]") {
  using namespace std::chrono;
  Server s;
  const sutra::SysMs now = sys_days{2026y / 6 / 30} + 12h;
  // e<i> started i hours before now; e0000 (newest) is still RUNNING, e5999 (oldest) QUEUED.
  constexpr int kRows = 6000;
  const auto blob = sutra::storage::compress(std::string(2000, 'x'));
  s.writer
      .submit([&](sutra::storage::Connection& c) {
        for (int i = 0; i < kRows; ++i) {
          const auto id = std::format("e{:04}", i);
          const char* st = i == 0 ? "RUNNING" : i == kRows - 1 ? "QUEUED" : "SUCCESS";
          c.query("INSERT INTO executions(id, mode, status, started_at) VALUES (?, 'cron', ?, ?)")
              .bind(id, st, std::format("{:%FT%TZ}", now - hours{i}))
              .run();
          c.query(
               "INSERT INTO node_runs(execution_id, node_id, status, output_zst) VALUES (?, "
               "'c', 'SUCCESS', ?)")
              .bind(id, blob)
              .run();
        }
        return 0;
      })
      .get();
  const auto count = [&](const char* sql) {
    auto r = s.db.read();
    auto q = r->query(sql);
    q.step();
    return q.int64(0);
  };

  // Writer latency while a prune runs: a no-op submitted every millisecond.
  std::atomic<bool> pruning = true;
  std::vector<microseconds> lat;
  std::thread probe{[&] {
    while (pruning) {
      const auto t = steady_clock::now();
      s.writer.submit([](sutra::storage::Connection&) { return 0; }).get();
      lat.push_back(duration_cast<microseconds>(steady_clock::now() - t));
      std::this_thread::sleep_for(1ms);
    }
  }};
  // 14 days = 336 h: e0337..e5998 go (5662 rows, 12 ops); the QUEUED e5999 stays.
  const auto pruned = s.api.prune(now, days{14}, 10000);
  pruning = false;
  probe.join();
  CHECK(pruned == kRows - 338);
  CHECK(count("SELECT count(*) FROM executions") == 338);
  CHECK(count("SELECT count(*) FROM executions WHERE status = 'SUCCESS' AND id > 'e0336'") == 0);
  CHECK(count("SELECT count(*) FROM executions WHERE id = 'e0336'") == 1);
  CHECK(count("SELECT count(*) FROM executions WHERE id = 'e5999'") == 1);
  CHECK(count("SELECT count(*) FROM node_runs") == 338);  // cascaded
  // p95, not max: a commit that trips the WAL auto-checkpoint pays an fsync under any write load.
  REQUIRE(lat.size() >= 5);
  std::ranges::sort(lat);
  if (!kTsan) CHECK(lat[lat.size() * 95 / 100] < 20ms);  // TSan slows SQLite ~10x

  // Count: keep the newest 100 (e0000..e0099) plus the QUEUED one.
  CHECK(s.api.prune(now, days{14}, 100) == 237);
  CHECK(count("SELECT count(*) FROM executions") == 101);
  CHECK(count("SELECT count(*) FROM executions WHERE id = 'e0099'") == 1);
  CHECK(count("SELECT count(*) FROM executions WHERE id = 'e0100'") == 0);
  CHECK(s.api.prune(now, days{14}, 100) == 0);
  CHECK(count("PRAGMA freelist_count") == 0);  // incremental_vacuum gave the pages back
}

TEST_CASE("api: saveSuccessfulExecutions drops unattended runs", "[api][retention]") {
  Server s;
  const auto run = [&](const char* save, const char* mode, const char* code) {
    auto def = workflow(
        "w", {{"id", "c"}, {"name", "Code"}, {"type", "code"}, {"parameters", {{"code", code}}}});
    def["saveSuccessfulExecutions"] = save;
    auto wf = sutra::parse_workflow(def.dump());
    sutra::ExecutionRequest req{
        .info = {.id = "", .workflow_id = "", .mode = mode, .workflow_name = ""},
        .start = "t",
        .trigger_items = sutra::Items{sutra::Item{}},
        .pinned = {},
        .respond = {}};
    const auto r = s.executor.run(wf, req, {});
    s.writer.submit([](sutra::storage::Connection&) { return 0; }).get();  // flush
    return s.call("GET", "/api/v1/executions/" + r.id).first;
  };
  const auto ok = "return [{n: 1}]", bad = "throw new Error('x')";
  CHECK(run("all", "cron", ok) == 200);
  CHECK(run("errorsOnly", "cron", ok) == 404);
  CHECK(run("errorsOnly", "webhook", bad) == 200);
  CHECK(run("none", "webhook", bad) == 404);
  CHECK(run("none", "manual", ok) == 200);  // manual runs are always kept
  CHECK(sutra::serialize_workflow(sutra::parse_workflow(workflow("w").dump()))
            .find("saveSuccessful") == std::string::npos);
  auto bogus = workflow("w");
  bogus["saveSuccessfulExecutions"] = "some";
  CHECK_THROWS_AS(sutra::parse_workflow(bogus.dump()), sutra::WorkflowError);
}

TEST_CASE("api: a poll trigger's cursor survives a restart, so nothing fires twice", "[api]") {
  std::string feed;
  std::mutex mu;
  std::atomic<int> hits = 0;
  sutra::test::MockServer srv{[&](const auto&, auto& res) {
    std::lock_guard l{mu};
    res.body() = feed;
    ++hits;
  }};
  const auto set_feed = [&](std::initializer_list<const char*> guids) {
    std::string s = "<rss version=\"2.0\"><channel><title>t</title>";
    for (const auto* g : guids)
      s += std::string{"<item><title>"} + g + "</title><guid>" + g + "</guid></item>";
    std::lock_guard l{mu};
    feed = s + "</channel></rss>";
  };
  const auto polled = [&](int n) {  // waits for the n-th feed request
    for (int i = 0; i < 500 && hits < n; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(hits >= n);
  };
  const auto dir =
      fs::temp_directory_path() / ("sutra-poll-" + std::to_string(std::random_device{}()));
  std::string wid;
  const auto runs = [&](Server& s) {
    return s.call("GET", "/api/v1/executions?workflowId=" + wid).second["items"];
  };

  set_feed({"b", "a"});
  {
    Server s{dir, true};
    const json def = {{"version", 1},
                      {"name", "feed"},
                      {"nodes",
                       {{{"id", "t"},
                         {"name", "Feed"},
                         {"type", "rssTrigger"},
                         {"parameters", {{"url", srv.url("/feed")}, {"pollMinutes", 60}}}},
                        {{"id", "n"}, {"name", "Pass"}, {"type", "noOp"}}}},
                      {"edges", {{{"source", "t"}, {"target", "n"}}}}};
    wid = s.call("POST", "/api/v1/workflows", {{"definition", def}}).second["id"];
    REQUIRE(s.call("POST", "/api/v1/workflows/" + wid + "/activate").first == 200);
    polled(1);  // activation polls at once: only records b, a
  }
  set_feed({"c", "b", "a"});
  {
    Server s{dir, true};
    s.api.load_triggers();  // boot polls at once: c is new
    polled(2);
    json items;
    for (int i = 0; i < 500 && (items = runs(s)).empty(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(items.size() == 1);
    const std::string eid = items[0]["id"];
    s.finished(eid);
    const auto out = s.call("GET", "/api/v1/executions/" + eid + "/nodes/t").second["output"];
    REQUIRE(out.size() == 1);
    CHECK(out[0]["json"]["id"] == "c");
  }
  {
    Server s{dir, false};
    s.api.load_triggers();  // same feed: the stored cursor already has c
    polled(3);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(runs(s).size() == 1);
  }
}

TEST_CASE("api: data tables and rows over REST", "[api][datatable]") {
  Server s;
  const json cols = {{{"name", "guid"}, {"type", "string"}, {"unique", true}},
                     {{"name", "n"}, {"type", "number"}}};
  auto [st, t] = s.call("POST", "/api/v1/data-tables", {{"name", "seen"}, {"columns", cols}});
  REQUIRE(st == 201);
  const std::string id = t["id"];
  CHECK(s.call("POST", "/api/v1/data-tables", {{"name", "seen"}}).first == 409);
  CHECK(s.call("POST", "/api/v1/data-tables", {{"name", "bad/name"}}).second["error"]["code"] ==
        "bad_request");
  CHECK(s.call("GET", "/api/v1/data-tables").second["items"].size() == 1);
  CHECK(s.call("GET", "/api/v1/data-tables/seen").second["id"] == id);
  CHECK(s.call("GET", "/api/v1/data-tables/nope").first == 404);

  auto [rs, rows] = s.call("POST", "/api/v1/data-tables/" + id + "/rows",
                           {{"rows", {{{"guid", "a"}, {"n", "1"}}, {{"guid", "b"}}}}});
  REQUIRE(rs == 201);
  CHECK(rows["items"][0]["n"] == 1);
  CHECK(
      s.call("POST", "/api/v1/data-tables/" + id + "/rows", {{"rows", {{{"guid", "a"}}}}}).first ==
      409);

  auto page = s.call("GET", "/api/v1/data-tables/" + id + "/rows?limit=1").second;
  CHECK(page["items"].size() == 1);
  const std::string next = page["nextCursor"];
  page = s.call("GET", "/api/v1/data-tables/" + id + "/rows?limit=1&cursor=" + next).second;
  CHECK(page["items"][0]["guid"] == "b");

  const auto row = std::to_string(rows["items"][1]["id"].get<std::int64_t>());
  auto [ps, patched] =
      s.call("PATCH", "/api/v1/data-tables/" + id + "/rows/" + row, {{"values", {{"n", 7}}}});
  CHECK(ps == 200);
  CHECK(patched["n"] == 7);
  CHECK(s.call("PATCH", "/api/v1/data-tables/" + id + "/rows/x", {{"values", {}}}).first == 404);
  CHECK(s.call("DELETE", "/api/v1/data-tables/" + id + "/rows/" + row).first == 204);
  CHECK(s.call("DELETE", "/api/v1/data-tables/" + id + "/rows/" + row).first == 404);

  CHECK(s.call("PATCH", "/api/v1/data-tables/" + id, {{"name", "renamed"}}).second["name"] ==
        "renamed");
  CHECK(s.call("DELETE", "/api/v1/data-tables/" + id).first == 204);
  CHECK(s.call("GET", "/api/v1/data-tables/" + id).first == 404);
}

TEST_CASE("api: a workflow dedupes items through a data table", "[api][datatable]") {
  Server s;
  const json cols = {{{"name", "guid"}, {"type", "string"}, {"unique", true}}};
  s.call("POST", "/api/v1/data-tables", {{"name", "seen"}, {"columns", cols}});
  const json def = {
      {"version", 1},
      {"name", "dedupe"},
      {"nodes",
       {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}},
        {{"id", "c"},
         {"name", "Items"},
         {"type", "code"},
         {"parameters", {{"code", "return [{guid: 'a'}, {guid: 'b'}].map(json => ({json}))"}}}},
        {{"id", "x"},
         {"name", "Seen?"},
         {"type", "dataTable"},
         {"parameters",
          {{"table", "seen"},
           {"operation", "exists"},
           {"filterColumn", "guid"},
           {"filterValue", "{{ $json.guid }}"}}}},
        {{"id", "i"},
         {"name", "Remember"},
         {"type", "dataTable"},
         {"parameters",
          {{"table", "seen"},
           {"operation", "insert"},
           {"values", {{"guid", "{{ $json.guid }}"}}}}}}}},
      {"edges",
       {{{"source", "t"}, {"target", "c"}},
        {{"source", "c"}, {"target", "x"}},
        {{"source", "x"}, {"sourcePort", "false"}, {"target", "i"}}}}};
  const std::string wid = s.call("POST", "/api/v1/workflows", {{"definition", def}}).second["id"];
  const auto new_items = [&] {
    const std::string eid =
        s.call("POST", "/api/v1/workflows/" + wid + "/run").second["executionId"];
    const auto e = s.finished(eid);
    REQUIRE(e["status"] == "SUCCESS");
    const auto r = s.call("GET", "/api/v1/executions/" + eid + "/nodes/i");
    return r.first == 200 ? r.second["output"].size() : 0;
  };
  CHECK(new_items() == 2);
  CHECK(new_items() == 0);  // both seen: Remember is skipped
  CHECK(s.call("GET", "/api/v1/data-tables/seen").second["rowCount"] == 2);
}

TEST_CASE("api: a failing workflow sends one alert per throttle window", "[alerts]") {
  sutra::test::MockServer slack{[](const auto&, auto&) {}};
  Server s;
  const json cfg = {{"enabled", true},
                    {"email", ""},
                    {"chatType", "slack"},
                    {"chatUrl", slack.url("/hook")},
                    {"webhookUrl", ""},
                    {"throttleMinutes", 10},
                    {"baseUrl", "http://sutra.test/"}};
  CHECK(s.call("PUT", "/api/v1/settings/alerts", json{{"enabled", true}}).first == 400);
  auto bad = cfg;
  bad["chatUrl"] = "ftp://x";
  CHECK(s.call("PUT", "/api/v1/settings/alerts", bad).first == 400);
  auto [st, saved] = s.call("PUT", "/api/v1/settings/alerts", cfg);
  REQUIRE(st == 200);
  CHECK(saved == cfg);
  CHECK(s.call("GET", "/api/v1/settings/alerts").second == cfg);

  const auto flow = [](bool alerts) {
    return json{{"version", 1},
                {"name", alerts ? "Nightly sync" : "Quiet"},
                {"nodes",
                 {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}},
                  {{"id", "f"}, {"name", "Boom"}, {"type", "stopAndError"}}}},
                {"edges", {{{"source", "t"}, {"target", "f"}}}},
                {"alerts", alerts}};
  };
  std::map<bool, std::string> wid;
  for (const bool on : {true, false}) {
    auto [cst, c] = s.call("POST", "/api/v1/workflows", {{"definition", flow(on)}});
    REQUIRE(cst == 201);
    wid[on] = c["id"];
  }
  std::vector<std::string> ids;
  for (const auto& [on, mode] :
       {std::pair{true, "cron"}, {true, "webhook"}, {true, "manual"}, {false, "cron"}}) {
    sutra::ExecutionRequest req{
        .info = {.id = "", .workflow_id = wid[on], .mode = mode, .workflow_name = ""},
        .start = "t",
        .trigger_items = {},
        .pinned = {},
        .respond = {}};
    REQUIRE(s.queue.submit(sutra::parse_workflow(flow(on).dump()), req));
    ids.push_back(req.info.id);
  }
  for (const auto& id : ids) CHECK(s.finished(id)["status"] == "FAILED");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // the alert thread posts
  const auto seen = slack.seen();
  REQUIRE(seen.size() == 1);
  const auto text = json::parse(seen[0].body())["text"].get<std::string>();
  CHECK(text.contains("\"Nightly sync\" failed at node \"Boom\""));
  CHECK((text.contains("/executions/" + ids[0]) || text.contains("/executions/" + ids[1])));
  CHECK(!text.contains("sutra.test//"));

  auto [tst, tr] = s.call("POST", "/api/v1/settings/alerts/test");
  CHECK(tst == 200);
  CHECK(tr["ok"] == true);
  CHECK(slack.seen().size() == 2);
}

TEST_CASE("api: version history lists, reads, restores and prunes", "[api][versions]") {
  Server s;
  auto [st, wf] = s.call("POST", "/api/v1/workflows", {{"definition", workflow("v1")}});
  REQUIRE(st == 201);
  const std::string id = wf["id"];
  const auto url = "/api/v1/workflows/" + id;
  const auto save = [&](std::int64_t v, std::string name) {
    REQUIRE(s.call("PUT", url, {{"version", v}, {"definition", workflow(std::move(name))}}).first ==
            200);
  };
  save(1, "v2");

  // v2 is run, so it outlives pruning.
  const std::string eid = s.call("POST", url + "/run").second["executionId"];
  const auto e = s.finished(eid);
  CHECK(e["workflowVersion"] == 2);

  auto [list_st, list] = s.call("GET", url + "/versions");
  REQUIRE(list_st == 200);
  REQUIRE(list["items"].size() == 2);
  CHECK(list["items"][0]["version"] == 2);
  CHECK(list["items"][0]["nodeCount"] == 2);
  CHECK(list["items"][1]["version"] == 1);
  CHECK(list["items"][1]["note"].is_null());

  auto [one_st, one] = s.call("GET", url + "/versions/1");
  REQUIRE(one_st == 200);
  CHECK(one["definition"]["name"] == "v1");
  CHECK(s.call("GET", url + "/versions/9").first == 404);
  CHECK(s.call("GET", url + "/versions/x").first == 404);
  CHECK(s.call("GET", "/api/v1/workflows/missing/versions").first == 404);

  // Restore saves v1's definition as v3; v1 and v2 stay.
  auto [res_st, res] = s.call("POST", url + "/versions/1/restore");
  REQUIRE(res_st == 200);
  CHECK(res["version"] == 3);
  CHECK(res["definition"]["name"] == "v1");
  list = s.call("GET", url + "/versions").second;
  REQUIRE(list["items"].size() == 3);
  CHECK(list["items"][0]["note"] == "restored from v1");

  // Past the default 50, old versions go unless an execution ran them.
  for (std::int64_t v = 3; v < 60; ++v) save(v, "v" + std::to_string(v + 1));
  list = s.call("GET", url + "/versions").second;
  std::set<std::int64_t> kept;
  for (const auto& it : list["items"]) kept.insert(it["version"].get<std::int64_t>());
  CHECK(kept.size() == 51);
  CHECK(kept.contains(2));
  CHECK_FALSE(kept.contains(1));
  CHECK_FALSE(kept.contains(10));
  CHECK(kept.contains(11));
  CHECK(*kept.rbegin() == 60);
  CHECK(s.call("GET", url + "/versions/2").second["definition"]["name"] == "v2");
}

TEST_CASE("api: a workflow saved before version history keeps its old version", "[api][versions]") {
  Server s;
  const std::string id =
      s.call("POST", "/api/v1/workflows", {{"definition", workflow("old")}}).second["id"];
  const auto url = "/api/v1/workflows/" + id;
  s.writer
      .submit([&](sutra::storage::Connection& c) {
        c.query("DELETE FROM workflow_versions WHERE workflow_id = ?").bind(id).run();
        return 0;
      })
      .get();
  auto list = s.call("GET", url + "/versions").second;
  REQUIRE(list["items"].size() == 1);  // the current one, from the workflows row
  CHECK(s.call("GET", url + "/versions/1").second["definition"]["name"] == "old");

  REQUIRE(s.call("PUT", url, {{"version", 1}, {"definition", workflow("new")}}).first == 200);
  list = s.call("GET", url + "/versions").second;
  REQUIRE(list["items"].size() == 2);
  CHECK(s.call("GET", url + "/versions/1").second["definition"]["name"] == "old");
}

TEST_CASE("api: the assistant uses its settings and answers or proposes", "[api][assistant]") {
  Server s;
  auto [st, cfg] = s.call("GET", "/api/v1/settings/assistant");
  CHECK(cfg == json{{"credentialId", ""}, {"model", ""}, {"baseUrl", ""}});
  const json ask = {{"definition", json::object()},
                    {"messages", {{{"role", "user"}, {"content", "hi"}}}}};
  CHECK(code(s.call("POST", "/api/v1/assistant", ask).second) == "assistant_not_configured");

  std::atomic<int> calls{0};
  std::atomic<bool> bad{false};
  sutra::test::MockServer ollama{[&](const auto&, auto& res) {
    ++calls;
    const json def = {{"name", "x"},
                      {"nodes", {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}}}},
                      {"edges", {{{"source", "t"}, {"target", "gone"}}}}};
    res.body() =
        (bad ? json{{"message",
                     {{"role", "assistant"},
                      {"content", ""},
                      {"tool_calls",
                       {{{"function",
                          {{"name", "propose_workflow"},
                           {"arguments", {{"summary", "s"}, {"definition", def}}}}}}}}}}}
             : json{{"message", {{"role", "assistant"}, {"content", "What should it do?"}}}})
            .dump();
  }};
  std::tie(st, cfg) = s.call("PUT", "/api/v1/settings/assistant",
                             {{"credentialId", ""}, {"model", "llama"}, {"baseUrl", ollama.url()}});
  REQUIRE(st == 200);
  CHECK(cfg["model"] == "llama");

  auto [st2, out] = s.call("POST", "/api/v1/assistant", ask);
  CHECK(st2 == 200);
  CHECK(out["reply"] == "What should it do?");
  CHECK(out["proposal"].is_null());
  CHECK(json::parse(ollama.seen().at(0).body())["model"] == "llama");

  bad = true;
  auto [st3, err] = s.call("POST", "/api/v1/assistant", ask);
  CHECK(st3 == 422);
  CHECK(code(err) == "invalid_proposal");
  CHECK(calls == 4);
  CHECK(code(s.call("POST", "/api/v1/assistant",
                    {{"credentialId", "nope"}, {"messages", ask["messages"]}})
                 .second) == "vault_unavailable");  // no vault in this fixture
}

TEST_CASE("api: formTrigger page, validation, files, honeypot, auth and rate limit",
          "[api][form]") {
  Server s;
  const json fields =
      json::array({{{"label", "Name"}, {"required", true}, {"placeholder", "Ada <L>"}},
                   {{"label", "Email"}, {"type", "email"}, {"required", true}},
                   {{"label", "Age"}, {"name", "age"}, {"type", "number"}},
                   {{"label", "Topic"}, {"type", "select"}, {"options", {"sales", "support"}}},
                   {{"label", "Agree"}, {"type", "checkbox"}, {"required", true}},
                   {{"label", "When"}, {"type", "date"}},
                   {{"label", "CV"}, {"type", "file"}}});
  const auto form_flow = [&](json params) {
    params["fields"] = fields;
    return json{{"version", 1},
                {"name", "form"},
                {"nodes",
                 {{{"id", "f"},
                   {"name", "Form"},
                   {"type", "formTrigger"},
                   {"parameters", std::move(params)}}}},
                {"edges", json::array()}};
  };
  const auto activate = [&](const json& def) {
    const std::string id = s.call("POST", "/api/v1/workflows", {{"definition", def}}).second["id"];
    return std::pair{id, s.call("POST", "/api/v1/workflows/" + id + "/activate").first};
  };
  // POST from `ip`; the reply's status, headers and body.
  const auto send = [&](const std::string& target, std::string_view body, json headers,
                        std::string_view ip = "10.0.0.1", std::string_view method = "POST") {
    auto p = std::make_shared<std::promise<sutra::server::WebhookReply>>();
    auto f = p->get_future();
    s.api.webhook(
        method, target, headers, body,
        [p](sutra::server::WebhookReply r) { p->set_value(std::move(r)); }, ip);
    REQUIRE(f.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    return f.get();
  };
  const json urlenc = {{"content-type", "application/x-www-form-urlencoded"}};
  const auto runs = [&](const std::string& id, std::size_t want = 0) {
    json items;
    for (int i = 0; i < 250; ++i) {  // the writer commits the run's row in its next batch
      items = s.call("GET", "/api/v1/executions?workflowId=" + id).second["items"];
      if (items.size() >= want) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return items;
  };

  // A select without options does not activate.
  auto bad = form_flow({{"path", "x"}});
  bad["nodes"][0]["parameters"]["fields"][3].erase("options");
  CHECK(activate(bad).second == 400);

  const auto [id, st] = activate(form_flow({{"path", "contact"},
                                            {"title", "Contact"},
                                            {"responseMode", "lastNode"},
                                            {"maxFileSizeMb", 0.0001},
                                            {"responseMessage", "Got it"}}));
  REQUIRE(st == 200);
  const auto url = "/form/" + id + "/contact";
  CHECK(send("/form/" + id + "/nope", "", {}, "", "GET").status == 404);
  CHECK(send("/webhook/" + id + "/contact", "", {}, "", "GET").status == 404);

  const auto page = send(url, "", {}, "", "GET");
  CHECK(page.status == 200);
  CHECK(page.content_type.starts_with("text/html"));
  CHECK(page.body.find("<h1>Contact</h1>") != std::string::npos);
  CHECK(page.body.find("enctype=\"multipart/form-data\"") != std::string::npos);
  CHECK(page.body.find("placeholder=\"Ada &lt;L&gt;\"") != std::string::npos);
  CHECK(page.body.find("name=website") != std::string::npos);
  CHECK(page.body.find("<script") == std::string::npos);

  // Required fields and formats come back as messages; typed values are kept.
  auto r = send(url, "f0=&f1=nope&f2=x&f3=other&f5=2026-13", urlenc);
  CHECK(r.status == 400);
  CHECK(r.body.find("This field is required.") != std::string::npos);
  CHECK(r.body.find("Enter an email address.") != std::string::npos);
  CHECK(r.body.find("Enter a number.") != std::string::npos);
  CHECK(r.body.find("Choose one of the options.") != std::string::npos);
  CHECK(r.body.find("This box must be ticked.") != std::string::npos);
  CHECK(r.body.find("Enter a date (YYYY-MM-DD).") != std::string::npos);
  CHECK(r.body.find("value=\"nope\"") != std::string::npos);
  CHECK(runs(id).empty());

  // Multipart with a file: one item, the file as base64; lastNode answers after the run.
  const auto part = [](const std::string& name, const std::string& value,
                       const std::string& file = "") {
    return "--XyZ\r\nContent-Disposition: form-data; name=\"" + name + "\"" +
           (file.empty() ? "" : "; filename=\"" + file + "\"\r\nContent-Type: text/plain") +
           "\r\n\r\n" + value + "\r\n";
  };
  const json mp = {{"content-type", "multipart/form-data; boundary=XyZ"}};
  const auto body = part("f0", "Ada") + part("f1", "ada@example.com") + part("f2", "36") +
                    part("f3", "support") + part("f4", "on") + part("f5", "2026-12-18") +
                    part("f6", "hello", "cv.txt") + part("website", "") + "--XyZ--\r\n";
  r = send(url, body, mp);
  CHECK(r.status == 200);
  CHECK(r.body.find("Got it") != std::string::npos);
  REQUIRE(runs(id, 1).size() == 1);
  const auto eid = runs(id)[0]["id"].get<std::string>();
  CHECK(s.finished(eid)["status"] == "SUCCESS");
  const auto item = s.call("GET", "/api/v1/executions/" + eid + "/nodes/f").second["output"][0];
  CHECK(item["json"]["Name"] == "Ada");
  CHECK(item["json"]["Email"] == "ada@example.com");
  CHECK(item["json"]["age"] == 36);
  CHECK(item["json"]["Topic"] == "support");
  CHECK(item["json"]["Agree"] == true);
  CHECK(item["json"]["When"] == "2026-12-18");
  CHECK(
      item["json"]["CV"] ==
      json{{"fileName", "cv.txt"}, {"mimeType", "text/plain"}, {"size", 5}, {"data", "aGVsbG8="}});

  // Over the file limit (0.0001 MB, about 104 bytes): back with a message, nothing runs.
  auto big = body;
  big.replace(big.find("hello"), 5, std::string(200, 'x'));
  r = send(url, big, mp);
  CHECK(r.status == 400);
  CHECK(r.body.find("larger than") != std::string::npos);
  // The honeypot filled in: looks accepted, nothing runs.
  auto bot = body;
  bot.replace(bot.find("name=\"website\"\r\n\r\n") + 18, 0, "http://spam");
  r = send(url, bot, mp);
  CHECK(r.status == 200);
  CHECK(runs(id).size() == 1);
  CHECK(send(url, "--XyZ\r\nbroken", mp).status == 400);

  // Ten posts a minute per IP; another address still gets through.
  for (int i = 0; i < 5; ++i) send(url, "", urlenc);  // 5 so far from 10.0.0.1, plus these
  r = send(url, "", urlenc);
  CHECK(r.status == 429);
  CHECK(r.headers["retry-after"] == "60");
  CHECK(send(url, "", urlenc, "10.0.0.2").status == 400);

  // Basic auth and the redirect; the test listener serves /form-test.
  const auto [aid, ast] = activate(form_flow({{"path", "a"},
                                              {"basicAuth", {{"user", "u"}, {"password", "p"}}},
                                              {"respondWith", "redirect"},
                                              {"redirectUrl", "https://example.com/thanks"}}));
  REQUIRE(ast == 200);
  r = send("/form/" + aid + "/a", "", {}, "", "GET");
  CHECK(r.status == 401);
  CHECK(r.headers["www-authenticate"].starts_with("Basic"));
  CHECK(send("/form/" + aid + "/a", "", {{"authorization", "Basic dTp4"}}, "", "GET").status ==
        401);
  const json auth = {{"authorization", "Basic dTpw"}};  // u:p
  CHECK(send("/form/" + aid + "/a", "", auth, "", "GET").status == 200);
  json post = auth;
  post["content-type"] = "application/x-www-form-urlencoded";
  r = send("/form/" + aid + "/a", "f0=Ada&f1=a@b.co&f4=on", post, "10.0.0.3");
  CHECK(r.status == 303);
  CHECK(r.headers["location"] == "https://example.com/thanks");
  CHECK(activate(form_flow({{"path", "b"}, {"respondWith", "redirect"}})).second == 400);

  auto [lst, listen] = s.call("POST", "/api/v1/workflows/" + aid + "/webhook-test");
  REQUIRE(lst == 200);
  CHECK(listen["webhooks"][0]["path"] == "/form-test/" + aid + "/a");
  CHECK(send("/form-test/" + aid + "/a", "", auth, "", "GET").body.find("Test form") !=
        std::string::npos);
}

TEST_CASE("api: chatTrigger page, widget, replies, auth and rate limit", "[api][chat]") {
  Server s;
  // chatTrigger -> `then` (a respondToChat, or a noOp so the last node answers).
  const auto chat_flow = [](json params, json then) {
    then["id"] = "r";
    then["name"] = "Reply";
    return json{{"version", 1},
                {"name", "chat"},
                {"nodes",
                 {{{"id", "c"},
                   {"name", "Chat"},
                   {"type", "chatTrigger"},
                   {"parameters", std::move(params)}},
                  std::move(then)}},
                {"edges", {{{"source", "c"}, {"target", "r"}}}}};
  };
  const json respond = {{"type", "respondToChat"},
                        {"parameters",
                         {{"message",
                           "you said {{ $json.message }} "
                           "({{ $json.sessionId }})"}}}};
  const auto activate = [&](const json& def) {
    const auto [cst, created] = s.call("POST", "/api/v1/workflows", {{"definition", def}});
    if (cst != 201) return std::pair{std::string{}, cst};
    const std::string id = created["id"];
    return std::pair{id, s.call("POST", "/api/v1/workflows/" + id + "/activate").first};
  };
  const auto send = [&](const std::string& target, std::string_view body, json headers = {},
                        std::string_view ip = "10.0.0.1", std::string_view method = "POST") {
    auto p = std::make_shared<std::promise<sutra::server::WebhookReply>>();
    auto f = p->get_future();
    s.api.webhook(
        method, target, headers.is_null() ? json::object() : headers, body,
        [p](sutra::server::WebhookReply r) { p->set_value(std::move(r)); }, ip);
    REQUIRE(f.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    return f.get();
  };
  const auto msg = [](std::string_view text) {
    return json{{"sessionId", "s1"}, {"message", text}}.dump();
  };

  CHECK(activate(chat_flow({{"path", "x"}, {"allowedOrigins", "https://a.example;evil"}}, respond))
            .second == 400);
  CHECK(activate(chat_flow({{"path", "x"}, {"allowedOrigins", "a.example"}}, respond)).second ==
        400);

  const auto [id, st] = activate(chat_flow({{"path", "help"},
                                            {"title", "Help"},
                                            {"welcomeMessage", "Hi <there>"},
                                            {"allowedOrigins", "https://shop.example"}},
                                           respond));
  REQUIRE(st == 200);
  const auto url = "/chat/" + id + "/help";
  CHECK(send("/form/" + id + "/help", "", {}, "", "GET").status == 404);
  CHECK(send("/webhook/" + id + "/help", msg("hi")).status == 404);

  auto r = send(url, "", {}, "", "GET");
  CHECK(r.status == 200);
  CHECK(r.content_type.starts_with("text/html"));
  CHECK(r.body.find("<h1>Help</h1>") != std::string::npos);
  CHECK(r.body.find("data-welcome=\"Hi &lt;there&gt;\"") != std::string::npos);
  CHECK(r.body.find("<script>") != std::string::npos);
  CHECK(r.headers["content-security-policy"].ends_with(
      "frame-ancestors 'self' https://shop.example"));
  r = send(url + "?widget", "", {}, "", "GET");
  CHECK(r.status == 200);
  CHECK(r.content_type.starts_with("text/javascript"));
  CHECK(r.body.find("iframe") != std::string::npos);

  r = send(url, msg("hi"));
  CHECK(r.status == 200);
  CHECK(json::parse(r.body) == json{{"reply", "you said hi (s1)"}});
  CHECK(send(url, "not json").status == 400);
  CHECK(send(url, json{{"message", "hi"}}.dump()).status == 400);
  CHECK(send(url, msg("  ")).status == 400);

  // No respondToChat: the last node's message answers.
  const auto [nid, nst] = activate(chat_flow({{"path", "echo"}}, {{"type", "noOp"}}));
  REQUIRE(nst == 200);
  r = send("/chat/" + nid + "/echo", msg("ping"));
  CHECK(r.status == 200);
  CHECK(json::parse(r.body) == json{{"reply", "ping"}});

  // Thirty messages a minute per IP (5 sent so far from 10.0.0.1); another address gets through.
  for (int i = 0; i < 25; ++i) send(url, "x");
  r = send(url, msg("hi"));
  CHECK(r.status == 429);
  CHECK(r.headers["retry-after"] == "60");
  CHECK(send(url, msg("hi"), {}, "10.0.0.2").status == 200);

  // Basic auth guards the page and messages, not the public widget script; the test listener
  // serves /chat-test.
  const auto [aid, ast] = activate(
      chat_flow({{"path", "a"}, {"basicAuth", {{"user", "u"}, {"password", "p"}}}}, respond));
  REQUIRE(ast == 200);
  CHECK(send("/chat/" + aid + "/a", "", {}, "", "GET").status == 401);
  CHECK(send("/chat/" + aid + "/a", msg("hi"), {}, "10.0.0.3").status == 401);
  CHECK(send("/chat/" + aid + "/a?widget", "", {}, "", "GET").status == 200);
  const json auth = {{"authorization", "Basic dTpw"}};  // u:p
  CHECK(send("/chat/" + aid + "/a", "", auth, "", "GET").status == 200);
  auto [lst, listen] = s.call("POST", "/api/v1/workflows/" + aid + "/webhook-test");
  REQUIRE(lst == 200);
  CHECK(listen["webhooks"][0]["path"] == "/chat-test/" + aid + "/a");
  r = send("/chat-test/" + aid + "/a", "", auth, "", "GET");
  CHECK(r.body.find("Test chat") != std::string::npos);
  r = send("/chat-test/" + aid + "/a", msg("t"), auth, "10.0.0.3");
  CHECK(json::parse(r.body) == json{{"reply", "you said t (s1)"}});
}

TEST_CASE("api: MCP server lists exposed workflows as tools and runs them", "[api][mcp]") {
  Server s;
  const auto rpc = [&](json body, std::string token, json headers = json::object(),
                       std::string_view method = "POST") {
    if (!token.empty()) headers["authorization"] = "Bearer " + token;
    auto p = std::make_shared<std::promise<sutra::server::WebhookReply>>();
    auto f = p->get_future();
    s.api.webhook(method, "/mcp", headers, body.is_string() ? body.get<std::string>() : body.dump(),
                  [p](sutra::server::WebhookReply r) { p->set_value(std::move(r)); });
    REQUIRE(f.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    return f.get();
  };
  const auto call = [](int id, std::string method, json params = json::object()) {
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
  };
  // An executeWorkflowTrigger -> `code`, exposed or not.
  const auto flow = [](std::string name, json trigger, std::string code) {
    return json{
        {"version", 1},
        {"name", std::move(name)},
        {"nodes",
         {{{"id", "t"},
           {"name", "Start"},
           {"type", "executeWorkflowTrigger"},
           {"parameters", std::move(trigger)}},
          {{"id", "c"}, {"name", "Code"}, {"type", "code"}, {"parameters", {{"code", code}}}}}},
        {"edges", {{{"source", "t"}, {"target", "c"}}}}};
  };
  const json schema = {{"type", "object"}, {"properties", {{"a", {{"type", "number"}}}}}};
  REQUIRE(s.call("POST", "/api/v1/workflows",
                 {{"definition", flow("Add one!",
                                      {{"exposeViaMcp", true},
                                       {"description", "Adds one to a."},
                                       {"inputSchema", schema}},
                                      "return [{sum: $input.first().json.a + 1}]")}})
              .first == 201);
  REQUIRE(s.call("POST", "/api/v1/workflows",
                 {{"definition", flow("Hidden", json::object(), "return [{n: 1}]")}})
              .first == 201);
  REQUIRE(
      s.call("POST", "/api/v1/workflows",
             {{"definition", flow("Boom", {{"exposeViaMcp", true}}, "throw new Error('nope')")}})
          .first == 201);

  // Tokens: made and revoked in Settings, shown once.
  auto [st, made] = s.call("POST", "/api/v1/settings/mcp/tokens", {{"name", "Claude Code"}});
  REQUIRE(st == 201);
  const std::string token = made["token"];
  CHECK(token.starts_with("sutra_"));
  auto [gst, cfg] = s.call("GET", "/api/v1/settings/mcp");
  CHECK(cfg["readTools"] == false);
  REQUIRE(cfg["tokens"].size() == 1);
  CHECK(cfg["tokens"][0]["name"] == "Claude Code");
  CHECK(!cfg["tokens"][0].contains("token"));
  CHECK(s.call("POST", "/api/v1/settings/mcp/tokens", {{"name", ""}}).first == 400);

  // Auth: an MCP token only; a foreign Origin is refused even with one.
  auto r = rpc(call(1, "initialize", {{"protocolVersion", "2025-06-18"}}), "");
  CHECK(r.status == 401);
  CHECK(r.headers["www-authenticate"] == "Bearer");
  CHECK(rpc(call(1, "ping"), "sutra_nope").status == 401);
  CHECK(rpc(call(1, "ping"), token, {{"origin", "https://evil.example"}, {"host", "sutra.test"}})
            .status == 403);
  CHECK(rpc(call(1, "ping"), token, {{"origin", "http://sutra.test"}, {"host", "sutra.test"}})
            .status == 200);
  CHECK(rpc(json(""), token, json::object(), "GET").status == 405);

  r = rpc(call(1, "initialize", {{"protocolVersion", "2025-06-18"}}), token);
  REQUIRE(r.status == 200);
  auto j = json::parse(r.body);
  CHECK(j["id"] == 1);
  CHECK(j["result"]["protocolVersion"] == "2025-06-18");
  CHECK(j["result"]["serverInfo"]["name"] == "sutra");
  CHECK(j["result"]["capabilities"].contains("tools"));
  CHECK(json::parse(rpc(call(1, "initialize", {{"protocolVersion", "1999-01-01"}}), token)
                        .body)["result"]["protocolVersion"] == "2025-11-25");
  r = rpc(json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, token);
  CHECK(r.status == 202);
  CHECK(r.body.empty());
  CHECK(json::parse(rpc(json("{"), token).body)["error"]["code"] == -32700);
  CHECK(json::parse(rpc(call(2, "resources/list"), token).body)["error"]["code"] == -32601);

  j = json::parse(rpc(call(3, "tools/list"), token).body)["result"]["tools"];
  REQUIRE(j.size() == 2);
  CHECK(j[0]["name"] == "Add_one_");
  CHECK(j[0]["description"] == "Adds one to a.");
  CHECK(j[0]["inputSchema"] == schema);
  CHECK(j[1]["name"] == "Boom");
  CHECK(j[1]["description"] == "Runs the sutra workflow \"Boom\".");

  j = json::parse(
      rpc(call(4, "tools/call", {{"name", "Add_one_"}, {"arguments", {{"a", 41}}}}), token).body);
  CHECK(j["id"] == 4);
  CHECK(j["result"]["isError"] == false);
  CHECK(json::parse(j["result"]["content"][0]["text"].get<std::string>()) ==
        json::array({{{"sum", 42}}}));
  j = json::parse(rpc(call(5, "tools/call", {{"name", "Boom"}}), token).body);
  CHECK(j["result"]["isError"] == true);
  CHECK(j["result"]["content"][0]["text"].get<std::string>().find("nope") != std::string::npos);
  CHECK(
      json::parse(rpc(call(6, "tools/call", {{"name", "Hidden"}}), token).body)["error"]["code"] ==
      -32602);

  // Read-only tools: off until Settings turns them on.
  CHECK(json::parse(rpc(call(7, "tools/call", {{"name", "list_workflows"}}), token).body)
            .contains("error"));
  CHECK(s.call("PUT", "/api/v1/settings/mcp", {{"readTools", true}}).second["readTools"] == true);
  CHECK(json::parse(rpc(call(8, "tools/list"), token).body)["result"]["tools"].size() == 4);
  j = json::parse(rpc(call(9, "tools/call", {{"name", "list_workflows"}}), token).body);
  CHECK(j["result"]["isError"] == false);
  CHECK(json::parse(j["result"]["content"][0]["text"].get<std::string>())["items"].size() == 3);
  j = json::parse(
      rpc(call(10, "tools/call", {{"name", "get_execution"}, {"arguments", {{"id", "nope"}}}}),
          token)
          .body);
  CHECK(j["result"]["isError"] == true);

  // Revoked: the next request fails.
  CHECK(s.call("DELETE", "/api/v1/settings/mcp/tokens/" + cfg["tokens"][0]["id"].get<std::string>())
            .first == 204);
  CHECK(rpc(call(11, "ping"), token).status == 401);
  CHECK(s.call("DELETE", "/api/v1/settings/mcp/tokens/nope").first == 404);
}
