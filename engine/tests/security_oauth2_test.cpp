#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <openssl/evp.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <latch>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <nlohmann/json.hpp>

#include "security/oauth2.hpp"
#include "security/vault.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;
namespace asio = boost::asio;
namespace http = boost::beast::http;
using tcp = asio::ip::tcp;

namespace {

// A token endpoint: counts requests, keeps the last form body, answers `status` + `body` after
// `delay` so concurrent callers overlap.
struct TokenServer {
  unsigned status = 200;
  std::string body = R"({"access_token":"new-tok","refresh_token":"r2","expires_in":3600})";
  std::chrono::milliseconds delay{300};
  std::atomic<int> hits{0};
  std::mutex mu;
  std::string last_form;

  asio::io_context io;
  tcp::acceptor acceptor{io, {asio::ip::make_address("127.0.0.1"), 0}};
  std::atomic<bool> stopping{false};
  std::jthread t{[this] {
    while (true) {
      tcp::socket s{io};
      boost::system::error_code ec;
      acceptor.accept(s, ec);
      if (ec || stopping) return;
      boost::beast::flat_buffer buf;
      http::request<http::string_body> req;
      http::read(s, buf, req, ec);
      ++hits;
      {
        const std::scoped_lock lock{mu};
        last_form = req.body();
      }
      std::this_thread::sleep_for(delay);
      http::response<http::string_body> res{static_cast<http::status>(status), req.version()};
      res.set(http::field::content_type, "application/json");
      res.body() = body;
      res.keep_alive(false);
      res.prepare_payload();
      http::write(s, res, ec);
    }
  }};
  ~TokenServer() {
    stopping = true;
    tcp::socket poke{io};  // unblocks accept
    boost::system::error_code ec;
    poke.connect(acceptor.local_endpoint(), ec);
  }
  std::string url() const {
    return "http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + "/token";
  }
};

struct Fixture {
  fs::path dir =
      fs::temp_directory_path() / ("sutra-oauth2-" + std::to_string(std::random_device{}()));
  sutra::security::MasterKey key = [] {
    std::array<unsigned char, 32> k{};
    k.fill(9);
    return sutra::security::MasterKey{k};
  }();
  sutra::storage::Database db{dir};
  sutra::storage::Writer writer{db.writer()};
  sutra::security::OAuth2 oauth{db, writer, key};
  TokenServer server;

  ~Fixture() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }

  // An oauth2 credential "c1" against the mock token URL, `data` merged over the defaults.
  void add(json data = json::object()) {
    json d{{"clientId", "cid"},
           {"clientSecret", "csec"},
           {"tokenUrl", server.url()},
           {"accessToken", "old"},
           {"refreshToken", "r1"},
           {"expiresAt", "1"},
           {"authUrl", "https://idp.example/authorize?prompt=consent"}};
    d.update(data);
    put("c1", "oauth2", "idp", d);
  }

  void put(const std::string& id, const std::string& type, const std::string& name,
           const json& d) {
    const auto s = sutra::security::seal(key, sutra::security::credential_aad(id, type), d.dump());
    writer
        .submit([&](sutra::storage::Connection& c) {
          c.query(
               "INSERT INTO credentials(id, name, type, key_id, ciphertext, iv, tag) VALUES "
               "(?, ?, ?, ?, ?, ?, ?)")
              .bind(id, name, type, key.id(), std::span{s.ciphertext}, std::span{s.iv},
                    std::span{s.tag})
              .run();
        })
        .get();
  }

  json stored(const std::string& id = "c1") {
    auto r = db.read();
    return sutra::security::load_credential(*r, key, id)["data"];
  }

  // Calls oauth.credential from 10 threads at once; each result is the token or the error.
  std::vector<std::string> ten() {
    std::vector<std::string> got(10);
    std::latch go{10};
    {
      std::vector<std::jthread> ts;
      for (std::size_t i = 0; i < 10; ++i)
        ts.emplace_back([&, i] {
          go.arrive_and_wait();
          try {
            got[i] = oauth.credential("c1")["data"]["accessToken"];
          } catch (const std::exception& e) {
            got[i] = e.what();
          }
        });
    }
    return got;
  }
};

std::string param(const std::string& s, const std::string& name) {
  const auto at = s.find(name + "=");
  if (at == std::string::npos) return "";
  const auto b = at + name.size() + 1;
  return s.substr(b, s.find('&', b) - b);
}

}  // namespace

TEST_CASE("oauth2: 10 threads on an expired token make exactly one refresh", "[security]") {
  Fixture f;
  f.add();
  for (const auto& t : f.ten()) CHECK(t == "new-tok");
  CHECK(f.server.hits == 1);
  CHECK_THAT(f.server.last_form, ContainsSubstring("grant_type=refresh_token"));
  CHECK_THAT(f.server.last_form, ContainsSubstring("refresh_token=r1"));
  const auto d = f.stored();  // persisted before any waiter got it
  CHECK(d["accessToken"] == "new-tok");
  CHECK(d["refreshToken"] == "r2");
  CHECK(std::stoll(d["expiresAt"].get<std::string>()) > 0);

  // Fresh now: no more token calls, until a service rejects the token (401).
  CHECK(f.oauth.credential("c1")["data"]["accessToken"] == "new-tok");
  CHECK(f.server.hits == 1);
  f.server.body = R"({"access_token":"newer"})";
  CHECK(f.oauth.credential("c1", "new-tok")["data"]["accessToken"] == "newer");
  CHECK(f.oauth.credential("c1", "new-tok")["data"]["accessToken"] == "newer");  // already done
  CHECK(f.server.hits == 2);
  CHECK(f.stored()["refreshToken"] == "r2");  // kept when the answer has none
}

