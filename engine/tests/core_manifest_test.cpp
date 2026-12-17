#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include <nlohmann/json.hpp>

#include "core/manifest.hpp"
#include "core/node_types.hpp"
#include "core/runner.hpp"
#include "core/validate.hpp"
#include "core/workflow.hpp"
#include "mock_server.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;
namespace http = boost::beast::http;

namespace {

CredentialFn vault(json cred) {
  return [cred](const std::string& id, std::string_view) {
    if (id != "c1") throw std::runtime_error("no credential " + id);
    return cred;
  };
}

NodeResult run(const NodeSpec& spec, json params, Items in = {Item{}}, CredentialFn cred = {}) {
  Node node;
  NodeContext ctx{.node = node,
                  .inputs = {std::move(in)},
                  .parameters = std::move(params),
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = std::move(cred),
                  .run_workflow = {}};
  auto runner = spec.make();
  return run_node(*runner, ctx, spec.type, {});
}

json body_of(const test::MockServer::Request& r) { return json::parse(r.body()); }

}  // namespace

TEST_CASE("manifest: embedded github.createIssue posts the issue to a mock GitHub") {
  test::MockServer gh{[](const auto&, auto& res) {
    res.result(http::status::created);
    res.body() = R"({"number":42,"html_url":"https://example/issues/42"})";
  }};
  const auto* spec = builtin_registry().find("github.createIssue");
  REQUIRE(spec);
  CHECK(builtin_registry().schemas().dump().contains(R"("displayName":"GitHub: create issue")"));
  CHECK(spec->meta["source"] == "manifest");
  CHECK(builtin_registry().find("httpRequest")->meta["source"] == "builtin");

  Item a, b;
  a.json = {{"n", 1}};
  b.json = {{"n", 2}};
  const auto res = run(*spec,
                       {{"credential", "c1"},
                        {"baseUrl", gh.url()},
                        {"owner", "my org"},
                        {"repo", "sutra"},
                        {"title", "Bug {{ $json.n }}"},
                        {"labels", json{"bug"}}},
                       {a, b}, vault({{"type", "githubToken"}, {"data", {{"token", "ghp_x"}}}}));
  REQUIRE(res);
  const auto& items = res->at("main");
  REQUIRE(items.size() == 2);
  CHECK(items[0].json == json{{"number", 42}, {"html_url", "https://example/issues/42"}});
  CHECK(items[1].paired->item == 1);

  const auto reqs = gh.seen();
  REQUIRE(reqs.size() == 2);
  CHECK(reqs[0].method() == http::verb::post);
  CHECK(reqs[0].target() == "/repos/my%20org/sutra/issues");
  CHECK(reqs[0][http::field::authorization] == "Bearer ghp_x");
  CHECK(reqs[0][http::field::accept] == "application/vnd.github+json");
  // Unset optional parameters (body, assignees) are left out, not sent as null.
  CHECK(body_of(reqs[0]) == json{{"title", "Bug 1"}, {"labels", {"bug"}}});
  CHECK(body_of(reqs[1])["title"] == "Bug 2");

  SECTION("the credential must be of the manifest's credentialType") {
    const auto r = run(*spec, {{"credential", "c1"}, {"owner", "o"}, {"repo", "r"}, {"title", "t"}},
                       {Item{}}, vault({{"type", "httpBasic"}, {"data", json::object()}}));
    REQUIRE_FALSE(r);
    CHECK_THAT(r.error().message, ContainsSubstring("needs githubToken"));
  }
  SECTION("$credential is not visible to the node's own parameters") {
    const auto r = run(*spec,
                       {{"credential", "c1"},
                        {"baseUrl", gh.url()},
                        {"owner", "o"},
                        {"repo", "r"},
                        {"title", "{{ $credential.token }}"}},
                       {Item{}}, vault({{"type", "githubToken"}, {"data", {{"token", "ghp_x"}}}}));
    REQUIRE_FALSE(r);
    CHECK_THAT(r.error().message, ContainsSubstring("$credential"));
  }
  SECTION("the validator knows its required parameters") {
    const auto wf = parse_workflow(R"({"version":1,"name":"w","nodes":[
      {"id":"t","name":"T","type":"manualTrigger","typeVersion":1,"parameters":{}},
      {"id":"g","name":"G","type":"github.createIssue","typeVersion":1,"parameters":{"owner":"o"}}],
      "edges":[{"source":"t","sourcePort":"main","target":"g","targetPort":0}]})");
    const auto d = diagnostics_json(validate(wf)).dump();
    CHECK(d.contains("nodes[1].parameters.credential"));
    CHECK(d.contains("nodes[1].parameters.title"));
    CHECK_FALSE(d.contains("parameters.owner"));
  }
}

