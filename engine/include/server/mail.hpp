#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace sutra::storage {
class Database;
}
namespace sutra::security {
class OAuth2;
}

namespace sutra::server {

struct Attachment {
  std::string file_name, mime_type, base64;  // content already base64-encoded
};

// to, cc and bcc hold comma-separated addresses ("a@b.c, Name <d@e.f>").
struct Mail {
  std::string from, to, subject, text;
  std::string cc{}, bcc{}, reply_to{}, html{}, message_id{};
  std::vector<Attachment> attachments{};
};

// RFC 5322 message with CRLF line ends: text/plain, or multipart when there is html or an
// attachment. Bcc is a header only with `bcc_header` (the Gmail API strips it; SMTP must not see
// it). Throws std::invalid_argument when a header value holds a line break (header injection).
std::string mime(const Mail& m, bool bcc_header = false);

// The bare addresses of a comma-separated list: "Name <a@b.c>, d@e.f" -> {a@b.c, d@e.f}.
std::vector<std::string> addresses(const std::string& list);

// Sends through a credential {type, data} as load_credential returns it:
// - smtp: {host, port, security: starttls (default) | tls | none, user, password}
// - google or oauth2 with a current accessToken: the Gmail API (scope gmail.send); refresh it
// first. Throws std::runtime_error with the server's reason. Returns the Message-ID it sent (made
// up when m.message_id is empty).
std::string send_mail(const nlohmann::json& credential, Mail m);

// Sends through the sender saved by PUT /settings/email (settings email.credential, email.from).
// Throws std::runtime_error when none is set or `oauth` is null.
void send_configured_mail(storage::Database& db, security::OAuth2* oauth, const std::string& to,
                          const std::string& subject, const std::string& text);

}  // namespace sutra::server
