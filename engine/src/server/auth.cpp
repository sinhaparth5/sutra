#include "server/auth.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/network_v4.hpp>
#include <boost/asio/ip/network_v6.hpp>

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <format>
#include <stdexcept>

#include "core/log.hpp"
#include "core/uuid.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra::server {
namespace {

namespace ip = boost::asio::ip;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kCookie = "sutra_session";
constexpr std::string_view kNow = "strftime('%Y-%m-%dT%H:%M:%fZ', 'now')";
// Login backoff: after kFreeFails failures from one IP, wait 1 min, doubling per further failure.
constexpr int kFreeFails = 5;
// OWASP's argon2id minimum: 19 MiB, 2 passes, 1 lane.
constexpr std::uint32_t kMemKiB = 19456, kPasses = 2;

std::string hex(std::span<const unsigned char> b) {
  std::string out;
  for (const auto c : b) out += std::format("{:02x}", c);
  return out;
}

std::vector<unsigned char> unhex(std::string_view s) {
  std::vector<unsigned char> out;
  for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
    unsigned char c = 0;
    if (std::from_chars(s.data() + i, s.data() + i + 2, c, 16).ptr != s.data() + i + 2) return {};
    out.push_back(c);
  }
  return out;
}

std::string random_hex(std::size_t n) {
  std::vector<unsigned char> b(n);
  if (RAND_bytes(b.data(), static_cast<int>(n)) != 1) throw std::runtime_error("RAND_bytes failed");
  return hex(b);
}

std::string sha256_hex(std::string_view s) {
  std::array<unsigned char, 32> md{};
  unsigned len = 0;
  if (EVP_Digest(s.data(), s.size(), md.data(), &len, EVP_sha256(), nullptr) != 1)
    throw std::runtime_error("SHA-256 failed");
  return hex(md);
}

std::vector<unsigned char> argon2id(std::string_view password, std::span<const unsigned char> salt,
                                    std::uint32_t mem, std::uint32_t passes, std::size_t len) {
  EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "ARGON2ID", nullptr);
  EVP_KDF_CTX* ctx = kdf ? EVP_KDF_CTX_new(kdf) : nullptr;
  EVP_KDF_free(kdf);
  std::uint32_t one = 1;
  OSSL_PARAM params[] = {
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, const_cast<char*>(password.data()),
                                        password.size()),
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT,
                                        const_cast<unsigned char*>(salt.data()), salt.size()),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &passes),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &mem),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &one),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_THREADS, &one),
      OSSL_PARAM_construct_end()};
  std::vector<unsigned char> out(len);
  const bool ok = ctx && EVP_KDF_derive(ctx, out.data(), out.size(), params) == 1;
  EVP_KDF_CTX_free(ctx);
  if (!ok) throw std::runtime_error("argon2id failed");
  return out;
}

// A literal address or CIDR (a.b.c.d/n, x::y/n); throws std::invalid_argument if malformed.
bool in_cidr(ip::address a, const std::string& cidr) {
  const auto slash = cidr.find('/');
  boost::system::error_code ec;
  const auto net = ip::make_address(cidr.substr(0, slash), ec);
  unsigned short bits = net.is_v4() ? 32 : 128;
  if (slash != cidr.npos) {
    const auto [p, e] = std::from_chars(cidr.data() + slash + 1, cidr.data() + cidr.size(), bits);
    if (e != std::errc{} || p != cidr.data() + cidr.size())
      ec = make_error_code(boost::system::errc::invalid_argument);
  }
  if (ec || bits > (net.is_v4() ? 32u : 128u))
    throw std::invalid_argument("invalid --trusted-proxy '" + cidr + "'");
  if (a.is_v6() && a.to_v6().is_v4_mapped()) a = ip::make_address_v4(ip::v4_mapped, a.to_v6());
  if (a.is_v4() != net.is_v4()) return false;
  if (a.is_v4())
    return ip::make_network_v4(a.to_v4(), bits).canonical() ==
           ip::make_network_v4(net.to_v4(), bits).canonical();
  return ip::make_network_v6(a.to_v6(), bits).canonical() ==
         ip::make_network_v6(net.to_v6(), bits).canonical();
}

std::string_view trim(std::string_view s) {
  while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
  while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
  return s;
}

