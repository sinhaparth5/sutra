// #69 and #70 acceptance: single-user auth and first-run setup through Api::handle.
// Callers below name only the fields that matter.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include <catch2/catch_test_macros.hpp>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

#include "core/node_types.hpp"
#include "core/queue.hpp"
#include "server/api.hpp"
#include "server/auth.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using json = nlohmann::json;
using sutra::server::Auth;
using sutra::server::Caller;
namespace fs = std::filesystem;

namespace {

constexpr std::string_view kPassword = "correct horse battery";

struct Fixture {
  fs::path dir =
      fs::temp_directory_path() / ("sutra-auth-" + std::to_string(std::random_device{}()));
  sutra::storage::Database db{dir};
  sutra::storage::Writer writer{db.writer()};
  sutra::WorkerPool pool{1};
  sutra::Executor executor{pool, sutra::builtin_registry(), &writer};
  sutra::ExecutionQueue queue{executor, &writer, {}};
  Auth auth;
  sutra::server::Api api{db, writer, queue, &auth};

  explicit Fixture(Auth::Options o = {}) : auth{db, writer, std::move(o)} {}
  ~Fixture() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }

  sutra::server::ApiResponse login(std::string_view pw, std::string peer = "10.0.0.1") {
    return api.handle(
        "POST", "/api/v1/auth/login", json{{"password", pw}}.dump(),
        {.origin = "http://sutra.test", .host = "sutra.test", .peer = std::move(peer)});
  }
  std::string token() {
    return writer.submit([](sutra::storage::Connection& c) { return Auth::create_token(c, "t"); })
        .get()
        .second;
  }
};

// "sutra_session=<v>; Path=/; ..." -> "sutra_session=<v>"
std::string cookie_of(const sutra::server::ApiResponse& r) {
  return r.set_cookie.substr(0, r.set_cookie.find(';'));
}

}  // namespace

TEST_CASE("auth: password hashes verify and differ per salt", "[auth]") {
  const auto a = Auth::hash_password("hunter22"), b = Auth::hash_password("hunter22");
  CHECK(a != b);
  CHECK(a.starts_with("argon2id$m=19456,t=2$"));
  CHECK(Auth::verify_password("hunter22", a));
  CHECK_FALSE(Auth::verify_password("hunter23", a));
  CHECK_FALSE(Auth::verify_password("hunter22", "garbage"));
}

