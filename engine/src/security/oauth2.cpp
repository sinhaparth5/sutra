#include "security/oauth2.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <stdexcept>
#include <vector>

#include "core/log.hpp"
#include "core/nodes.hpp"
#include "security/vault.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::security {
namespace {

using json = nlohmann::json;

std::int64_t now_s() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// Missing token, or expiresAt (unix seconds) within 60 s. An unparsable expiresAt counts as due.
bool expiring(const json& d) {
  if (d.value("accessToken", "").empty()) return true;
  const auto at = d.value("expiresAt", "");
  if (at.empty()) return false;
  std::int64_t t = 0;
  std::from_chars(at.data(), at.data() + at.size(), t);
  return t - now_s() < 60;
}

std::string base64url(const unsigned char* p, std::size_t n) {
  std::string out(4 * ((n + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()), p, static_cast<int>(n));
  while (!out.empty() && out.back() == '=') out.pop_back();
  for (auto& c : out) c = c == '+' ? '-' : c == '/' ? '_' : c;
  return out;
}

std::string random_token() {
  unsigned char b[32];
  if (RAND_bytes(b, sizeof b) != 1) throw std::runtime_error("RAND_bytes failed");
  return base64url(b, sizeof b);
}

std::string pct(std::string_view s) {
  std::string out;
  for (const char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if (std::isalnum(u) || std::string_view{"-._~"}.contains(c))
      out += c;
    else
      out += std::format("%{:02X}", u);
  }
  return out;
}

}  // namespace

json OAuth2::load(const std::string& id) {
  auto r = db_.read();
  auto c = load_credential(*r, key_, id);
  if (c["type"] != "google") return c;
  // ponytail: the first googleApp credential is the instance app; one per instance.
  auto q = r->query("SELECT id FROM credentials WHERE type = 'googleApp' LIMIT 1");
  if (!q.step())
    throw std::invalid_argument("Google is not set up: add the OAuth client in Settings > Google");
  const auto app = load_credential(*r, key_, std::string{q.text(0)})["data"];
  auto& d = c["data"];
  d["clientId"] = app.value("clientId", "");
  d["clientSecret"] = app.value("clientSecret", "");
  d["authUrl"] = google.auth;
  d["tokenUrl"] = google.token;
  return c;
}

void OAuth2::save(const std::string& id, const std::string& type, json data) {
  if (type == "google")  // the instance app's, filled in by load
    for (const auto* k : {"clientId", "clientSecret", "authUrl", "tokenUrl"}) data.erase(k);
  const auto s = seal(key_, credential_aad(id, type), data.dump());
  writer_
      .submit([&](storage::Connection& c) {
        c.query(
             "UPDATE credentials SET key_id = ?, ciphertext = ?, iv = ?, tag = ?, updated_at = "
             "strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE id = ?")
            .bind(key_.id(), std::span{s.ciphertext}, std::span{s.iv}, std::span{s.tag}, id)
            .run();
      })
      .get();
}

void OAuth2::token_request(json& data, json form) {
  form["client_id"] = data.value("clientId", "");
  // ponytail: client_secret_post only; add client_secret_basic for providers that refuse it.
  if (const auto s = data.value("clientSecret", ""); !s.empty()) form["client_secret"] = s;
  json t;
  try {
    // ponytail: not cancellable; the 30 s timeout bounds it.
    t = http_fetch({{"method", "POST"},
                    {"url", data.value("tokenUrl", "")},
                    {"headers", {{"Accept", "application/json"}}},
                    {"bodyType", "form-urlencoded"},
                    {"body", form},
                    {"timeoutMs", 30'000}});
  } catch (const std::exception& e) {
    throw std::runtime_error(std::string{"OAUTH_REFRESH_FAILED: "} + e.what());
  }
  if (!t.contains("access_token") || !t["access_token"].is_string())
    throw std::runtime_error("OAUTH_REFRESH_FAILED: token response has no access_token");
  data["accessToken"] = t["access_token"];
  if (t.contains("refresh_token") && t["refresh_token"].is_string())
    data["refreshToken"] = t["refresh_token"];
  data["expiresAt"] = t.contains("expires_in") && t["expires_in"].is_number()
                          ? std::to_string(now_s() + t["expires_in"].get<std::int64_t>())
                          : "";
}

json OAuth2::credential(const std::string& id, std::string_view rejected) {
  const auto due = [&](const json& c) {
    const auto& d = c["data"];
    return expiring(d) || (!rejected.empty() && d.value("accessToken", "") == rejected);
  };
  auto c = load(id);
  if (!oauth_type(c["type"].get<std::string>()) || !due(c)) return c;

  std::promise<json> p;
  std::shared_future<json> f;
  bool leader = false;
  {
    const std::scoped_lock lock{mu_};
    auto [it, fresh] = inflight_.try_emplace(id);
    if (fresh) it->second = p.get_future().share();
    f = it->second;
    leader = fresh;
  }
  if (leader) {
    try {
      c = load(id);  // a refresh that finished just before this one started
      if (due(c)) {
        auto& d = c["data"];
        if (d.value("grantType", "") == "client_credentials") {
          json form{{"grant_type", "client_credentials"}};
          if (const auto s = d.value("scope", ""); !s.empty()) form["scope"] = s;
          token_request(d, std::move(form));
        } else if (const auto r = d.value("refreshToken", ""); !r.empty()) {
          token_request(d, {{"grant_type", "refresh_token"}, {"refresh_token", r}});
        } else {
          throw std::runtime_error(
              "OAUTH_REFRESH_FAILED: no refresh token; connect the credential again");
        }
        save(id, c["type"], d);  // persisted before any waiter sees the new token
      }
      p.set_value(c);
    } catch (const std::exception& e) {
      // Pass the message, not the exception: one exception object rethrown on
      // ten threads is a data race on its refcount (TSAN), so each waiter throws its own.
      p.set_value(json{{"refreshError", e.what()}});
    } catch (...) {
      p.set_value(json{{"refreshError", "OAUTH_REFRESH_FAILED: unknown error"}});
    }
    const std::scoped_lock lock{mu_};
    inflight_.erase(id);
  }
  auto r = f.get();
  if (r.contains("refreshError")) throw std::runtime_error(r["refreshError"].get<std::string>());
  return r;
}

std::string OAuth2::auth_url(const std::string& id, const std::string& redirect_uri) {
  const auto c = load(id);
  const std::string type = c["type"];
  if (!oauth_type(type)) throw std::invalid_argument("not an oauth2 credential");
  const auto& d = c["data"];
  const auto base = d.value("authUrl", "");
  if (base.empty()) throw std::invalid_argument("the credential has no authUrl");

  const auto state = random_token(), verifier = random_token();
  unsigned char digest[32];
  unsigned len = 0;
  EVP_Digest(verifier.data(), verifier.size(), digest, &len, EVP_sha256(), nullptr);
  {
    const std::scoped_lock lock{mu_};
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(pending_, [&](const auto& kv) { return kv.second.expires < now; });
    pending_[state] = {id, verifier, redirect_uri, now + std::chrono::minutes{10}};
  }
  auto url = base + (base.find('?') == std::string::npos ? "?" : "&") +
             "response_type=code&client_id=" + pct(d.value("clientId", "")) +
             "&redirect_uri=" + pct(redirect_uri) + "&state=" + state +
             "&code_challenge=" + base64url(digest, len) + "&code_challenge_method=S256";
  if (type == "google")  // a refresh token every time; added scopes keep the earlier ones
    return url + "&access_type=offline&prompt=consent&include_granted_scopes=true&scope=" +
           pct("openid email " + d.value("scope", ""));
  if (const auto s = d.value("scope", ""); !s.empty()) url += "&scope=" + pct(s);
  return url;
}

std::string OAuth2::callback(const std::string& state, const std::string& code) {
  Pending p;
  {
    const std::scoped_lock lock{mu_};
    const auto it = pending_.find(state);
    if (it == pending_.end() || it->second.expires < std::chrono::steady_clock::now())
      throw std::invalid_argument("unknown or expired state: start the connection again");
    p = std::move(it->second);
    pending_.erase(it);  // single use
  }
  auto c = load(p.id);
  token_request(c["data"], {{"grant_type", "authorization_code"},
                            {"code", code},
                            {"redirect_uri", p.redirect_uri},
                            {"code_verifier", p.verifier}});
  if (c["type"] == "google") {  // the account it connected, shown in the UI
    try {
      const auto u =
          http_fetch({{"url", google.userinfo},
                      {"headers",
                       {{"Authorization", "Bearer " + c["data"].value("accessToken", "")}}},
                      {"timeoutMs", 30'000}});
      if (u.contains("email") && u["email"].is_string()) c["data"]["email"] = u["email"];
    } catch (const std::exception& e) {
      log::warn("google userinfo: {}", e.what());
    }
  }
  save(p.id, c["type"], c["data"]);
  return c["name"];
}

void OAuth2::revoke(const std::string& id) {
  json c;
  try {
    auto r = db_.read();
    c = load_credential(*r, key_, id);  // Google's revoke needs only the token
  } catch (const std::exception&) {
    return;  // missing or undecryptable: the delete reports that
  }
  if (c["type"] != "google") return;
  try {
    const auto& d = c["data"];
    const auto t = d.value("refreshToken", "").empty() ? d.value("accessToken", "")
                                                       : d.value("refreshToken", "");
    if (t.empty()) return;
    http_fetch({{"method", "POST"},
                {"url", google.revoke},
                {"bodyType", "form-urlencoded"},
                {"body", {{"token", t}}},
                {"timeoutMs", 30'000}});
  } catch (const std::exception& e) {
    log::warn("google revoke {}: {}", id, e.what());
  }
}

}  // namespace sutra::security
