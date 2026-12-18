// /settings/email and POST /auth/forgot (#71): the email sender for password reset links.
// /settings/alerts (#87): failure alerts.
#include <string>

#include "api_internal.hpp"
#include "security/oauth2.hpp"
#include "security/vault.hpp"
#include "server/mail.hpp"

namespace sutra::server {

using namespace detail;

namespace {
constexpr const char* kKeys[][2] = {
    {"credentialId", "email.credential"}, {"from", "email.from"}, {"baseUrl", "email.url"}};
}  // namespace

json Api::email_settings() {
  json out = json::object();
  auto r = db_.read();
  for (const auto& [field, key] : kKeys) {
    auto s = r->query("SELECT value FROM settings WHERE key = ?");
    s.bind(std::string{key});
    out[field] = s.step() ? std::string{s.text(0)} : "";
  }
  return out;
}

void Api::send_email(const std::string& to, const std::string& subject, const std::string& text) {
  send_configured_mail(db_, oauth_, to, subject, text);
}

ApiResponse Api::get_email_settings(const Req&) { return reply(email_settings()); }

// {credentialId, from, baseUrl}; an empty credentialId turns email off.
ApiResponse Api::put_email_settings(const Req& rq) {
  const auto b = parse_body(rq.body);
  json v = json::object();
  for (const auto& [field, key] : kKeys) {
    if (!b.contains(field) || !b[field].is_string())
      throw HttpError{400, "bad_request", std::string{"\""} + field + "\" must be a string"};
    v[field] = b[field];
  }
  const std::string id = v["credentialId"], from = v["from"], url = v["baseUrl"];
  if (!id.empty()) {
    json c;
    try {
      auto r = db_.read();
      c = security::load_credential(*r, vault_key(), id);
    } catch (const security::DecryptError&) {
      throw;
    } catch (const std::runtime_error&) {
      throw not_found("credential");
    }
    if (c["type"] != "smtp" && !security::oauth_type(c["type"].get<std::string>()))
      throw HttpError{400, "bad_request", "the credential must be of type smtp, google or oauth2"};
    const auto at = from.find('@');
    if (at == from.npos || at == 0 || from.find_first_of(" <>\r\n") != from.npos)
      throw HttpError{400, "bad_request", "\"from\" must be an email address"};
    // Links are built from this, never from the request's Host, so a forged Host cannot point a
    // reset link at another site.
    if (!url.starts_with("http://") && !url.starts_with("https://"))
      throw HttpError{400, "bad_request", "\"baseUrl\" must start with http:// or https://"};
  }
  writer_
      .submit([&](storage::Connection& w) {
        for (const auto& [field, key] : kKeys)
          w.query(
               "INSERT INTO settings(key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET "
               "value = excluded.value")
              .bind(std::string{key}, v[field].get<std::string>())
              .run();
      })
      .get();
  return reply(email_settings());
}

// Sends a test message to the account's address -> {ok, message}.
ApiResponse Api::test_email(const Req&) {
  const auto to = auth_ ? auth_->me().second : "";
  if (to.empty()) throw HttpError{400, "bad_request", "the account has no email address"};
  try {
    send_email(to, "sutra test email",
               "This is a test from sutra. Password reset links will be sent like this one.");
    return reply({{"ok", true}, {"message", "sent to " + to}});
  } catch (const std::exception& e) {
    return reply({{"ok", false}, {"message", e.what()}});
  }
}

Alerts& Api::alerts() const {
  if (!alerts_) throw HttpError{503, "unavailable", "alerts are not available"};
  return *alerts_;
}

ApiResponse Api::get_alert_settings(const Req&) { return reply(alerts().settings()); }

ApiResponse Api::put_alert_settings(const Req& rq) {
  try {
    alerts().save(writer_, parse_body(rq.body));
  } catch (const std::invalid_argument& e) {
    throw HttpError{400, "bad_request", e.what()};
  }
  return reply(alerts().settings());
}

// Sends a sample alert to every channel now -> {ok, message}.
ApiResponse Api::test_alert(const Req&) {
  auto& a = alerts();
  const auto cfg = a.settings();
  if (cfg["email"] == "" && cfg["chatUrl"] == "" && cfg["webhookUrl"] == "")
    throw HttpError{400, "bad_request", "no alert channel is set"};
  std::string failed;
  for (const auto& e : a.test()) failed += (failed.empty() ? "" : "; ") + e;
  return reply({{"ok", failed.empty()}, {"message", failed.empty() ? "test alert sent" : failed}});
}

ApiResponse Api::forgot_password(std::string_view body, const Caller& caller) {
  const auto cfg = email_settings();
  if (!auth_ || cfg["credentialId"] == "")
    throw HttpError{503, "email_not_configured", "password reset by email is not set up"};
  const auto email = parse_body(body).value("email", std::string{});
  std::string token;
  if (auto a = auth_->forgot(caller, email, token); a.status) return denied(a);
  if (token.empty()) return no_content();
  // ponytail: sent inline, so a matching address answers a little slower than a wrong one; move
  // to a background send if that timing ever matters (one account, low value).
  try {
    const std::string base = cfg["baseUrl"];
    send_email(auth_->me().second, "Reset your sutra password",
               "Someone asked to reset the sutra password for this address.\n\n"
               "Open this link within 30 minutes to choose a new one:\n" +
                   base + (base.ends_with('/') ? "" : "/") + "reset?token=" + token +
                   "\n\nIf it wasn't you, ignore this email; your password stays the same.");
  } catch (const std::exception& e) {
    log::error("password reset email not sent: {}", e.what());
  }
  return no_content();
}

}  // namespace sutra::server