TEST_CASE("auth: every route needs a session or token, even before the account exists", "[auth]") {
  Fixture f;
  CHECK(f.api.handle("GET", "/api/v1/workflows", "").status == 401);  // setup mode is locked
  CHECK(json::parse(f.api.handle("GET", "/api/v1/auth/status", "").body)["setupRequired"] == true);
  CHECK_THROWS_AS(f.auth.set_password("short"), std::invalid_argument);
  f.auth.set_password(kPassword);
  CHECK(json::parse(f.api.handle("GET", "/api/v1/auth/status", "").body)["setupRequired"] == false);

  for (const auto& route : sutra::server::Api::route_list()) {
    if (route.starts_with("POST /auth/") || route == "GET /auth/status") continue;
    const auto sp = route.find(' ');
    const auto method = route.substr(0, sp);
    CHECK(f.api.handle(method, "/api/v1" + route.substr(sp + 1), "{}").status == 401);
  }
  CHECK(f.api.handle("GET", "/api/v1/nope", "").status == 401);  // unknown routes too

  // Token: works, wrong one fails, revoked one fails on the next request.
  const auto tok = f.token();
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.authorization = "Bearer " + tok}).status ==
        200);
  CHECK(
      f.api.handle("GET", "/api/v1/workflows", "", {.authorization = "Bearer sutra_nope"}).status ==
      401);
  std::string id;
  f.writer
      .submit([&](sutra::storage::Connection& c) {
        id = Auth::list_tokens(c).at(0).substr(0, Auth::list_tokens(c).at(0).find('\t'));
        CHECK(Auth::revoke_token(c, id));
      })
      .get();
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.authorization = "Bearer " + tok}).status ==
        401);
  // An MCP token (#96) is only for /mcp.
  const auto mcp = f.writer
                       .submit([](sutra::storage::Connection& c) {
                         return Auth::create_token(c, "claude", "mcp");
                       })
                       .get()
                       .second;
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.authorization = "Bearer " + mcp}).status ==
        401);

  // Session: login sets an HttpOnly SameSite=Strict cookie; logout invalidates it.
  CHECK(f.login("wrong").status == 401);
  const auto in = f.login(kPassword);
  REQUIRE(in.status == 204);
  CHECK(in.set_cookie.find("HttpOnly; SameSite=Strict") != std::string::npos);
  CHECK(in.set_cookie.find("Secure") == std::string::npos);  // http origin
  const auto c = cookie_of(in);
  const Caller same{.cookie = c, .origin = "http://sutra.test", .host = "sutra.test"};
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.cookie = c}).status == 200);
  CHECK(f.api.handle("POST", "/api/v1/workflows/validate", "{}", same).status != 401);

  // CSRF: a state-changing request with the cookie must come from our own origin.
  Caller evil = same;
  evil.origin = "https://evil.test";
  CHECK(f.api.handle("POST", "/api/v1/workflows", "{}", evil).status == 403);
  Caller none = same;
  none.origin = "";
  CHECK(f.api.handle("POST", "/api/v1/workflows", "{}", none).status == 403);

  CHECK(f.api.handle("POST", "/api/v1/auth/logout", "", same).set_cookie.find("Max-Age=0") !=
        std::string::npos);
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.cookie = c}).status == 401);

  // A changed password logs out every session.
  const auto c2 = cookie_of(f.login(kPassword));
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.cookie = c2}).status == 200);
  f.auth.set_password("a different one");
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.cookie = c2}).status == 401);
}

TEST_CASE("auth: the 6th bad login within a minute is refused before the hash is checked",
          "[auth]") {
  Fixture f;
  f.auth.set_password(kPassword);
  for (int i = 0; i < 5; ++i) CHECK(f.login("nope").status == 401);
  const auto r = f.login(kPassword);  // right password, still refused
  CHECK(r.status == 429);
  CHECK(r.retry_after > 0);
  CHECK(r.retry_after <= 60);
  CHECK(f.login(kPassword, "10.0.0.2").status == 204);  // per IP
}

TEST_CASE("auth: only hashes reach the database", "[auth]") {
  Fixture f;
  f.auth.set_password(kPassword);
  const auto tok = f.token();
  const auto sid = cookie_of(f.login(kPassword)).substr(std::string{"sutra_session="}.size());
  REQUIRE(sid.size() == 64);
  std::stringstream all;  // sutra.db, -wal and -shm: wherever the rows landed
  for (const auto& e : fs::directory_iterator{f.dir}) all << std::ifstream{e.path()}.rdbuf();
  const auto bytes = all.str();
  CHECK(bytes.find("argon2id$") != std::string::npos);  // the scan does see the rows
  CHECK(bytes.find(kPassword) == std::string::npos);
  CHECK(bytes.find(tok) == std::string::npos);
  CHECK(bytes.find(sid) == std::string::npos);
}

TEST_CASE("auth: a trusted proxy's header logs in; untrusted peers cannot forge it", "[auth]") {
  CHECK_THROWS_AS(Fixture({.proxy_header = "X-User", .trusted_proxies = {"10.0.0.0/33"}}),
                  std::invalid_argument);
  Fixture f{{.proxy_header = "X-User", .trusted_proxies = {"10.1.0.0/16", "::1"}}};
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.peer = "10.1.2.3", .proxy_user = "ann"})
            .status == 200);
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.peer = "::1", .proxy_user = "ann"}).status ==
        200);
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.peer = "10.2.0.1", .proxy_user = "ann"})
            .status == 401);
  CHECK(f.api.handle("GET", "/api/v1/workflows", "", {.peer = "10.1.2.3"}).status == 401);
  CHECK(
      f.api
          .handle(
              "POST", "/api/v1/workflows", "{}",
              {.origin = "https://evil.test", .host = "s", .peer = "10.1.2.3", .proxy_user = "ann"})
          .status == 403);
}

