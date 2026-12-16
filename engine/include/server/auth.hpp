#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sutra::storage {
class Connection;
class Database;
class Writer;
}  // namespace sutra::storage

namespace sutra::server {

// What one request presents, as the HTTP layer saw it.
struct Caller {
  std::string_view authorization;  // Authorization header
  std::string_view cookie;         // Cookie header
  std::string_view origin, host;   // Origin and Host headers
  std::string peer;                // socket address
  std::string_view forwarded_for;  // X-Forwarded-For
  std::string_view proxy_user;     // the --trust-proxy-auth header's value
};

// Single-user auth (#69): one admin password (argon2id), cookie sessions with sliding expiry, API
// tokens for scripts, and an optional trusted reverse-proxy header. Only hashes are stored:
// argon2id for the password, SHA-256 for session ids and tokens (both 256-bit random).
class Auth {
 public:
  struct Options {
    std::string proxy_header;                 // --trust-proxy-auth; empty = off
    std::vector<std::string> trusted_proxies;  // CIDRs; the header and X-Forwarded-For count only from these
    std::chrono::hours session_ttl{24 * 7};
  };
  struct Result {
    unsigned status = 0;     // 0 = ok, else 401 / 403 / 429
    std::string message;     // when status != 0
    std::string set_cookie;  // a Set-Cookie value to send back, or empty
    int retry_after = 0;     // seconds, with 429
  };

  // Throws std::invalid_argument on a malformed CIDR.
  Auth(storage::Database& db, storage::Writer& writer, Options opts);
  Auth(storage::Database& db, storage::Writer& writer);

  // Boot: creates or replaces the admin password (a change logs out every session). Throws
  // std::invalid_argument under 8 characters.
  void set_password(std::string_view password);
  bool has_password();
  // Auth applies once a password exists or a proxy header is configured.
  bool enabled() const { return enabled_; }
  const std::string& proxy_header() const { return opts_.proxy_header; }

  // A request to /api/v1 (or the /ws upgrade). unsafe: a state-changing method or a WebSocket,
  // which then must come from the page's own Origin unless it carries a bearer token.
  Result check(const Caller& c, bool unsafe);
  // POST /auth/login {"password"}. Rate limited per client IP before the hash is checked.
  Result login(const Caller& c, std::string_view password);
  // POST /auth/logout: deletes the cookie's session; the Set-Cookie clears it.
  Result logout(const Caller& c);

  // `sutra token`: directly on the database, so revoking takes effect on the server's next request.
  static std::pair<std::string, std::string> create_token(storage::Connection& c,
                                                          std::string_view name);  // {id, token}
  static bool revoke_token(storage::Connection& c, std::string_view id);
  static std::vector<std::string> list_tokens(storage::Connection& c);  // "id\tname\tcreated_at"

  // Exposed for the self-check test.
  static std::string hash_password(std::string_view password);
  static bool verify_password(std::string_view password, std::string_view stored);

 private:
  std::string client_ip(const Caller& c) const;
  bool trusted(const std::string& peer) const;
  bool same_origin(const Caller& c) const;
  std::string cookie(const std::string& value, bool secure, std::chrono::seconds max_age) const;

  storage::Database& db_;
  storage::Writer& writer_;
  Options opts_;
  bool enabled_ = false;

  struct Fails {
    int n = 0;
    std::chrono::steady_clock::time_point last;
  };
  std::mutex mu_;
  std::unordered_map<std::string, Fails> fails_;  // by client IP
};

}  // namespace sutra::server
