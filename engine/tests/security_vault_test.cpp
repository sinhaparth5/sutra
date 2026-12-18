#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <thread>

#include <openssl/hmac.h>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <nlohmann/json.hpp>

#include "core/node_types.hpp"
#include "core/queue.hpp"
#include "core/workflow.hpp"
#include "mock_server.hpp"
#include "security/backup.hpp"
#include "security/vault.hpp"
#include "server/api.hpp"
#include "storage/codec.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;
namespace asio = boost::asio;
namespace http = boost::beast::http;
using tcp = asio::ip::tcp;

namespace {

constexpr std::string_view kSecret = "s3cr3t-T0KEN-xyz";

sutra::security::MasterKey test_key(unsigned char fill = 7) {
  std::array<unsigned char, 32> k{};
  k.fill(fill);
  return sutra::security::MasterKey{k};
}

// Answers one request: {"ok": Authorization == "Bearer <kSecret>"}. Never echoes the header.
struct AuthServer {
  asio::io_context io;
  tcp::acceptor acceptor{io, {asio::ip::make_address("127.0.0.1"), 0}};
  std::jthread t{[this] {
    tcp::socket s{io};
    boost::system::error_code ec;
    acceptor.accept(s, ec);
    if (ec) return;
    boost::beast::flat_buffer buf;
    http::request<http::string_body> req;
    http::read(s, buf, req, ec);
    http::response<http::string_body> res{http::status::ok, req.version()};
    res.set(http::field::content_type, "application/json");
    res.body() =
        json{{"ok", req[http::field::authorization] == "Bearer " + std::string{kSecret}}}.dump();
    res.keep_alive(false);
    res.prepare_payload();
    http::write(s, res, ec);
  }};
  std::string url() const {
    return "http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + "/check";
  }
};

struct Vault {
  fs::path dir =
      fs::temp_directory_path() / ("sutra-vault-" + std::to_string(std::random_device{}()));
  sutra::security::MasterKey key = test_key();
  sutra::storage::Database db{dir};
  sutra::storage::Writer writer{db.writer()};
  sutra::WorkerPool pool{2};
  sutra::Executor executor{pool, sutra::builtin_registry(), &writer};
  sutra::ExecutionQueue queue{executor, &writer, {}};
  sutra::security::OAuth2 oauth{db, writer, key};
  sutra::server::Api api{db, writer, queue, nullptr, &key, &oauth};
  std::string seen;  // every response body, to scan for secrets

  Vault() {
    executor.credentials = [this](const std::string& id, std::string_view) {
      auto r = db.read();
      return sutra::security::load_credential(*r, key, id);
    };
  }
  ~Vault() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }

  std::pair<unsigned, json> call(std::string_view method, const std::string& path,
                                 const json& body = nullptr) {
    auto r = api.handle(method, "/api/v1" + path, body.is_null() ? "" : body.dump());
    seen += r.body;
    return {r.status, r.body.empty() ? json() : json::parse(r.body)};
  }

  json finished(const std::string& id) {
    for (int i = 0; i < 500; ++i) {
      auto [st, e] = call("GET", "/executions/" + id);
      if (st == 200 && e["status"] != "RUNNING" && e["status"] != "QUEUED") return e;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    FAIL("execution " << id << " did not finish");
    return {};
  }

  // Every node run's input and output, decompressed, straight from the table.
  std::string node_runs() {
    std::string all;
    auto r = db.read();
    auto s = r->query("SELECT input_zst, output_zst FROM node_runs");
    while (s.step())
      for (int c : {0, 1})
        if (!s.blob(c).empty()) all += sutra::storage::decompress(s.blob(c));
    return all;
  }
};

}  // namespace