TEST_CASE("auth: first-run setup needs the logged code, creates the account once, logs in",
          "[auth]") {
  Fixture f;
  const auto code = f.auth.setup_code();
  REQUIRE(code.size() == 9);  // XXXX-XXXX
  const auto setup = [&](json body, std::string peer = "10.0.0.1") {
    return f.api.handle(
        "POST", "/api/v1/auth/setup", body.dump(),
        {.origin = "http://sutra.test", .host = "sutra.test", .peer = std::move(peer)});
  };
  const json ok{{"username", "parth"}, {"email", "p@example.com"}, {"password", kPassword}};
  auto wrong = ok;
  wrong["code"] = "AAAA-AAAA";
  CHECK(setup(wrong).status == 403);
  auto bad = ok;
  bad["code"] = code;
  bad["email"] = "not-an-email";
  CHECK(setup(bad, "10.0.0.9").status == 400);
  bad["email"] = "p@example.com";
  bad["username"] = "has space";
  CHECK(setup(bad, "10.0.0.9").status == 400);
  CHECK(f.api.handle("GET", "/api/v1/workflows", "").status == 401);  // still nothing created

  auto good = ok;
  // Lower case and spaces are accepted: people retype the code by hand.
  std::string typed;
  for (const char ch : code) typed += ch == '-' ? ' ' : static_cast<char>(std::tolower(ch));
  good["code"] = typed;
  const auto in = setup(good, "10.0.0.2");
  REQUIRE(in.status == 204);
  const auto c = cookie_of(in);
  const auto me = f.api.handle("GET", "/api/v1/auth/me", "", {.cookie = c});
  REQUIRE(me.status == 200);
  CHECK(json::parse(me.body) == json{{"name", "parth"}, {"email", "p@example.com"}});
  CHECK(f.auth.setup_code().empty());
  CHECK(setup(good, "10.0.0.3").status == 409);  // once only

  const auto login = [&](std::string_view user, std::string peer) {
    return f.api
        .handle("POST", "/api/v1/auth/login",
                json{{"username", user}, {"password", kPassword}}.dump(),
                {.origin = "http://sutra.test", .host = "sutra.test", .peer = std::move(peer)})
        .status;
  };
  CHECK(login("parth", "10.0.1.1") == 204);
  CHECK(login("P@Example.com", "10.0.1.2") == 204);  // email, any case
  CHECK(login("someone", "10.0.1.3") == 401);
}

TEST_CASE("auth: guessing the setup code hits the same rate limit as login", "[auth]") {
  Fixture f;
  const json body{
      {"username", "a"}, {"email", "a@b.c"}, {"password", kPassword}, {"code", "AAAA-AAAA"}};
  const auto post = [&] {
    return f.api.handle("POST", "/api/v1/auth/setup", body.dump(),
                        {.origin = "http://s", .host = "s", .peer = "10.0.0.1"});
  };
  for (int i = 0; i < 5; ++i) CHECK(post().status == 403);
  CHECK(post().status == 429);
}