TEST_CASE("oauth2: a failed refresh gives every waiter OAUTH_REFRESH_FAILED", "[security]") {
  Fixture f;
  f.add();
  f.server.status = 400;
  f.server.body = R"({"error":"invalid_grant"})";
  for (const auto& t : f.ten()) {
    CHECK_THAT(t, ContainsSubstring("OAUTH_REFRESH_FAILED"));
    CHECK_THAT(t, ContainsSubstring("invalid_grant"));
  }
  CHECK(f.server.hits == 1);
  CHECK(f.stored()["accessToken"] == "old");
}

TEST_CASE("oauth2: client_credentials fetches a token without a refresh token", "[security]") {
  Fixture f;
  f.server.delay = {};
  f.add({{"grantType", "client_credentials"},
         {"accessToken", ""},
         {"refreshToken", ""},
         {"scope", "read write"}});
  CHECK(f.oauth.credential("c1")["data"]["accessToken"] == "new-tok");
  CHECK_THAT(f.server.last_form, ContainsSubstring("grant_type=client_credentials"));
  CHECK_THAT(f.server.last_form, ContainsSubstring("scope=read%20write"));
}

TEST_CASE("oauth2: authorization code with PKCE and a single-use state", "[security]") {
  Fixture f;
  f.server.delay = {};
  f.add({{"accessToken", ""}, {"refreshToken", ""}, {"scope", "repo user"}});
  const auto url = f.oauth.auth_url("c1", "http://localhost:8080/oauth2/callback");
  CHECK(url.starts_with("https://idp.example/authorize?prompt=consent&response_type=code"));
  CHECK_THAT(url, ContainsSubstring("redirect_uri=http%3A%2F%2Flocalhost%3A8080%2Foauth2%2F"));
  CHECK_THAT(url, ContainsSubstring("code_challenge_method=S256"));
  CHECK_THAT(url, ContainsSubstring("scope=repo%20user"));
  const auto state = param(url, "state"), challenge = param(url, "code_challenge");
  REQUIRE(state.size() >= 43);

  CHECK_THROWS_AS(f.oauth.callback("forged", "c0de"), std::invalid_argument);
  CHECK(f.oauth.callback(state, "c0de") == "idp");
  CHECK_THAT(f.server.last_form, ContainsSubstring("grant_type=authorization_code"));
  CHECK_THAT(f.server.last_form, ContainsSubstring("code=c0de"));
  // S256: the challenge is base64url(sha256(verifier)).
  const auto verifier = param(f.server.last_form, "code_verifier");
  unsigned char digest[32];
  unsigned n = 0;
  EVP_Digest(verifier.data(), verifier.size(), digest, &n, EVP_sha256(), nullptr);
  std::string b64(44, '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(b64.data()), digest, 32);
  b64.resize(43);  // drop the '=' pad
  for (auto& c : b64) c = c == '+' ? '-' : c == '/' ? '_' : c;
  CHECK(challenge == b64);
  CHECK(f.stored()["accessToken"] == "new-tok");
  CHECK_THROWS_AS(f.oauth.callback(state, "c0de"), std::invalid_argument);  // single use
}

TEST_CASE("oauth2: a google credential uses the instance's googleApp client", "[security]") {
  Fixture f;
  f.server.delay = {};
  f.server.body =
      R"({"access_token":"g-tok","refresh_token":"gr","expires_in":3600,"email":"me@example.com"})";
  f.oauth.google.token = f.oauth.google.userinfo = f.oauth.google.revoke = f.server.url();
  f.put("g1", "google", "me", {{"scope", "https://www.googleapis.com/auth/gmail.send"}});
  CHECK_THROWS_AS(f.oauth.auth_url("g1", "http://localhost/cb"), std::invalid_argument);

  f.put("app", "googleApp", "Google", {{"clientId", "gid"}, {"clientSecret", "gsec"}});
  const auto url = f.oauth.auth_url("g1", "http://localhost:8080/oauth2/callback");
  CHECK(url.starts_with(
      "https://accounts.google.com/o/oauth2/v2/auth?response_type=code&client_id=gid&"));
  CHECK_THAT(url, ContainsSubstring("&access_type=offline&prompt=consent&include_granted_scopes="
                                    "true&scope=openid%20email%20https%3A%2F%2Fwww.googleapis."
                                    "com%2Fauth%2Fgmail.send"));
  CHECK(f.oauth.callback(param(url, "state"), "c0de") == "me");
  CHECK(f.server.hits == 2);  // token, then userinfo
  auto d = f.stored("g1");
  CHECK(d["email"] == "me@example.com");
  CHECK(d["accessToken"] == "g-tok");
  CHECK_FALSE(d.contains("clientSecret"));  // the app's, never copied in

  CHECK(f.oauth.credential("g1", "g-tok")["data"]["accessToken"] == "g-tok");  // a 401: refresh
  CHECK_THAT(f.server.last_form, ContainsSubstring("client_secret=gsec"));
  CHECK_THAT(f.server.last_form, ContainsSubstring("refresh_token=gr"));
  CHECK_FALSE(f.stored("g1").contains("clientId"));

  f.oauth.revoke("g1");
  CHECK(f.server.last_form == "token=gr");
}
