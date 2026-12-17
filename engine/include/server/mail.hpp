#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace sutra::server {

struct Mail {
  std::string from, to, subject, text;
};

// RFC 5322 plain-text message with CRLF line ends. Throws std::invalid_argument when a header
// value holds a line break (header injection).
std::string mime(const Mail& m);

// Sends through a credential {type, data} as load_credential returns it:
// - smtp: {host, port, security: starttls (default) | tls | none, user, password}
// - oauth2 with a current accessToken: the Gmail API (scope gmail.send); refresh it first.
// Throws std::runtime_error with the server's reason.
void send_mail(const nlohmann::json& credential, const Mail& m);

}  // namespace sutra::server