std::string_view cookie_value(std::string_view header) {
  while (!header.empty()) {
    const auto semi = header.find(';');
    const auto kv = trim(header.substr(0, semi));
    if (kv.starts_with(kCookie) && kv.substr(kCookie.size()).starts_with('='))
      return kv.substr(kCookie.size() + 1);
    header = semi == header.npos ? "" : header.substr(semi + 1);
  }
  return {};
}

// Setup and account edits; throws std::invalid_argument naming the field.
void validate_account(std::string_view name, std::string_view email, std::string_view password) {
  if (name.empty() || name.size() > 64 || !std::ranges::all_of(name, [](char ch) {
        return std::isalnum(static_cast<unsigned char>(ch)) || ch == '.' || ch == '_' || ch == '-';
      }))
    throw std::invalid_argument("username: 1-64 letters, digits, '.', '_' or '-'");
  const auto at = email.find('@');
  if (email.size() > 254 || at == email.npos || at == 0 || email.find('.', at) == email.npos ||
      email.find_first_of(" \t\r\n") != email.npos)
    throw std::invalid_argument("email: not a valid address");
  if (password.size() < 8) throw std::invalid_argument("password: at least 8 characters");
}

Auth::Result fail(unsigned status, std::string message) {
  Auth::Result r;
  r.status = status;
  r.message = std::move(message);
  return r;
}

std::string stored_hash(storage::Database& db) {
  auto r = db.read();
  auto s = r->query("SELECT password_hash FROM users WHERE id = 1");
  return s.step() ? std::string{s.text(0)} : "";
}

// XXXX-XXXX from 32 unambiguous characters (no 0/O, 1/I): 40 bits, behind the login rate limit.
std::string make_setup_code() {
  static constexpr std::string_view kAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  std::array<unsigned char, 8> b{};
  if (RAND_bytes(b.data(), b.size()) != 1) throw std::runtime_error("RAND_bytes failed");
  std::string out;
  for (std::size_t i = 0; i < b.size(); ++i) {
    if (i == 4) out += '-';
    out += kAlphabet[b[i] % kAlphabet.size()];  // 256 % 32 == 0: uniform
  }
  return out;
}

// Upper-cased, without '-' and spaces: "7f3k 92qx" == "7F3K-92QX".
std::string normalize_code(std::string_view s) {
  std::string out;
  for (const char ch : s)
    if (ch != '-' && ch != ' ')
      out += static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch);
  return out;
}

std::string lower(std::string_view s) {
  std::string out{s};
  for (auto& ch : out)
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  return out;
}

}  // namespace

Auth::Auth(storage::Database& db, storage::Writer& writer, Options opts)
    : db_(db), writer_(writer), opts_(std::move(opts)) {
  for (const auto& c : opts_.trusted_proxies) (void)in_cidr(ip::address_v4::loopback(), c);
  if (!has_password()) setup_code_ = make_setup_code();
}

std::string Auth::setup_code() {
  std::lock_guard lock{mu_};
  return setup_code_;
}

std::string Auth::hash_password(std::string_view password) {
  std::array<unsigned char, 16> salt{};
  if (RAND_bytes(salt.data(), salt.size()) != 1) throw std::runtime_error("RAND_bytes failed");
  return std::format("argon2id$m={},t={}${}${}", kMemKiB, kPasses, hex(salt),
                     hex(argon2id(password, salt, kMemKiB, kPasses, 32)));
}

bool Auth::verify_password(std::string_view password, std::string_view stored) {
  std::uint32_t mem = 0, passes = 0;
  char salt[65] = {}, hash[129] = {};
  if (std::sscanf(std::string{stored}.c_str(), "argon2id$m=%u,t=%u$%64[0-9a-f]$%128[0-9a-f]", &mem,
                  &passes, salt, hash) != 4)
    return false;
  const auto want = unhex(hash);
  if (want.empty()) return false;
  const auto got = argon2id(password, unhex(salt), mem, passes, want.size());
  return CRYPTO_memcmp(got.data(), want.data(), want.size()) == 0;
}

Auth::Auth(storage::Database& db, storage::Writer& writer) : Auth(db, writer, Options{}) {}

bool Auth::has_password() { return !stored_hash(db_).empty(); }