TEST_CASE("vault: a flipped byte, swapped row or other key fails authentication", "[security]") {
  using namespace sutra::security;
  const auto key = test_key();
  const auto aad = credential_aad("id-1", "bearerToken");
  const auto sealed = seal(key, aad, R"({"token":"x"})");
  CHECK(unseal(key, aad, sealed) == R"({"token":"x"})");
  CHECK(seal(key, aad, "same").iv != seal(key, aad, "same").iv);  // fresh IV per write

  auto tampered = sealed;
  tampered.ciphertext[0] ^= 1;
  CHECK_THROWS_AS(unseal(key, aad, tampered), DecryptError);
  tampered = sealed;
  tampered.tag[15] ^= 1;
  CHECK_THROWS_AS(unseal(key, aad, tampered), DecryptError);
  CHECK_THROWS_AS(unseal(key, credential_aad("id-2", "bearerToken"), sealed), DecryptError);
  CHECK_THROWS_AS(unseal(test_key(8), aad, sealed), DecryptError);

  // Same through the table: the test route reports it instead of returning anything.
  Vault v;
  const std::string id =
      v.call("POST", "/credentials",
             {{"name", "gh"}, {"type", "githubToken"}, {"data", {{"token", std::string{kSecret}}}}})
          .second["id"];
  v.writer
      .submit([&](sutra::storage::Connection& c) {
        c.query("UPDATE credentials SET ciphertext = ? WHERE id = ?")
            .bind(std::span<const unsigned char>{tampered.ciphertext}, id)
            .run();
        return 0u;
      })
      .get();
  const auto [st, t] = v.call("POST", "/credentials/" + id + "/test");
  CHECK(st == 200);
  CHECK(t["ok"] == false);
  CHECK_THAT(t["message"].get<std::string>(), ContainsSubstring("authentication"));
}

TEST_CASE("vault: credentials API masks secrets; HttpRequest authenticates with one",
          "[security]") {
  Vault v;
  auto [st, c] = v.call(
      "POST", "/credentials",
      {{"name", "api"}, {"type", "bearerToken"}, {"data", {{"token", std::string{kSecret}}}}});
  REQUIRE(st == 201);
  const std::string id = c["id"];
  CHECK(c["data"]["token"] == "••••");

  CHECK(v.call("POST", "/credentials", {{"name", "x"}, {"type", "nope"}}).first == 400);
  CHECK(v.call("POST", "/credentials",
               {{"name", "x"}, {"type", "bearerToken"}, {"data", {{"pwd", "a"}}}})
            .first == 400);
  CHECK(v.call("GET", "/credentials").second.size() == 1);
  CHECK(v.call("GET", "/credentials/" + id).second["name"] == "api");
  // Rename, sending the mask back: the token is kept.
  CHECK(v.call("PUT", "/credentials/" + id, {{"name", "api2"}, {"data", {{"token", "••••"}}}})
            .second["name"] == "api2");
  CHECK(v.call("PUT", "/credentials/" + id, {{"type", "httpBasic"}}).first == 400);
  CHECK(v.call("POST", "/credentials/" + id + "/test").second["ok"] == true);

  AuthServer srv;
  const json def{
      {"version", 1},
      {"name", "cred"},
      {"nodes",
       {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}},
        {{"id", "h"},
         {"name", "Call"},
         {"type", "httpRequest"},
         {"parameters",
          {{"url", srv.url()}, {"auth", {{"type", "credential"}, {"credential", id}}}}}}}},
      {"edges", {{{"source", "t"}, {"target", "h"}}}}};
  const std::string wid = v.call("POST", "/workflows", {{"definition", def}}).second["id"];
  const std::string eid = v.call("POST", "/workflows/" + wid + "/run").second["executionId"];
  CHECK(v.finished(eid)["status"] == "SUCCESS");
  CHECK(v.call("GET", "/executions/" + eid + "/nodes/h").second["output"][0]["json"]["ok"] == true);

  CHECK(v.seen.find(kSecret) == std::string::npos);
  CHECK(v.node_runs().find(kSecret) == std::string::npos);

  // usedBy names the workflow so the UI can warn before the delete.
  CHECK(v.call("GET", "/credentials/" + id).second["usedBy"] ==
        json::array({{{"id", wid}, {"name", "cred"}}}));
  CHECK(v.call("GET", "/credentials").second[0]["usedBy"].size() == 1);
  const auto types = v.call("GET", "/credential-types").second;
  CHECK(std::ranges::any_of(types, [](const json& t) {
    return t["type"] == "jiraApiToken" &&
           t["fields"] == json::parse(R"([{"name":"email","secret":false},
                                          {"name":"token","secret":true}])");
  }));

  CHECK(v.call("DELETE", "/credentials/" + id).first == 204);
  CHECK(v.call("DELETE", "/credentials/" + id).first == 404);
}

