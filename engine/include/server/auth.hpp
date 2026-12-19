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

// Single-user auth (#69, #70): one admin account (argon2id password), cookie sessions with sliding
// expiry, API tokens for scripts, and an optional trusted reverse-proxy header. Only hashes are
// stored: argon2id for the password, SHA-256 for session ids and tokens (both 256-bit random).
// Until the account exists the API is in setup mode: only /auth/status and /auth/setup answer, and
// setup needs the one-time code printed in the server log, so whoever reaches the port first
// cannot claim the instance.
class Auth {
 public:
  struct Options {
    std::string proxy_header;  // --trust-proxy-auth; empty = off
    std::vector<std::string>
        trusted_proxies;  // CIDRs; the header and X-Forwarded-For count only from these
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

  // SUTRA_ADMIN_PASSWORD: creates the account as "admin" or replaces its password (a change logs
  // out every session). Throws std::invalid_argument under 8 characters.
  void set_password(std::string_view password);
  bool has_password();
  // No account yet: the code /auth/setup wants (XXXX-XXXX), else empty.
  std::string setup_code();
  const std::string& proxy_header() const { return opts_.proxy_header; }

  // A request to /api/v1 (or the /ws upgrade). unsafe: a state-changing method or a WebSocket,
  // which then must come from the page's own Origin unless it carries a bearer token.
  Result check(const Caller& c, bool unsafe);
  // POST /auth/login {"username", "password"}; username matches the name or the email and may be
  // empty (one account). Rate limited per client IP before the hash is checked.
  Result login(const Caller& c, std::string_view username, std::string_view password);
  // POST /auth/setup: creates the account and logs in. 409 once it exists; 403 on a wrong code
  // (rate limited like login); throws std::invalid_argument on a bad name, email or password.
  Result setup(const Caller& c, std::string_view name, std::string_view email,
               std::string_view password, std::string_view code);
  // GET /auth/me: {name, email} of the account; empty name in setup mode.
  std::pair<std::string, std::string> me();
  // PATCH /auth/me: change name and email, and the password when new_password is not empty.
  // Needs the current password (403, rate limited like login); a new password logs out every other
  // session and the Result carries a fresh cookie. Throws std::invalid_argument like setup.
  Result update_account(const Caller& c, std::string_view name, std::string_view email,
                        std::string_view current, std::string_view new_password);
  // POST /auth/forgot: when `email` is the account's address, stores a new reset token (SHA-256
  // only, single use, 30 minutes) and returns it in `token`; otherwise `token` stays empty and the
  // Result is the same, so the reply does not tell addresses apart. 429 per client IP like login;
  // per address, extra requests are dropped silently.
  Result forgot(const Caller& c, std::string_view email, std::string& token);
  // POST /auth/reset: sets the password with a token from forgot, logs out every session and logs
  // this one in. 403 on an unknown, used or expired token; throws std::invalid_argument under 8.
  Result reset(const Caller& c, std::string_view token, std::string_view password);
  // POST /auth/logout: deletes the cookie's session; the Set-Cookie clears it.
  Result logout(const Caller& c);

  // `sutra token`: directly on the database, so revoking takes effect on the server's next request.
  // scope "api" works for /api/v1, "mcp" only for /mcp. Returns {id, token}.
  static std::pair<std::string, std::string> create_token(storage::Connection& c,
                                                          std::string_view name,
                                                          std::string_view scope = "api");
  static bool token_ok(storage::Connection& c, std::string_view token, std::string_view scope);
  static bool revoke_token(storage::Connection& c, std::string_view id);
  static std::vector<std::string> list_tokens(storage::Connection& c);  // "id\tname\tcreated_at"

  // Exposed for the self-check test.
  static std::string hash_password(std::string_view password);
  static bool verify_password(std::string_view password, std::string_view stored);

  // The peer, or the last X-Forwarded-For hop when the peer is a trusted proxy.
  std::string client_ip(const Caller& c) const;

 private:
  bool trusted(const std::string& peer) const;
  bool same_origin(const Caller& c) const;
  std::string cookie(const std::string& value, bool secure, std::chrono::seconds max_age) const;
  Result throttle(const std::string& ip);  // counts one attempt; a 429 Result when over the limit
  Result new_session(const Caller& c);     // inserts a session; the Result carries its cookie

  storage::Database& db_;
  storage::Writer& writer_;
  Options opts_;

  struct Fails {
    int n = 0;
    std::chrono::steady_clock::time_point last;
  };
  std::mutex mu_;
  std::unordered_map<std::string, Fails> fails_;  // by client IP
  std::string setup_code_;                        // until the account exists
};

}  // namespace sutra::server