void Auth::set_password(std::string_view password) {
  if (password.size() < 8)
    throw std::invalid_argument("the admin password needs at least 8 characters");
  const auto old = stored_hash(db_);
  {
    std::lock_guard lock{mu_};
    setup_code_.clear();
  }
  if (!old.empty() && verify_password(password, old)) return;
  const auto h = hash_password(password);
  writer_
      .submit([&](storage::Connection& c) {
        c.query(std::format("INSERT INTO users(id, name, password_hash, created_at) VALUES "
                            "(1, 'admin', ?, {}) ON CONFLICT(id) DO UPDATE SET password_hash = "
                            "excluded.password_hash",
                            kNow))
            .bind(h)
            .run();
        c.exec("DELETE FROM sessions; DELETE FROM password_resets");
      })
      .get();
  log::info("{}", old.empty() ? "admin password set"
                              : "admin password changed; every session logged out");
}

bool Auth::trusted(const std::string& peer) const {
  boost::system::error_code ec;
  const auto a = ip::make_address(peer, ec);
  return !ec && std::ranges::any_of(opts_.trusted_proxies,
                                    [&](const std::string& c) { return in_cidr(a, c); });
}

std::string Auth::client_ip(const Caller& c) const {
  if (c.forwarded_for.empty() || !trusted(c.peer)) return c.peer;
  const auto comma = c.forwarded_for.rfind(',');  // the hop our proxy appended
  return std::string{
      trim(comma == c.forwarded_for.npos ? c.forwarded_for : c.forwarded_for.substr(comma + 1))};
}

bool Auth::same_origin(const Caller& c) const {
  const auto scheme = c.origin.find("://");
  return scheme != c.origin.npos && !c.host.empty() && c.origin.substr(scheme + 3) == c.host;
}

std::string Auth::cookie(const std::string& value, bool secure,
                         std::chrono::seconds max_age) const {
  return std::format("{}={}; Path=/; HttpOnly; SameSite=Strict; Max-Age={}{}", kCookie, value,
                     max_age.count(), secure ? "; Secure" : "");
}

Auth::Result Auth::check(const Caller& c, bool unsafe) {
  if (c.authorization.starts_with("Bearer ")) {  // no CSRF check: browsers never add this header
    auto r = db_.read();
    return token_ok(*r, c.authorization.substr(7), "api")
               ? Result{}
               : fail(401, "unknown or revoked API token");
  }
  Result ok;
  if (!opts_.proxy_header.empty() && !c.proxy_user.empty() && trusted(c.peer)) {
    // the proxy authenticated the user
  } else if (const auto sid = cookie_value(c.cookie); !sid.empty()) {
    const auto id = sha256_hex(sid);
    bool slide = false;
    {
      auto r = db_.read();
      auto s = r->query(std::format(
          "SELECT last_seen_at < strftime('%Y-%m-%dT%H:%M:%fZ', 'now', '-60 seconds') FROM "
          "sessions WHERE id = ? AND expires_at > {}",
          kNow));
      s.bind(id);
      if (!s.step()) return fail(401, "session expired; log in again");
      slide = s.int64(0) != 0;
    }
    if (slide) {  // at most once a minute per session
      const auto ttl = std::chrono::duration_cast<std::chrono::seconds>(opts_.session_ttl);
      writer_.post([id, ttl](storage::Connection& w) {
        w.query(std::format("UPDATE sessions SET last_seen_at = {0}, expires_at = "
                            "strftime('%Y-%m-%dT%H:%M:%fZ', 'now', '+{1} seconds') WHERE id = ?",
                            kNow, ttl.count()))
            .bind(id)
            .run();
      });
      ok.set_cookie = cookie(std::string{sid}, c.origin.starts_with("https://"), ttl);
    }
  } else if (!setup_code().empty()) {
    return fail(401, "no account yet: create it at /setup with the code from the server log");
  } else {
    return fail(401, "log in, or send Authorization: Bearer <token>");
  }
  if (unsafe && !same_origin(c)) return fail(403, "cross-origin request refused");
  return ok;
}

Auth::Result Auth::throttle(const std::string& ip) {
  // Counted before the secret is checked, so parallel guesses cannot slip past the limit.
  const auto now = Clock::now();
  std::lock_guard lock{mu_};
  // ponytail: in-memory, per process; capped by evicting idle IPs when it grows past 10k.
  if (fails_.size() > 10000)
    std::erase_if(fails_,
                  [&](const auto& kv) { return now - kv.second.last > std::chrono::hours{1}; });
  auto& f = fails_[ip];
  if (now - f.last > std::chrono::minutes{15}) f.n = 0;
  if (f.n >= kFreeFails) {
    const auto until = f.last + std::chrono::minutes{1} * (1 << std::min(f.n - kFreeFails, 6));
    if (now < until) {
      auto r = fail(429, "too many failed attempts; try again later");
      r.retry_after =
          static_cast<int>(std::chrono::ceil<std::chrono::seconds>(until - now).count());
      return r;
    }
  }
  ++f.n;
  f.last = now;
  return {};
}