TEST_CASE("vault: stored node runs redact Authorization-like headers", "[security]") {
  Vault v;
  const auto wf = sutra::parse_workflow(
      R"({"version":1,"name":"w","nodes":[{"id":"t","name":"T","type":"manualTrigger"}],"edges":[]})");
  sutra::Item in;
  in.json = {{"headers", {{"Authorization", "Bearer leak-me"}, {"x-api-key", "leak-me"}}},
             {"body", "kept"}};
  const auto r =
      v.executor.run(wf, {.info = {.id = "", .workflow_id = "", .mode = "cli", .workflow_name = ""},
                          .start = "t",
                          .trigger_items = sutra::Items{in},
                          .pinned = {},
                          .respond = {}});
  CHECK(r.status == "SUCCESS");
  CHECK(r.nodes.at("t").outputs.at("main")[0].json["headers"]["Authorization"] ==
        "Bearer leak-me");  // the run itself still sees it
  v.writer.submit([](sutra::storage::Connection&) { return 0u; }).get();  // flush
  const auto stored = v.node_runs();
  CHECK(stored.find("leak-me") == std::string::npos);
  CHECK(stored.find("kept") != std::string::npos);
}

TEST_CASE("vault: export strips credentials by default; passphrase export round-trips",
          "[security]") {
  using sutra::security::OnConflict;
  Vault v;
  const std::string cid =
      v.call("POST", "/credentials",
             {{"name", "gh"}, {"type", "githubToken"}, {"data", {{"token", std::string{kSecret}}}}})
          .second["id"];
  const json def{{"version", 1},
                 {"name", "uses gh"},
                 {"nodes",
                  {{{"id", "t"}, {"name", "Start"}, {"type", "manualTrigger"}},
                   {{"id", "g"},
                    {"name", "Repo"},
                    {"type", "github.listPullRequests"},
                    {"parameters", {{"credential", cid}}}}}},
                 {"edges", {{{"source", "t"}, {"target", "g"}}}}};
  const std::string wid = v.call("POST", "/workflows", {{"definition", def}}).second["id"];

  const auto exported = [&](const sutra::security::MasterKey* key, const std::string& wf = "") {
    auto r = v.db.read();
    return sutra::security::export_backup(*r, key, "hunter2", wf);
  };
  const auto plain = exported(nullptr);
  CHECK(plain["workflows"].size() == 1);
  CHECK_FALSE(plain.contains("credentials"));
  CHECK(plain.dump().find(kSecret) == std::string::npos);
  const auto sealed = exported(&v.key, wid);
  CHECK(sealed.dump().find(kSecret) == std::string::npos);
  CHECK_THROWS(exported(nullptr, "nope"));

  // Into a fresh data dir under another master key.
  Vault fresh;
  const auto other = test_key(9);
  const auto import = [&](const json& b, std::string_view pass, OnConflict on) {
    sutra::security::ImportStats st;
    fresh.writer
        .submit([&](sutra::storage::Connection& c) {
          st = sutra::security::import_backup(c, other, b, pass, on);
          return 0u;
        })
        .get();
    return st;
  };
  CHECK_THROWS_WITH(import(sealed, "", OnConflict::Fail), ContainsSubstring("passphrase"));
  CHECK_THROWS_WITH(import(sealed, "wrong", OnConflict::Fail), ContainsSubstring("passphrase"));
  const auto st = import(sealed, "hunter2", OnConflict::Fail);
  CHECK((st.workflows == 1 && st.credentials == 1 && st.skipped == 0));
  CHECK(fresh.call("GET", "/workflows/" + wid).second["definition"] ==
        v.call("GET", "/workflows/" + wid).second["definition"]);
  {
    auto r = fresh.db.read();
    CHECK(sutra::security::load_credential(*r, other, cid)["data"]["token"] == kSecret);
  }

  // Existing ids: fail rolls back everything, skip and overwrite do what they say.
  CHECK_THROWS_WITH(import(plain, "", OnConflict::Fail), ContainsSubstring("already exists"));
  CHECK(import(sealed, "hunter2", OnConflict::Skip).skipped == 2);
  CHECK(import(plain, "", OnConflict::Overwrite).workflows == 1);
  CHECK(fresh.call("GET", "/workflows/" + wid).second["version"] == 2);
}