TEST_CASE("manifest: cursor, page and link-header pagination split by the output path") {
  test::MockServer srv{[&](const auto& req, auto& res) {
    const std::string t{req.target()};
    if (t == "/c") res.body() = R"({"data":{"items":[{"i":1},{"i":2}]},"next":"abc"})";
    if (t == "/c?after=abc") res.body() = R"({"data":{"items":[{"i":3}]},"next":null})";
    if (t.starts_with("/p?page=")) {
      const auto n = t.back() - '0';
      res.body() = n <= 2 ? json{{"results", {n * 10}}}.dump() : R"({"results":[]})";
    }
    if (t == "/l")
      res.set(http::field::link, "<" + srv.url("/l2?x=1") + ">; rel=\"next\", </l9>; rel=\"last\"");
    if (t.starts_with("/l")) res.body() = json::array({{{"at", t}}}).dump();
  }};
  const auto spec = [&](json pagination, std::string path, std::string output) {
    return manifest_spec({{"type", "t.list"},
                          {"request", {{"url", srv.url(path)}}},
                          {"pagination", std::move(pagination)},
                          {"output", std::move(output)}});
  };
  const auto values = [](const NodeResult& r) {
    json out = json::array();
    for (const auto& i : r->at("main")) out.push_back(i.json);
    return out;
  };

  auto r =
      run(spec({{"type", "cursor"}, {"param", "after"}, {"next", "next"}}, "/c", "$.data.items"),
          json::object());
  REQUIRE(r);
  CHECK(values(r) == json{{{"i", 1}}, {{"i", 2}}, {{"i", 3}}});

  r = run(spec({{"type", "page"}, {"param", "page"}}, "/p", "results"), json::object());
  REQUIRE(r);
  CHECK(values(r) == json{{{"data", 10}}, {{"data", 20}}});  // scalars wrapped as {data}

  r = run(spec({{"type", "linkHeader"}}, "/l", ""), json::object());
  REQUIRE(r);
  CHECK(values(r) == json{{{"at", "/l"}}, {{"at", "/l2?x=1"}}});

  r = run(spec({{"type", "page"}, {"param", "page"}, {"maxPages", 1}}, "/p", "results"),
          json::object());
  REQUIRE(r);
  CHECK(values(r).size() == 1);

  // in: body puts the cursor into the JSON body (Notion's start_cursor).
  test::MockServer body{[](const auto& req, auto& res) {
    res.body() = json::parse(req.body()).contains("after") ? R"({"items":[2],"next":null})"
                                                           : R"({"items":[1],"next":"x"})";
  }};
  r = run(
      manifest_spec({{"type", "t.body"},
                     {"request", {{"method", "POST"}, {"url", body.url()}, {"body", {{"q", 1}}}}},
                     {"pagination",
                      {{"type", "cursor"}, {"in", "body"}, {"param", "after"}, {"next", "next"}}},
                     {"output", "items"}}),
      json::object());
  REQUIRE(r);
  CHECK(values(r) == json{{{"data", 1}}, {{"data", 2}}});
  CHECK(json::parse(body.seen()[1].body()) == json{{"q", 1}, {"after", "x"}});
}

TEST_CASE("manifest: malformed manifests are rejected with the reason") {
  const json ok = {{"type", "x.y"}, {"request", {{"url", "https://x/{{ $parameter.a }}"}}}};
  CHECK_NOTHROW(manifest_spec(ok));
  const auto reason = [&](json patch) {
    json m = ok;
    m.merge_patch(patch);
    try {
      manifest_spec(m);
    } catch (const std::invalid_argument& e) {
      return std::string{e.what()};
    }
    return std::string{"accepted"};
  };
  CHECK_THAT(reason({{"tpye", "x"}}), ContainsSubstring("unknown key \"tpye\""));
  CHECK_THAT(reason({{"type", "9x"}}), ContainsSubstring("type must be"));
  CHECK_THAT(reason({{"request", {{"url", nullptr}}}}), ContainsSubstring("request.url"));
  CHECK_THAT(reason({{"request", {{"method", "FETCH"}}}}), ContainsSubstring("request.method"));
  CHECK_THAT(reason({{"request", {{"url", "{{ a b }}"}}}}), ContainsSubstring("request.url: "));
  CHECK_THAT(reason({{"parameters", {{{"name", "credential"}}}}}), ContainsSubstring("reserved"));
  CHECK_THAT(reason({{"parameters", {{{"name", "a"}}, {{"name", "a"}}}}}),
             ContainsSubstring("twice"));
  CHECK_THAT(reason({{"pagination", {{"type", "cursor"}, {"param", "c"}}}}),
             ContainsSubstring("pagination.next"));
  CHECK_THAT(reason({{"pagination", {{"type", "offset"}}}}), ContainsSubstring("pagination.type"));
}

