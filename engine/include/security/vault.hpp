#pragma once

#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "security/master_key.hpp"

namespace sutra::storage {
class Connection;
}

namespace sutra::security {

// A credential that fails GCM authentication: wrong key, or a tampered or swapped row.
struct DecryptError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct Sealed {
  std::vector<unsigned char> iv, ciphertext, tag;  // 12-byte random IV, 16-byte tag
};

// AES-256-GCM under the vault key, with a fresh IV per call.
Sealed seal(const MasterKey& key, std::string_view aad, std::string_view plaintext);
std::string unseal(const MasterKey& key, std::string_view aad, const Sealed& s);

struct CredentialField {
  std::string_view name;
  bool secret;  // masked in every API response
};
struct CredentialType {
  std::string_view type;
  std::vector<CredentialField> fields;
};
std::span<const CredentialType> credential_types();
const CredentialType* credential_type(std::string_view type);

// AAD binds a row's ciphertext to its id and type, so rows cannot be swapped.
inline std::string credential_aad(std::string_view id, std::string_view type) {
  return std::string{id} + std::string{type};
}

// {id, name, type, data} with data decrypted; throws std::runtime_error when there is no such
// credential and DecryptError when it does not authenticate.
nlohmann::json load_credential(storage::Connection& c, const MasterKey& key, const std::string& id);

}  // namespace sutra::security