Auth::Result Auth::new_session(const Caller& c) {
  {
    std::lock_guard lock{mu_};
    fails_.erase(client_ip(c));
  }
  const auto sid = random_hex(32);
  const auto ttl = std::chrono::duration_cast<std::chrono::seconds>(opts_.session_ttl);
  writer_
      .submit([&](storage::Connection& w) {
        w.exec(std::format("DELETE FROM sessions WHERE expires_at <= {}", kNow));
        w.query(std::format("INSERT INTO sessions(id, user_id, created_at, expires_at, "
                            "last_seen_at) VALUES (?, 1, {0}, strftime('%Y-%m-%dT%H:%M:%fZ', "
                            "'now', '+{1} seconds'), {0})",
                            kNow, ttl.count()))
            .bind(sha256_hex(sid))
            .run();
      })
      .get();
  Result r;
  r.set_cookie = cookie(sid, c.origin.starts_with("https://"), ttl);
  return r;
}

Auth::Result Auth::login(const Caller& c, std::string_view username, std::string_view password) {
  std::string name, email, stored;
  {
    auto r = db_.read();
    auto s = r->query("SELECT name, coalesce(email, ''), password_hash FROM users WHERE id = 1");
    if (!s.step()) return fail(404, "no account yet: finish setup first");
    name = s.text(0);
    email = s.text(1);
    stored = s.text(2);
  }
  if (!c.origin.empty() && !same_origin(c)) return fail(403, "cross-origin request refused");
  if (auto r = throttle(client_ip(c)); r.status) return r;
  // The hash is checked even for an unknown name, so the reply time does not tell names apart.
  const bool ok = verify_password(password, stored);
  const auto who = lower(username);
  if (!ok || (!who.empty() && who != lower(name) && (email.empty() || who != lower(email))))
    return fail(401, "wrong username or password");
  return new_session(c);
}

Auth::Result Auth::setup(const Caller& c, std::string_view name, std::string_view email,
                         std::string_view password, std::string_view code) {
  if (!c.origin.empty() && !same_origin(c)) return fail(403, "cross-origin request refused");
  if (auto r = throttle(client_ip(c)); r.status) return r;
  {
    std::lock_guard lock{mu_};
    if (setup_code_.empty()) return fail(409, "the account already exists; log in instead");
    const auto want = normalize_code(setup_code_), got = normalize_code(code);
    if (got.size() != want.size() || CRYPTO_memcmp(got.data(), want.data(), want.size()) != 0)
      return fail(403, "wrong setup code; it is printed in the server log");
  }
  validate_account(name, email, password);
  const auto h = hash_password(password);
  {
    std::lock_guard lock{mu_};
    if (setup_code_.empty()) return fail(409, "the account already exists; log in instead");
    setup_code_.clear();  // under the lock: two racing setups cannot both pass
  }
  writer_
      .submit([&](storage::Connection& w) {
        w.query(std::format("INSERT INTO users(id, name, email, password_hash, created_at) VALUES "
                            "(1, ?, ?, ?, {})",
                            kNow))
            .bind(name, email, h)
            .run();
      })
      .get();
  log::info("admin account '{}' created", name);
  return new_session(c);
}

std::pair<std::string, std::string> Auth::me() {
  auto r = db_.read();
  auto s = r->query("SELECT name, coalesce(email, '') FROM users WHERE id = 1");
  if (!s.step()) return {};
  return {std::string{s.text(0)}, std::string{s.text(1)}};
}

Auth::Result Auth::update_account(const Caller& c, std::string_view name, std::string_view email,
                                  std::string_view current, std::string_view new_password) {
  if (auto r = throttle(client_ip(c)); r.status) return r;
  if (!verify_password(current, stored_hash(db_))) return fail(403, "wrong current password");
  validate_account(name, email, new_password.empty() ? current : new_password);
  const auto h = new_password.empty() ? std::string{} : hash_password(new_password);
  writer_
      .submit([&](storage::Connection& w) {
        w.query("UPDATE users SET name = ?, email = ? WHERE id = 1").bind(name, email).run();
        if (h.empty()) return;
        w.query("UPDATE users SET password_hash = ? WHERE id = 1").bind(h).run();
        w.exec("DELETE FROM sessions; DELETE FROM password_resets");
      })
      .get();
  if (h.empty()) {
    std::lock_guard lock{mu_};
    fails_.erase(client_ip(c));
    return {};
  }
  log::info("admin password changed; every session logged out");
  return new_session(c);
}

