#include "security/master_key.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>

#include "core/log.hpp"
#include "storage/db.hpp"

namespace sutra::security {
namespace {

using Key = std::array<unsigned char, 32>;

// Wipes a buffer that held key material when it goes out of scope.
template <class T>
struct Cleanse {
  T& v;
  ~Cleanse() { OPENSSL_cleanse(v.data(), v.size()); }
};

std::string encode(const Key& k) {
  std::string s(4 * ((k.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(s.data()), k.data(), static_cast<int>(k.size()));
  std::ranges::replace(s, '+', '-');
  std::ranges::replace(s, '/', '_');
  s.erase(s.find_last_not_of('=') + 1);
  return s;
}

// base64url (or standard base64), padding optional, surrounding whitespace ignored.
std::optional<Key> decode(std::string s) {
  Cleanse<std::string> wipe{s};
  const auto first = s.find_first_not_of(" \t\r\n");
  s = first == std::string::npos ? "" : s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
  while (s.ends_with('=')) s.pop_back();
  if (s.size() != 43) return std::nullopt;  // ceil(32 * 4 / 3)
  std::ranges::replace(s, '-', '+');
  std::ranges::replace(s, '_', '/');
  s += '=';
  std::array<unsigned char, 33> raw{};
  Cleanse<decltype(raw)> wipe_raw{raw};
  if (EVP_DecodeBlock(raw.data(), reinterpret_cast<const unsigned char*>(s.data()),
                      static_cast<int>(s.size())) != 33)
    return std::nullopt;
  Key k;
  std::copy_n(raw.begin(), k.size(), k.begin());
  return k;
}

Key random_key() {
  Key k;
  if (RAND_bytes(k.data(), static_cast<int>(k.size())) != 1)
    throw KeyError{"cannot generate a key: RAND_bytes failed"};
  return k;
}

}  // namespace

std::string keygen() {
  Key k = random_key();
  Cleanse<Key> wipe{k};
  return encode(k);
}

MasterKey::MasterKey(std::span<const unsigned char, 32> master) {
  EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr);
  constexpr std::string_view info = "sutra/credentials/v1";
  std::size_t len = dek_.size();
  const bool ok =
      ctx && EVP_PKEY_derive_init(ctx) > 0 && EVP_PKEY_CTX_set_hkdf_md(ctx, EVP_sha256()) > 0 &&
      EVP_PKEY_CTX_set1_hkdf_key(ctx, master.data(), static_cast<int>(master.size())) > 0 &&
      EVP_PKEY_CTX_add1_hkdf_info(ctx, reinterpret_cast<const unsigned char*>(info.data()),
                                  static_cast<int>(info.size())) > 0 &&
      EVP_PKEY_derive(ctx, dek_.data(), &len) > 0 && len == dek_.size();
  EVP_PKEY_CTX_free(ctx);
  if (!ok) throw KeyError{"HKDF key derivation failed"};

  std::array<unsigned char, SHA256_DIGEST_LENGTH> md{};
  SHA256(dek_.data(), dek_.size(), md.data());
  static constexpr char kHex[] = "0123456789abcdef";
  for (std::size_t i = 0; i < 8; ++i) {
    id_ += kHex[md[i] >> 4];
    id_ += kHex[md[i] & 0xf];
  }
}

MasterKey::~MasterKey() { OPENSSL_cleanse(dek_.data(), dek_.size()); }

std::unique_ptr<MasterKey> load_master_key(const std::filesystem::path& data_dir) {
  if (const char* env = std::getenv("SUTRA_ENCRYPTION_KEY"); env && *env) {
    auto k = decode(env);
    if (!k)
      throw KeyError{"SUTRA_ENCRYPTION_KEY is not a 256-bit base64url key (see sutra keygen)"};
    Cleanse<Key> wipe{*k};
    return std::make_unique<MasterKey>(*k);
  }

  const auto file = data_dir / "encryption.key";
  struct stat st{};
  if (::stat(file.c_str(), &st) == 0) {
    if (st.st_mode & (S_IRWXG | S_IRWXO))
      throw KeyError{file.string() + " is accessible by group or others; run chmod 600 on it"};
    std::ifstream in{file, std::ios::binary};
    std::string text{std::istreambuf_iterator<char>{in}, {}};
    if (!in && !in.eof()) throw KeyError{"cannot read " + file.string()};
    auto k = decode(std::move(text));
    if (!k) throw KeyError{file.string() + " is not a 256-bit base64url key (see sutra keygen)"};
    Cleanse<Key> wipe{*k};
    return std::make_unique<MasterKey>(*k);
  }

  // First start: create the key. O_EXCL so two processes never write different keys.
  std::filesystem::create_directories(data_dir);
  Key k = random_key();
  Cleanse<Key> wipe{k};
  std::string text = encode(k) + "\n";
  Cleanse<std::string> wipe_text{text};
  const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) throw KeyError{"cannot create " + file.string()};
  const bool written = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  if (::fsync(fd) != 0 || ::close(fd) != 0 || !written) {
    std::filesystem::remove(file);
    throw KeyError{"cannot write " + file.string()};
  }
  log::warn(
      "generated a new encryption key at {}: back it up, credentials cannot be recovered "
      "without it",
      file.string());
  return std::make_unique<MasterKey>(k);
}

void check_key(storage::Connection& c, const MasterKey& key) {
  auto s = c.query("SELECT count(*) FROM credentials WHERE key_id <> ?");
  s.bind(std::string_view{key.id()});
  s.step();
  if (const auto n = s.int64(0))
    throw KeyError{"encryption key mismatch: " + std::to_string(n) +
                   " credential(s) were encrypted with a different key (check "
                   "SUTRA_ENCRYPTION_KEY or encryption.key)"};
}

}  // namespace sutra::security
