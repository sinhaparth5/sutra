#include "server/mail.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <chrono>
#include <cstring>
#include <format>
#include <memory>
#include <stdexcept>

#include "core/nodes.hpp"

namespace sutra::server {

std::string mime(const Mail& m) {
  for (const auto* h : {&m.from, &m.to, &m.subject})
    if (h->find_first_of("\r\n") != std::string::npos)
      throw std::invalid_argument("mail header holds a line break");
  std::string body;
  for (const char c : m.text) body += c == '\n' ? "\r\n" : std::string(1, c);
  return std::format(
      "Date: {:%a, %d %b %Y %H:%M:%S} +0000\r\nFrom: {}\r\nTo: {}\r\nSubject: {}\r\n"
      "MIME-Version: 1.0\r\nContent-Type: text/plain; charset=utf-8\r\n"
      "Content-Transfer-Encoding: 8bit\r\n\r\n{}\r\n",
      std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()), m.from, m.to,
      m.subject, body);
}

namespace {

void gmail(const nlohmann::json& d, const std::string& msg) {
  std::string raw(4 * ((msg.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(raw.data()),
                  reinterpret_cast<const unsigned char*>(msg.data()), static_cast<int>(msg.size()));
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
  const auto from = "<" + m.from + ">";
  std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> rcpt{
      curl_slist_append(nullptr, ("<" + m.to + ">").c_str()), curl_slist_free_all};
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
    throw std::runtime_error(std::format("smtp {}: {}", url, *err ? err : curl_easy_strerror(rc)));
}

}  // namespace

void send_mail(const nlohmann::json& credential, const Mail& m) {
  const auto msg = mime(m);
  const auto type = credential.value("type", "");
  if (type == "smtp") return smtp(credential["data"], m, msg);
  if (type == "oauth2") return gmail(credential["data"], msg);
  throw std::runtime_error("email needs an smtp or oauth2 credential, not " + type);
}

}  // namespace sutra::server
