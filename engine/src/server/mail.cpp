#include "server/mail.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <format>
#include <memory>
#include <stdexcept>

#include "core/nodes.hpp"
#include "core/uuid.hpp"
#include "security/oauth2.hpp"
#include "storage/db.hpp"

namespace sutra::server {

constexpr std::size_t kMaxBytes = 25u << 20;  // Gmail's limit; most SMTP servers are lower

namespace {

std::string b64(std::string_view s) {
  std::string out(4 * ((s.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                  reinterpret_cast<const unsigned char*>(s.data()), static_cast<int>(s.size()));
  return out;
}

std::string crlf(const std::string& s) {
  std::string o;
  for (const char c : s)
    if (c == '\n')
      o += "\r\n";
    else if (c != '\r')
      o += c;
  return o;
}

// RFC 2047 for non-ASCII header text.
std::string encoded(const std::string& s) {
  return std::ranges::any_of(s, [](char c) { return static_cast<unsigned char>(c) >= 0x80; })
             ? "=?UTF-8?B?" + b64(s) + "?="
             : s;
}

std::string text_part(std::string_view type, const std::string& body) {
  return std::format(
      "Content-Type: {}; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n{}\r\n", type,
      crlf(body));
}

std::string multipart(std::string_view sub, const std::vector<std::string>& parts) {
  const auto b = "sutra-" + uuid_v7();
  auto out = std::format("Content-Type: multipart/{}; boundary=\"{}\"\r\n\r\n", sub, b);
  for (const auto& p : parts) out += "--" + b + "\r\n" + p;
  return out + "--" + b + "--\r\n";
}

std::string attachment_part(const Attachment& a) {
  if (a.file_name.find_first_of("\r\n\"") != std::string::npos ||
      a.mime_type.find_first_of("\r\n") != std::string::npos)
    throw std::invalid_argument("attachment name or type holds a quote or line break");
  std::string data;
  for (const char c : a.base64) {
    if (std::isspace(static_cast<unsigned char>(c))) continue;
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '/' && c != '=')
      throw std::invalid_argument("attachment " + a.file_name + ": content must be base64");
    data += c;
  }
  std::string wrapped;
  for (std::size_t i = 0; i < data.size(); i += 76) wrapped += data.substr(i, 76) + "\r\n";
  return std::format(
      "Content-Type: {}; name=\"{}\"\r\nContent-Disposition: attachment; filename=\"{}\"\r\n"
      "Content-Transfer-Encoding: base64\r\n\r\n{}",
      a.mime_type.empty() ? "application/octet-stream" : a.mime_type, a.file_name, a.file_name,
      wrapped);
}

}  // namespace

std::vector<std::string> addresses(const std::string& list) {
  // ponytail: splits on every comma, so a quoted display name holding one ("Doe, J") breaks.
  std::vector<std::string> out;
  for (std::size_t at = 0; at <= list.size();) {
    auto end = list.find(',', at);
    if (end == std::string::npos) end = list.size();
    auto a = list.substr(at, end - at);
    if (const auto l = a.find('<'); l != std::string::npos)
      a = a.substr(l + 1, a.find('>', l) - l - 1);
    const auto b = a.find_first_not_of(" \t"), e = a.find_last_not_of(" \t");
    if (b != std::string::npos) out.push_back(a.substr(b, e - b + 1));
    at = end + 1;
  }
  return out;
}

std::string mime(const Mail& m, bool bcc_header) {
  for (const auto* h : {&m.from, &m.to, &m.subject, &m.cc, &m.bcc, &m.reply_to, &m.message_id})
    if (h->find_first_of("\r\n") != std::string::npos)
      throw std::invalid_argument("mail header holds a line break");
  auto out =
      std::format("Date: {:%a, %d %b %Y %H:%M:%S} +0000\r\nFrom: {}\r\nTo: {}\r\nSubject: {}\r\n",
                  std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()),
                  m.from, m.to, encoded(m.subject));
  if (!m.cc.empty()) out += "Cc: " + m.cc + "\r\n";
  if (bcc_header && !m.bcc.empty()) out += "Bcc: " + m.bcc + "\r\n";
  if (!m.reply_to.empty()) out += "Reply-To: " + m.reply_to + "\r\n";
  if (!m.message_id.empty()) out += "Message-ID: " + m.message_id + "\r\n";
  out += "MIME-Version: 1.0\r\n";