Auth::Result Auth::forgot(const Caller& c, std::string_view email, std::string& token) {
  if (!c.origin.empty() && !same_origin(c)) return fail(403, "cross-origin request refused");
  if (auto r = throttle(client_ip(c)); r.status) return r;
  const auto [name, want] = me();
  if (want.empty() || lower(email) != lower(want)) return {};
  if (throttle("mail:" + lower(want)).status) return {};  // no mailbox flooding
  auto t = random_hex(32);
  writer_
      .submit([&](storage::Connection& w) {
        w.exec(std::format("DELETE FROM password_resets WHERE expires_at <= {}", kNow));
        w.query(
             "INSERT INTO password_resets(hash, expires_at) VALUES (?, "
             "strftime('%Y-%m-%dT%H:%M:%fZ', 'now', '+30 minutes'))")
            .bind(sha256_hex(t))
            .run();
      })
      .get();
  token = std::move(t);
  return {};
}

Auth::Result Auth::reset(const Caller& c, std::string_view token, std::string_view password) {
  if (!c.origin.empty() && !same_origin(c)) return fail(403, "cross-origin request refused");
  if (auto r = throttle(client_ip(c)); r.status) return r;
  if (password.size() < 8) throw std::invalid_argument("password: at least 8 characters");
  const auto h = hash_password(password);
  const auto used = writer_
                        .submit([&](storage::Connection& w) {
                          // Deleting it is the check: a token works once, even when raced.
                          w.query(std::format("DELETE FROM password_resets WHERE hash = ? AND "
                                              "expires_at > {}",
                                              kNow))
                              .bind(sha256_hex(token))
                              .run();
                          auto s = w.query("SELECT changes()");
                          s.step();
                          if (s.int64(0) == 0) return false;
                          w.query("UPDATE users SET password_hash = ? WHERE id = 1").bind(h).run();
                          w.exec("DELETE FROM sessions; DELETE FROM password_resets");
                          return true;
                        })
                        .get();
  if (!used) return fail(403, "this reset link is invalid, used or expired; ask for a new one");
  log::info("admin password reset by email; every session logged out");
  return new_session(c);
}

Auth::Result Auth::logout(const Caller& c) {
  if (const auto sid = cookie_value(c.cookie); !sid.empty()) {
    const auto id = sha256_hex(sid);
    writer_
        .submit([&](storage::Connection& w) {
          w.query("DELETE FROM sessions WHERE id = ?").bind(id).run();
        })
        .get();
  }
  Result r;
  r.set_cookie = cookie("", c.origin.starts_with("https://"), std::chrono::seconds{0});
  return r;
}

std::pair<std::string, std::string> Auth::create_token(storage::Connection& c,
                                                       std::string_view name,
                                                       std::string_view scope) {
  auto id = uuid_v7();
  auto token = "sutra_" + random_hex(32);
  c
      .query(std::format(
          "INSERT INTO tokens(id, name, hash, created_at, scope) VALUES (?, ?, ?, {}, ?)", kNow))
      .bind(id, name, sha256_hex(token), scope)
      .run();
  return {std::move(id), std::move(token)};
}

bool Auth::token_ok(storage::Connection& c, std::string_view token, std::string_view scope) {
  return c.query("SELECT 1 FROM tokens WHERE hash = ? AND scope = ?")
      .bind(sha256_hex(token), scope)
      .step();
}

bool Auth::revoke_token(storage::Connection& c, std::string_view id) {
  c.query("DELETE FROM tokens WHERE id = ?").bind(id).run();
  auto s = c.query("SELECT changes()");
  s.step();
  return s.int64(0) > 0;
}

std::vector<std::string> Auth::list_tokens(storage::Connection& c) {
  std::vector<std::string> out;
  auto s = c.query("SELECT id, name, created_at FROM tokens ORDER BY id");
  while (s.step()) out.push_back(std::format("{}\t{}\t{}", s.text(0), s.text(1), s.text(2)));
  return out;
}

}  // namespace sutra::server