TEST_CASE("auth: account edits need the current password; a new one logs out other sessions",
          "[auth]") {
  Fixture f;
  f.auth.set_password(kPassword);
  const auto mine = cookie_of(f.login(kPassword, "10.0.0.1"));
  const auto other = cookie_of(f.login(kPassword, "10.0.0.2"));
  const auto patch = [&](json body) {
    return f.api.handle(
        "PATCH", "/api/v1/auth/me", body.dump(),
        {.cookie = mine, .origin = "http://sutra.test", .host = "sutra.test", .peer = "10.0.0.1"});
  };
  json edit{{"username", "parth"}, {"email", "p@example.com"}, {"currentPassword", "nope-nope"}};
  CHECK(patch(edit).status == 403);
  edit["currentPassword"] = kPassword;
  edit["email"] = "bad";
  CHECK(patch(edit).status == 400);
  edit["email"] = "p@example.com";
  REQUIRE(patch(edit).status == 204);  // no new password: every session stays
  CHECK(f.api.handle("GET", "/api/v1/auth/me", "", {.cookie = other}).body ==
        json{{"name", "parth"}, {"email", "p@example.com"}}.dump());

  edit["newPassword"] = "a-new-password";
  const auto r = patch(edit);
  REQUIRE(r.status == 204);
  CHECK(f.api.handle("GET", "/api/v1/auth/me", "", {.cookie = other}).status == 401);
  CHECK(f.api.handle("GET", "/api/v1/auth/me", "", {.cookie = cookie_of(r)}).status == 200);
  CHECK(f.login(kPassword, "10.0.0.3").status == 401);
  CHECK(f.login("a-new-password", "10.0.0.4").status == 204);
}

TEST_CASE("auth: a reset token works once, expires, and logs out every session", "[auth]") {
  Fixture f;
  f.auth.set_password(kPassword);
  f.writer
      .submit([](sutra::storage::Connection& c) {
        c.exec("UPDATE users SET email = 'Admin@Example.com' WHERE id = 1");
      })
      .get();
  const auto who = [](std::string peer) {
    return Caller{.origin = "http://sutra.test", .host = "sutra.test", .peer = std::move(peer)};
  };
  const auto old_session = cookie_of(f.login(kPassword));
  // Email off: the endpoint says so, and the login page hides the link.
  CHECK(f.api.handle("POST", "/api/v1/auth/forgot", R"({"email":"admin@example.com"})", who("a"))
            .status == 503);
  CHECK(json::parse(f.api.handle("GET", "/api/v1/auth/status", "").body)["emailReset"] == false);

  std::string token;
  CHECK(f.auth.forgot(who("b"), "someone@else.com", token).status == 0);
  CHECK(token.empty());  // same answer, no token
  CHECK(f.auth.forgot(who("b"), "admin@EXAMPLE.com", token).status == 0);
  REQUIRE(token.size() == 64);
  {  // only the hash is stored
    auto r = f.db.read();
    auto s = r->query("SELECT hash FROM password_resets");
    REQUIRE(s.step());
    CHECK(s.text(0) != token);
  }

  CHECK_THROWS_AS(f.auth.reset(who("c"), token, "short"), std::invalid_argument);
  const auto ok = f.auth.reset(who("c"), token, "a brand new password");
  CHECK(ok.status == 0);
  CHECK_FALSE(ok.set_cookie.empty());
  CHECK(f.api.handle("GET", "/api/v1/auth/me", "", {.cookie = old_session}).status == 401);
  CHECK(f.auth.reset(who("c"), token, "another password!").status == 403);  // single use
  CHECK(f.login("a brand new password", "10.0.0.9").status == 204);

  f.auth.forgot(who("d"), "admin@example.com", token);
  f.writer
      .submit([](sutra::storage::Connection& c) {
        c.exec("UPDATE password_resets SET expires_at = '2000-01-01T00:00:00.000Z'");
      })
      .get();
  CHECK(f.auth.reset(who("d"), token, "a third password").status == 403);  // expired
}

#include "server/mail.hpp"

TEST_CASE("mail: headers refuse line breaks; the body uses CRLF", "[auth]") {
  using sutra::server::mime;
  CHECK_THROWS_AS(
      mime({.from = "a@b.c", .to = "x@y.z\r\nBcc: evil@e.vil", .subject = "", .text = ""}),
      std::invalid_argument);
  const auto m = mime({.from = "a@b.c", .to = "x@y.z", .subject = "Hi", .text = "one\ntwo"});
  CHECK(m.find("\r\nTo: x@y.z\r\nSubject: Hi\r\n") != std::string::npos);
  CHECK(m.ends_with("\r\n\r\none\r\ntwo\r\n"));
}
