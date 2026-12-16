#pragma once

#include <chrono>
#include <future>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "security/master_key.hpp"

namespace sutra::storage {
class Database;
class Writer;
}  // namespace sutra::storage

namespace sutra::security {

// OAuth2 credentials: token refresh and the authorization-code flow (PKCE). Token failures throw
// std::runtime_error("OAUTH_REFRESH_FAILED: ...").
class OAuth2 {
 public:
  OAuth2(storage::Database& db, storage::Writer& writer, const MasterKey& key)
      : db_(db), writer_(writer), key_(key) {}

  // load_credential, plus: an oauth2 credential whose access token is missing, expires within
  // 60 s or equals `rejected` (a 401) is refreshed first and persisted. Single-flight per
  // credential: concurrent callers share one token request and its result or error.
  nlohmann::json credential(const std::string& id, std::string_view rejected = "");

  // The provider URL to send the browser to. Its state is random, single-use, bound to the
  // credential, the PKCE verifier and redirect_uri, and lives 10 minutes.
  std::string auth_url(const std::string& id, const std::string& redirect_uri);

  // The provider redirected back: exchanges `code` for tokens and stores them. Returns the
  // credential's name. Throws std::invalid_argument for an unknown or expired state.
  std::string callback(const std::string& state, const std::string& code);

 private:
  nlohmann::json load(const std::string& id);
  void save(const std::string& id, const nlohmann::json& data);
  // POSTs `form` to the token URL and folds the answer into data.
  void token_request(nlohmann::json& data, nlohmann::json form);

  struct Pending {
    std::string id, verifier, redirect_uri;
    std::chrono::steady_clock::time_point expires;
  };

  storage::Database& db_;
  storage::Writer& writer_;
  const MasterKey& key_;
  std::mutex mu_;
  std::unordered_map<std::string, std::shared_future<nlohmann::json>> inflight_;  // by id
  std::unordered_map<std::string, Pending> pending_;                              // by state
};

}  // namespace sutra::security