TEST_CASE("triggers: activation registers github and telegram webhooks, deactivation removes them",
          "[triggers]") {
  Vault v;
  json hooks = json::array();  // the mock repo's hooks
  sutra::test::MockServer srv{[&](const auto& req, auto& res) {
    const std::string m{req.method_string()}, t{req.target()};
    if (m == "GET") {
      res.body() = hooks.dump();
    } else if (m == "POST" && t == "/repos/o/r/hooks") {
      hooks.push_back({{"id", 7}, {"config", json::parse(req.body())["config"]}});
      res.body() = hooks.back().dump();
    } else {
      if (m == "DELETE") hooks.clear();
      res.body() = R"({"ok":true,"result":true})";
    }
  }};
  const auto cred = [&](const char* type, const char* token) {
    return v
        .call("POST", "/credentials",
              {{"name", type}, {"type", type}, {"data", {{"token", token}}}})
        .second["id"]
        .get<std::string>();
  };
  const json def{
      {"version", 1},
      {"name", "remote"},
      {"nodes",
       {{{"id", "gh"},
         {"name", "GitHub"},
         {"type", "githubTrigger"},
         {"parameters",
          {{"credential", cred("githubToken", "ghp_x")},
           {"owner", "o"},
           {"repo", "r"},
           {"events", {"issues"}},
           {"baseUrl", srv.url()}}}},
        {{"id", "tg"},
         {"name", "Telegram"},
         {"type", "telegramTrigger"},
         {"parameters",
          {{"credential", cred("telegramBotToken", "123:abc")}, {"baseUrl", srv.url()}}}}}},
      {"edges", json::array()}};
  const std::string wid = v.call("POST", "/workflows", {{"definition", def}}).second["id"];

  ::unsetenv("SUTRA_PUBLIC_URL");
  CHECK(v.call("POST", "/workflows/" + wid + "/activate").first == 502);
  CHECK(v.call("GET", "/workflows/" + wid).second["active"] == false);

  ::setenv("SUTRA_PUBLIC_URL", "https://sutra.example/", 1);
  REQUIRE(v.call("POST", "/workflows/" + wid + "/activate").first == 200);
  REQUIRE(hooks.size() == 1);
  const auto config = hooks[0]["config"];
  CHECK(config["url"] == "https://sutra.example/webhook/" + wid + "/github/gh");
  const std::string secret = config["secret"];
  CHECK(secret.size() == 64);
  auto seen = srv.seen();
  const auto& tg = seen.back();
  CHECK(tg.target() == "/bot123:abc/setWebhook");
  const auto set = json::parse(tg.body());
  CHECK(set["url"] == "https://sutra.example/webhook/" + wid + "/telegram/tg");
  CHECK(std::ranges::any_of(seen, [](const auto& r) {
    return r["authorization"] == "Bearer ghp_x" && r.method_string() == "POST";
  }));

  const auto call = [&](const std::string& path, json headers) {
    sutra::server::WebhookReply out;
    headers["content-type"] = "application/json";
    v.api.webhook("POST", "/webhook/" + wid + path, headers, R"({"a":1})",
                  [&](sutra::server::WebhookReply r) { out = std::move(r); });
    return out.status;
  };
  unsigned char md[32];
  unsigned len = 0;
  const std::string body = R"({"a":1})";
  HMAC(EVP_sha256(), secret.data(), static_cast<int>(secret.size()),
       reinterpret_cast<const unsigned char*>(body.data()), body.size(), md, &len);
  std::string sig = "sha256=";
  for (unsigned i = 0; i < len; ++i) sig += std::format("{:02x}", md[i]);
  CHECK(call("/github/gh", {{"x-hub-signature-256", sig}, {"x-github-event", "issues"}}) == 200);
  CHECK(call("/github/gh", {{"x-hub-signature-256", "sha256=00"}}) == 401);
  CHECK(call("/github/gh", {{"x-hub-signature-256", sig}, {"x-github-event", "ping"}}) == 200);
  CHECK(call("/telegram/tg", {{"x-telegram-bot-api-secret-token", set["secret_token"]}}) == 200);
  CHECK(call("/telegram/tg", {{"x-telegram-bot-api-secret-token", "nope"}}) == 401);

  // Activating again finds the hook by its url and updates it.
  REQUIRE(v.call("POST", "/workflows/" + wid + "/activate").first == 200);
  CHECK(hooks.size() == 1);

  REQUIRE(v.call("POST", "/workflows/" + wid + "/deactivate").first == 200);
  CHECK(hooks.empty());
  CHECK(srv.seen().back().target() == "/bot123:abc/deleteWebhook");
  CHECK(call("/telegram/tg", {{"x-telegram-bot-api-secret-token", set["secret_token"]}}) == 404);
  ::unsetenv("SUTRA_PUBLIC_URL");
}