TEST_CASE("manifest: custom-nodes are loaded at boot; bad ones skipped, collisions refused") {
  const auto dir =
      fs::temp_directory_path() / ("sutra-custom-" + std::to_string(std::random_device{}()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  const auto write = [&](const char* name, const std::string& text) {
    std::ofstream{dir / name} << text;
  };
  write("acme.ping.json",
        R"({"type":"acme.ping","displayName":"Acme: ping","category":"Acme",
            "parameters":[{"name":"host","type":"string","required":true}],
            "request":{"url":"https://{{ $parameter.host }}/ping"}})");
  write("broken.json", R"({"type":"acme.broken"})");
  write("notes.txt", "not a manifest");
  load_custom_nodes(dir);

  const auto* s = builtin_registry().find("acme.ping");
  REQUIRE(s);
  CHECK(s->schema["required"] == json{"host"});
  CHECK(builtin_registry().find("acme.broken") == nullptr);
  const auto all = builtin_registry().schemas();
  const auto it = std::ranges::find_if(all, [](const json& t) { return t["type"] == "acme.ping"; });
  REQUIRE(it != all.end());
  CHECK((*it)["displayName"] == "Acme: ping");
  CHECK((*it)["category"] == "Acme");
  CHECK((*it)["source"] == "custom");

  fs::remove(dir / "acme.ping.json");  // loaded already: would collide first
  write("zz.json", R"({"type":"httpRequest","request":{"url":"https://x"}})");
  CHECK_THROWS_WITH(load_custom_nodes(dir), ContainsSubstring("httpRequest already exists"));
  fs::remove_all(dir);
}

// Each built-in manifest replays engine/tests/fixtures/nodes/<type>.json: the request it must
// send and the documented response the mock returns. "http://mock" stands for the mock's URL.
TEST_CASE("manifest: every built-in node passes its recorded fixture") {
  json fx;
  test::MockServer srv{[&](const auto&, auto& res) {
    res.result(fx["response"]["status"].get<unsigned>());
    res.body() = fx["response"]["body"].dump();
  }};
  REQUIRE(embedded_manifests().size() >= 20);
  for (const auto& [file, text] : embedded_manifests()) {
    const auto m = json::parse(text);
    const auto type = m["type"].get<std::string>();
    INFO(type);
    CHECK(m.value("icon", "").starts_with("<svg"));
    CHECK(m.contains("credentialType"));
    std::ifstream in{fs::path{SUTRA_FIXTURES_DIR} / "nodes" / (type + ".json")};
    REQUIRE(in);
    std::string raw{std::istreambuf_iterator<char>{in}, {}};
    for (std::size_t at; (at = raw.find("http://mock")) != std::string::npos;)
      raw.replace(at, 11, srv.url());
    fx = json::parse(raw);
    auto params = fx["parameters"];
    params["credential"] = "c1";
    const auto before = srv.seen().size();
    const auto r = run(*builtin_registry().find(type), params, {Item{}},
                       vault({{"type", m["credentialType"]}, {"data", fx["credential"]}}));
    REQUIRE(r);
    json items = json::array();
    for (const auto& i : r->at("main")) items.push_back(i.json);
    CHECK(items == fx["items"]);

    const auto seen = srv.seen();
    REQUIRE(seen.size() == before + 1);
    const auto& req = seen.back();
    const auto& want = fx["request"];
    CHECK(want["method"] == std::string{req.method_string()});
    CHECK(want["target"] == std::string{req.target()});
    for (const auto& [k, v] : want["headers"].items()) CHECK(v == std::string{req[k]});
    if (want.contains("body")) CHECK(body_of(req) == want["body"]);
    if (want.contains("bodyText")) CHECK(want["bodyText"] == req.body());
  }

  SECTION("errorPath turns a 200 with an error into a node error") {
    fx = {
        {"response", {{"status", 200}, {"body", {{"ok", false}, {"error", "channel_not_found"}}}}}};
    const auto r =
        run(*builtin_registry().find("slack.postMessage"),
            {{"credential", "c1"}, {"baseUrl", srv.url()}, {"channel", "C1"}, {"text", "t"}},
            {Item{}}, vault({{"type", "slackToken"}, {"data", {{"token", "x"}}}}));
    REQUIRE_FALSE(r);
    CHECK_THAT(r.error().message, ContainsSubstring("slack.postMessage: channel_not_found"));
  }
}
