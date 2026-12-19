#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

#include <nlohmann/json.hpp>

#include "core/manifest.hpp"
#include "core/node_types.hpp"
#include "core/nodes.hpp"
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
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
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
    const auto& r = fx["response"];  // bodyText: sent as is (XML, plain text, bytes)
    res.body() = r.contains("bodyText") ? r["bodyText"].get<std::string>() : r["body"].dump();
  }};
  REQUIRE(embedded_manifests().size() >= 20);
  for (const auto& [file, text] : embedded_manifests()) {
    const auto m = json::parse(text);
    const auto type = m["type"].get<std::string>();
    INFO(type);
    CHECK(m.value("icon", "").starts_with("<svg"));
    CHECK((m.contains("credentialType") || type.starts_with("ollama.") ||  // local server
           type.starts_with("ntfy.")));                                    // public topics
    std::ifstream in{fs::path{SUTRA_FIXTURES_DIR} / "nodes" / (type + ".json")};
    REQUIRE(in);
    std::string raw{std::istreambuf_iterator<char>{in}, {}};
    for (std::size_t at; (at = raw.find("http://mock")) != std::string::npos;)
      raw.replace(at, 11, srv.url());
    fx = json::parse(raw);
    auto params = fx["parameters"];
    params["credential"] = "c1";
    const auto before = srv.seen().size();
    const auto r =
        run(*builtin_registry().find(type), params, {Item{}},
            vault({{"type", m.value("credentialType", "")}, {"data", fx["credential"]}}));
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

TEST_CASE("bluesky: createPost signs in once, then posts each item", "[bluesky]") {
  test::MockServer srv{[](const auto& req, auto& res) {
    const bool session = req.target() == "/xrpc/com.atproto.server.createSession";
    res.body() = session ? R"({"did":"did:plc:ada","accessJwt":"jwt1"})"
                         : R"({"uri":"at://did:plc:ada/app.bsky.feed.post/3k","cid":"bafy"})";
  }};
  Item a, b;
  a.json = {{"t", "first"}};
  b.json = {{"t", "second"}};
  const auto r = run(
      *builtin_registry().find("bluesky.createPost"),
      {{"credential", "c1"}, {"baseUrl", srv.url()}, {"text", "{{ $json.t }}"}, {"langs", {"en"}}},
      {a, b},
      vault({{"type", "blueskyAccount"},
             {"data", {{"identifier", "ada.bsky.social"}, {"appPassword", "pw"}}}}));
  REQUIRE(r);
  REQUIRE(r->at("main").size() == 2);
  CHECK(r->at("main")[1].json ==
        json{{"uri", "at://did:plc:ada/app.bsky.feed.post/3k"}, {"cid", "bafy"}});
  const auto seen = srv.seen();
  REQUIRE(seen.size() == 3);
  CHECK(body_of(seen[0]) == json{{"identifier", "ada.bsky.social"}, {"password", "pw"}});
  CHECK(seen[2].target() == "/xrpc/com.atproto.repo.createRecord");
  CHECK(seen[2]["authorization"] == "Bearer jwt1");
  const auto post = body_of(seen[2]);
  CHECK(post["repo"] == "did:plc:ada");
  CHECK(post["collection"] == "app.bsky.feed.post");
  CHECK(post["record"]["text"] == "second");
  CHECK(post["record"]["langs"] == json{"en"});
  CHECK(post["record"]["createdAt"].get<std::string>().ends_with("Z"));
}

TEST_CASE("google: sheets rows, drive upload and the gmail poll", "[google]") {
  std::map<std::string, json> routes;  // "METHOD target" -> body (missing: 404)
  test::MockServer srv{[&](const auto& req, auto& res) {
    const auto k = std::string{req.method_string()} + " " + std::string{req.target()};
    const auto it = routes.find(k);
    res.result(it == routes.end() ? 404u : 200u);
    res.body() = it == routes.end() ? k : it->second.dump();
  }};
  const auto cred = vault({{"type", "google"}, {"data", {{"accessToken", "ya29.t"}}}});
  const auto items = [](const NodeResult& r) {
    json a = json::array();
    for (const auto& i : r->at("main")) a.push_back(i.json);
    return a;
  };
  const json sheet = {{"range", "Sheet1!A1:C3"},
                      {"values", {{"id", "name", "age"}, {"1", "Ada", "36"}, {"2", "Bob"}}}};

  SECTION("readRows keys rows by the header row") {
    routes["GET /spreadsheets/s1/values/Sheet1"] = sheet;
    const auto r = run(*builtin_registry().find("googleSheets.readRows"),
                       {{"credential", "c1"}, {"baseUrl", srv.url()}, {"spreadsheetId", "s1"}},
                       {Item{}}, cred);
    REQUIRE(r);
    CHECK(items(r) == json::parse(R"([{"id":"1","name":"Ada","age":"36","row_number":2},
                                       {"id":"2","name":"Bob","age":"","row_number":3}])"));
    CHECK(srv.seen().back()["authorization"] == "Bearer ya29.t");
  }

  SECTION("updateRow rewrites the row whose key matches") {
    routes["GET /spreadsheets/s1/values/Sheet1"] = sheet;
    routes["PUT /spreadsheets/s1/values/Sheet1%21A3?valueInputOption=USER_ENTERED"] =
        json::object();
    const auto r = run(*builtin_registry().find("googleSheets.updateRow"),
                       {{"credential", "c1"},
                        {"baseUrl", srv.url()},
                        {"spreadsheetId", "s1"},
                        {"keyColumn", "id"},
                        {"values", {{"id", "2"}, {"age", 41}}}},
                       {Item{}}, cred);
    REQUIRE(r);
    CHECK(items(r)[0] == json{{"id", "2"}, {"name", "Bob"}, {"age", 41}, {"row_number", 3}});
    CHECK(body_of(srv.seen().back()) == json{{"values", {{"2", "Bob", 41}}}});

    const auto miss = run(*builtin_registry().find("googleSheets.updateRow"),
                          {{"credential", "c1"},
                           {"baseUrl", srv.url()},
                           {"spreadsheetId", "s1"},
                           {"keyColumn", "id"},
                           {"values", {{"id", "9"}}}},
                          {Item{}}, cred);
    REQUIRE_FALSE(miss);
    CHECK_THAT(miss.error().message, ContainsSubstring("no row where id = 9"));
  }

  SECTION("upload sends the decoded bytes as multipart/related") {
    routes
        ["POST /files?fields=id%2C+name%2C+mimeType%2C+size%2C+webViewLink&uploadType=multipart"] =
            {{"id", "f9"}, {"name", "a.txt"}};
    const auto r = run(*builtin_registry().find("googleDrive.upload"),
                       {{"credential", "c1"},
                        {"baseUrl", srv.url()},
                        {"name", "a.txt"},
                        {"folderId", "dir"},
                        {"mimeType", "text/plain"},
                        {"data", "aGVsbG8="}},
                       {Item{}}, cred);
    REQUIRE(r);
    CHECK(items(r)[0]["id"] == "f9");
    const auto req = srv.seen().back();
    CHECK(std::string{req["content-type"]}.starts_with("multipart/related; boundary="));
    CHECK_THAT(req.body(),
               ContainsSubstring(R"({"mimeType":"text/plain","name":"a.txt","parents":["dir"]})"));
    CHECK_THAT(req.body(), ContainsSubstring("text/plain\r\n\r\nhello\r\n"));
  }

  SECTION("gmail poll: first call sets the cursor, later ones return new matching mail") {
    Node node;
    NodeContext ctx{.node = node,
                    .inputs = {},
                    .parameters = json::object(),
                    .execution = {},
                    .upstream = {},
                    .log = {},
                    .emit = {},
                    .respond = {},
                    .credential = cred,
                    .run_workflow = {},
                    .workflow = {},
                    .tables = {}};
    const json p = {{"credential", "c1"}, {"baseUrl", srv.url()}, {"query", "from:ada"}};
    routes["GET /users/me/profile"] = {{"historyId", "100"}};
    auto [none, cur] = gmail_poll(p, "", ctx, {});
    CHECK(none.empty());
    CHECK(cur == "100");

    routes["GET /users/me/history?historyTypes=messageAdded&startHistoryId=100"] = {
        {"historyId", "105"},
        {"history",
         {{{"messagesAdded",
            {{{"message", {{"id", "m1"}, {"labelIds", {"INBOX"}}}}},
             {{"message", {{"id", "m2"}, {"labelIds", {"INBOX"}}}}},
             {{"message", {{"id", "d1"}, {"labelIds", {"DRAFT"}}}}}}}}}}};
    routes["GET /users/me/messages?maxResults=500&q=from%3Aada"] = {
        {"messages", {{{"id", "m2"}}, {{"id", "old"}}}}};
    routes["GET /users/me/messages/m2?format=full"] = {{"id", "m2"}, {"snippet", "hi"}};
    auto [got, next] = gmail_poll(p, cur, ctx, {});
    REQUIRE(got.size() == 1);
    CHECK(got[0].json["snippet"] == "hi");
    CHECK(next == "105");

    // An expired cursor (404) starts again from the current history id.
    auto [reset, again] = gmail_poll(p, "1", ctx, {});
    CHECK(reset.empty());
    CHECK(again == "100");
  }
}

TEST_CASE("triggers: the rss poll fires once per new entry", "[triggers]") {
  std::string feed;
  test::MockServer srv{[&](const auto&, auto& res) { res.body() = feed; }};
  const auto rss = [](std::initializer_list<const char*> guids) {
    std::string s = "<rss version=\"2.0\"><channel><title>t</title>";
    for (const auto* g : guids)
      s += std::string{"<item><title>"} + g + "</title><guid>" + g + "</guid></item>";
    return s + "</channel></rss>";
  };
  const json p = {{"url", srv.url("/feed")}};

  feed = rss({"b", "a"});
  auto [none, cursor] = rss_poll(p, "", {});
  CHECK(none.empty());
  CHECK(cursor == R"(["b","a"])");

  feed = rss({"d", "c", "b"});
  auto [items, next] = rss_poll(p, cursor, {});
  REQUIRE(items.size() == 2);
  CHECK(items[0].json["title"] == "c");  // oldest first
  CHECK(items[1].json["id"] == "d");
  CHECK(next == R"(["d","c","b"])");

  feed = R"(<feed xmlns="http://www.w3.org/2005/Atom"><entry><id>urn:1</id><title>A</title>
    <link rel="self" href="x"/><link href="https://e.x/1"/><updated>2026-12-17T00:00:00Z</updated>
    <content>hi</content></entry></feed>)";
  auto [atom, _] = rss_poll(p, "[]", {});
  REQUIRE(atom.size() == 1);
  CHECK(atom[0].json == json{{"id", "urn:1"},
                             {"title", "A"},
                             {"link", "https://e.x/1"},
                             {"published", "2026-12-17T00:00:00Z"},
                             {"summary", "hi"}});
}