  auto body = m.html.empty()   ? text_part("text/plain", m.text)
              : m.text.empty() ? text_part("text/html", m.html)
                               : multipart("alternative", {text_part("text/plain", m.text),
                                                           text_part("text/html", m.html)});
  if (!m.attachments.empty()) {
    std::vector<std::string> parts{std::move(body)};
    for (const auto& a : m.attachments) parts.push_back(attachment_part(a));
    body = multipart("mixed", parts);
  }
  return out + body;
}

namespace {

void gmail(const nlohmann::json& d, const std::string& msg) {
  auto raw = b64(msg);
  for (auto& c : raw) c = c == '+' ? '-' : c == '/' ? '_' : c;  // base64url, padding kept
  http_fetch({{"method", "POST"},
              {"url", "https://gmail.googleapis.com/gmail/v1/users/me/messages/send"},
              {"headers", {{"Authorization", "Bearer " + d.value("accessToken", "")}}},
              {"bodyType", "json"},
              {"body", {{"raw", raw}}},
              {"timeoutMs", 30'000}});
}

void smtp(const nlohmann::json& d, const Mail& m, const std::string& msg) {
  const auto host = d.value("host", ""), sec = d.value("security", "starttls");
  if (host.empty()) throw std::runtime_error("the smtp credential has no host");
  if (sec != "starttls" && sec != "tls" && sec != "none")
    throw std::runtime_error("smtp security must be starttls, tls or none");
  auto port = d.value("port", "");
  if (port.empty()) port = sec == "tls" ? "465" : "587";

  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> h{curl_easy_init(), curl_easy_cleanup};
  if (!h) throw std::runtime_error("curl_easy_init failed");
  const auto url = std::format("{}://{}:{}", sec == "tls" ? "smtps" : "smtp", host, port);
  const auto senders = addresses(m.from);
  if (senders.empty()) throw std::runtime_error("email needs a from address");
  const auto from = "<" + senders[0] + ">";
  std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> rcpt{nullptr, curl_slist_free_all};
  for (const auto* list : {&m.to, &m.cc, &m.bcc})
    for (const auto& a : addresses(*list))
      rcpt.reset(curl_slist_append(rcpt.release(), ("<" + a + ">").c_str()));
  if (!rcpt) throw std::runtime_error("email needs at least one recipient");
  struct Src {
    const std::string& s;
    std::size_t at = 0;
  } src{msg};
  char err[CURL_ERROR_SIZE] = {};
  auto* e = h.get();
  curl_easy_setopt(e, CURLOPT_URL, url.c_str());
  if (sec == "starttls") curl_easy_setopt(e, CURLOPT_USE_SSL, static_cast<long>(CURLUSESSL_ALL));
  if (const auto u = d.value("user", ""); !u.empty()) {
    curl_easy_setopt(e, CURLOPT_USERNAME, u.c_str());
    curl_easy_setopt(e, CURLOPT_PASSWORD, d.value("password", "").c_str());
  }
  curl_easy_setopt(e, CURLOPT_MAIL_FROM, from.c_str());
  curl_easy_setopt(e, CURLOPT_MAIL_RCPT, rcpt.get());
  curl_easy_setopt(e, CURLOPT_UPLOAD, 1L);
  curl_easy_setopt(e, CURLOPT_READDATA, &src);
  curl_easy_setopt(
      e, CURLOPT_READFUNCTION, +[](char* buf, size_t sz, size_t n, void* p) {
        auto& s = *static_cast<Src*>(p);
        const auto k = std::min(sz * n, s.s.size() - s.at);
        std::memcpy(buf, s.s.data() + s.at, k);
        s.at += k;
        return k;
      });
  curl_easy_setopt(e, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(e, CURLOPT_ERRORBUFFER, err);
  if (const auto rc = curl_easy_perform(e); rc != CURLE_OK)
    throw std::runtime_error(std::format("smtp {}: {}{}", url,
                                         rc == CURLE_LOGIN_DENIED ? "authentication failed: " : "",
                                         *err ? err : curl_easy_strerror(rc)));
}

}  // namespace

std::string send_mail(const nlohmann::json& credential, Mail m) {
  if (m.message_id.empty()) {
    const auto from = addresses(m.from);
    const auto at = from.empty() ? std::string::npos : from[0].rfind('@');
    m.message_id = std::format("<{}@{}>", uuid_v7(),
                               at == std::string::npos ? "sutra.local" : from[0].substr(at + 1));
  }
  const auto type = credential.value("type", "");
  const bool api = security::oauth_type(type);
  if (type != "smtp" && !api)
    throw std::runtime_error("email needs an smtp, google or oauth2 credential, not " + type);
  const auto msg = mime(m, api);
  if (msg.size() > kMaxBytes)
    throw std::runtime_error(
        std::format("the message is {} bytes; the limit is {} (25 MB)", msg.size(), kMaxBytes));
  if (type == "smtp")
    smtp(credential["data"], m, msg);
  else
    gmail(credential["data"], msg);
  return m.message_id;
}

void send_configured_mail(storage::Database& db, security::OAuth2* oauth, const std::string& to,
                          const std::string& subject, const std::string& text) {
  std::string id, from;
  {
    auto r = db.read();
    auto s =
        r->query("SELECT key, value FROM settings WHERE key IN ('email.credential', 'email.from')");
    while (s.step()) (s.text(0) == "email.credential" ? id : from) = s.text(1);
  }
  if (id.empty()) throw std::runtime_error("no email sender is set up");
  if (!oauth) throw std::runtime_error("the credential vault is not available");
  // credential() is load_credential, plus a token refresh for oauth2.
  send_mail(oauth->credential(id), {.from = from, .to = to, .subject = subject, .text = text});
}

}  // namespace sutra::server
