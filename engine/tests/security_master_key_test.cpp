#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <sys/stat.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "security/master_key.hpp"
#include "storage/db.hpp"

using namespace sutra::security;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {
struct TempDir {
  fs::path path =
      fs::temp_directory_path() / ("sutra-key-" + std::to_string(std::random_device{}()));
  TempDir() { fs::create_directories(path); }
  ~TempDir() { fs::remove_all(path); }
};

struct Env {
  explicit Env(const std::string& v) { ::setenv("SUTRA_ENCRYPTION_KEY", v.c_str(), 1); }
  ~Env() { ::unsetenv("SUTRA_ENCRYPTION_KEY"); }
};

void store_credential(sutra::storage::Connection& c, const std::string& key_id) {
  c.query(
       "INSERT INTO credentials(id, name, type, key_id, ciphertext, iv, tag) "
       "VALUES ('c1', 'gh', 'githubToken', ?, x'00', x'00', x'00')")
      .bind(std::string_view{key_id})
      .run();
}
}  // namespace

TEST_CASE("keygen prints distinct 256-bit base64url keys", "[security]") {
  const auto a = keygen(), b = keygen();
  CHECK(a.size() == 43);
  CHECK(a.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") ==
        std::string::npos);
  CHECK(a != b);
}

TEST_CASE("first start writes a 0600 keyfile and later starts reuse it", "[security]") {
  ::unsetenv("SUTRA_ENCRYPTION_KEY");
  TempDir dir;
  const auto first = load_master_key(dir.path);
  struct stat st{};
  REQUIRE(::stat((dir.path / "encryption.key").c_str(), &st) == 0);
  CHECK((st.st_mode & 0777) == 0600);
  CHECK(load_master_key(dir.path)->id() == first->id());
  CHECK(first->id().size() == 16);
}

TEST_CASE("a keyfile readable by group or others is refused", "[security]") {
  ::unsetenv("SUTRA_ENCRYPTION_KEY");
  TempDir dir;
  load_master_key(dir.path);
  fs::permissions(dir.path / "encryption.key", fs::perms::group_read, fs::perm_options::add);
  CHECK_THROWS_WITH(load_master_key(dir.path), ContainsSubstring("chmod 600"));
}

TEST_CASE("SUTRA_ENCRYPTION_KEY wins over the keyfile and must be well formed", "[security]") {
  TempDir dir;
  ::unsetenv("SUTRA_ENCRYPTION_KEY");
  const auto file_id = load_master_key(dir.path)->id();
  const auto k = keygen();
  {
    Env env{k};
    const auto a = load_master_key(dir.path)->id();
    CHECK(a != file_id);
    Env padded{k + "=\n"};  // padding and a trailing newline are tolerated
    CHECK(load_master_key(dir.path)->id() == a);
  }
  Env bad{"not-a-key"};
  CHECK_THROWS_WITH(load_master_key(dir.path), ContainsSubstring("SUTRA_ENCRYPTION_KEY"));
}

TEST_CASE("starting with another key than the credentials' fails with key mismatch", "[security]") {
  ::unsetenv("SUTRA_ENCRYPTION_KEY");
  TempDir dir;
  sutra::storage::Database db{dir.path, 2};
  const auto key = load_master_key(dir.path);
  check_key(db.writer(), *key);  // no credentials yet: any key is fine
  store_credential(db.writer(), key->id());
  check_key(db.writer(), *key);

  Env other{keygen()};
  CHECK_THROWS_WITH(check_key(db.writer(), *load_master_key(dir.path)),
                    ContainsSubstring("encryption key mismatch"));
}