TEST_CASE("vault: an mcpServer credential tests by listing tools; mcp-tools lists them",
          "[security][mcp]") {
  sutra::test::MockServer mcp{[](const auto& req, auto& res) {
    const auto m = json::parse(req.body());
    if (!m.contains("id")) return;  // notifications/initialized
    json result = {{"protocolVersion", "2025-06-18"}};
    if (m["method"] == "tools/list")
      result = {{"tools", {{{"name", "search"}, {"inputSchema", {{"type", "object"}}}}}}};
    res.body() = json{{"jsonrpc", "2.0"}, {"id", m["id"]}, {"result", result}}.dump();
  }};
  Vault v;
  const std::string id = v.call("POST", "/credentials",
                                {{"name", "docs"},
                                 {"type", "mcpServer"},
                                 {"data", {{"url", mcp.url()}, {"headerValue", "Bearer x"}}}})
                             .second["id"];
  const auto [st, t] = v.call("POST", "/credentials/" + id + "/test");
  CHECK(st == 200);
  CHECK(t == json{{"ok", true}, {"message", "1 tools"}});
  const auto [lst, l] = v.call("GET", "/credentials/" + id + "/mcp-tools");
  CHECK(lst == 200);
  CHECK(l["tools"][0]["name"] == "search");
  CHECK(mcp.seen().back()["Authorization"] == "Bearer x");
  CHECK(v.call("GET", "/credentials/nope/mcp-tools").first == 404);

  const std::string dead =
      v.call(
           "POST", "/credentials",
           {{"name", "dead"}, {"type", "mcpServer"}, {"data", {{"url", "http://127.0.0.1:1/mcp"}}}})
          .second["id"];
  CHECK(v.call("GET", "/credentials/" + dead + "/mcp-tools").first == 502);
  CHECK(v.call("POST", "/credentials/" + dead + "/test").second["ok"] == false);
}
