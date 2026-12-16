#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

namespace sutra::storage {
class Connection;
}

namespace sutra::security {

struct KeyError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// A fresh 256-bit master key, base64url without padding (what `sutra keygen` prints).
std::string keygen();

// The credential data-encryption key: HKDF-SHA256(master, info "sutra/credentials/v1").
// Key bytes are cleansed on destruction and never logged.
class MasterKey {
 public:
  explicit MasterKey(std::span<const unsigned char, 32> master);
  MasterKey(const MasterKey&) = delete;
  MasterKey& operator=(const MasterKey&) = delete;
  ~MasterKey();

  std::span<const unsigned char, 32> dek() const { return dek_; }
  // Hex of the first 8 bytes of SHA-256(dek): stored per credential row.
  const std::string& id() const { return id_; }

 private:
  std::array<unsigned char, 32> dek_{};
  std::string id_;
};

// SUTRA_ENCRYPTION_KEY, else <data_dir>/encryption.key, else a new key written there with mode
// 0600. Throws KeyError on a malformed key or a keyfile readable by group or others.
std::unique_ptr<MasterKey> load_master_key(const std::filesystem::path& data_dir);

// Throws KeyError("encryption key mismatch ...") if any credential was stored under another key.
void check_key(storage::Connection& c, const MasterKey& key);

}  // namespace sutra::security
