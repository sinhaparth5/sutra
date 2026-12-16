#include "security/backup.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>

#include <array>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <vector>

#include "core/workflow.hpp"
#include "security/vault.hpp"
#include "storage/db.hpp"

namespace sutra::security {
namespace {

constexpr std::string_view kAad = "sutra-backup/v1";
constexpr std::uint64_t kScryptN = 1u << 15;  // r 8, p 1: 32 MiB, ~0.1 s
constexpr std::uint64_t kScryptMaxMem = 64u << 20;

std::string b64(std::span<const unsigned char> v) {
  std::string s(4 * ((v.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(s.data()), v.data(), static_cast<int>(v.size()));
  return s;
}

std::vector<unsigned char> unb64(const nlohmann::json& j) {
  const auto s = j.get<std::string>();
  std::vector<unsigned char> v(s.size() / 4 * 3);
  const int n = EVP_DecodeBlock(v.data(), reinterpret_cast<const unsigned char*>(s.data()),
                                static_cast<int>(s.size()));
  if (n < 0 || s.size() % 4) throw std::runtime_error("backup: bad base64");
  std::size_t pad = 0;
  while (pad < s.size() && s[s.size() - 1 - pad] == '=') ++pad;
  v.resize(static_cast<std::size_t>(n) - pad);
  return v;
}

std::unique_ptr<MasterKey> derive(std::string_view pass, std::span<const unsigned char> salt,
                                  std::uint64_t n) {
  if (pass.empty()) throw std::runtime_error("backup: empty passphrase");
  std::array<unsigned char, 32> k{};
  const bool ok = EVP_PBE_scrypt(pass.data(), pass.size(), salt.data(), salt.size(), n, 8, 1,
                                 kScryptMaxMem, k.data(), k.size()) == 1;
  auto key = ok ? std::make_unique<MasterKey>(k) : nullptr;
  OPENSSL_cleanse(k.data(), k.size());
  if (!key) throw std::runtime_error("backup: scrypt key derivation failed");
  return key;
}

// Credential ids a workflow's nodes reference: parameters.credential or parameters.auth.credential.
void referenced(const nlohmann::json& def, std::set<std::string>& ids) {
  for (const auto& n : def.value("nodes", nlohmann::json::array())) {
    const auto& p = n.value("parameters", nlohmann::json::object());
    if (p.contains("credential") && p["credential"].is_string()) ids.insert(p["credential"]);
    if (p.contains("auth") && p["auth"].is_object() && p["auth"].contains("credential") &&
        p["auth"]["credential"].is_string())
      ids.insert(p["auth"]["credential"]);
  }
}

}  // namespace

nlohmann::json export_backup(storage::Connection& c, const MasterKey* key,
                             std::string_view passphrase, const std::string& workflow_id) {
  auto out = nlohmann::json{{"sutraBackup", 1}, {"workflows", nlohmann::json::array()}};
  std::set<std::string> refs;
  {
    auto s = c.query(
        "SELECT id, name, active, definition_json, settings_json, created_at, updated_at "
        "FROM workflows WHERE ?1 = '' OR id = ?1 ORDER BY id");
    s.bind(workflow_id);
    while (s.step()) {
      const auto opt = [&](int col) {
        return s.is_null(col) ? nlohmann::json{} : nlohmann::json(std::string{s.text(col)});
      };
      auto def = nlohmann::json::parse(s.text(3));
      referenced(def, refs);
      out["workflows"].push_back(
          {{"id", s.text(0)},
           {"name", s.text(1)},
           {"active", s.int64(2) != 0},
           {"definition", std::move(def)},
           {"settings", s.is_null(4) ? nlohmann::json{} : nlohmann::json::parse(s.text(4))},
           {"createdAt", opt(5)},
           {"updatedAt", opt(6)}});
    }
  }
  if (!workflow_id.empty() && out["workflows"].empty())
    throw std::runtime_error("workflow " + workflow_id + " not found");
  if (!key) return out;

  std::vector<std::string> ids;
  {
    auto s = c.query("SELECT id FROM credentials ORDER BY id");
    while (s.step())
      if (std::string id{s.text(0)}; workflow_id.empty() || refs.contains(id))
        ids.push_back(std::move(id));
  }
  auto creds = nlohmann::json::array();
  for (const auto& id : ids) creds.push_back(load_credential(c, *key, id));

  std::array<unsigned char, 16> salt{};
  if (RAND_bytes(salt.data(), salt.size()) != 1) throw std::runtime_error("RAND_bytes failed");
  // ponytail: the plaintext dump and creds json are not wiped (same as load_credential).
  auto plain = creds.dump();
  const auto sealed = seal(*derive(passphrase, salt, kScryptN), kAad, plain);
  OPENSSL_cleanse(plain.data(), plain.size());
  out["credentials"] = {
      {"kdf", {{"name", "scrypt"}, {"salt", b64(salt)}, {"N", kScryptN}, {"r", 8}, {"p", 1}}},
      {"cipher", "aes-256-gcm"},
      {"iv", b64(sealed.iv)},
      {"ciphertext", b64(sealed.ciphertext)},
      {"tag", b64(sealed.tag)}};
  return out;
}

ImportStats import_backup(storage::Connection& c, const MasterKey& key, const nlohmann::json& b,
                          std::string_view passphrase, OnConflict on_conflict) {
  if (!b.is_object() || b.value("sutraBackup", 0) != 1 || !b.contains("workflows") ||
      !b["workflows"].is_array())
    throw std::runtime_error("not a sutra backup (want {\"sutraBackup\": 1, ...})");

  // Decrypt and check everything before the first write.
  auto creds = nlohmann::json::array();
  if (b.contains("credentials")) {
    if (passphrase.empty())
      throw std::runtime_error("the backup holds encrypted credentials: pass --passphrase-file");
    const auto& e = b["credentials"];
    const auto& kdf = e.at("kdf");
    if (kdf.at("name") != "scrypt" || kdf.at("r") != 8 || kdf.at("p") != 1)
      throw std::runtime_error("backup: unsupported kdf");
    const auto k = derive(passphrase, unb64(kdf.at("salt")), kdf.at("N").get<std::uint64_t>());
    std::string plain;
    try {
      plain = unseal(*k, kAad, {unb64(e.at("iv")), unb64(e.at("ciphertext")), unb64(e.at("tag"))});
    } catch (const DecryptError&) {
      throw std::runtime_error("backup: wrong passphrase or corrupted credentials");
    }
    creds = nlohmann::json::parse(plain);
    OPENSSL_cleanse(plain.data(), plain.size());
  }
  for (const auto& w : b["workflows"]) (void)parse_workflow(w.at("definition").dump());
  for (const auto& cr : creds)
    if (!credential_type(cr.at("type").get<std::string>()))
      throw std::runtime_error("backup: unknown credential type " + cr["type"].dump());

  ImportStats st;
  const auto exists = [&](std::string_view table, const std::string& id) {
    auto s = c.query(table == "workflows" ? "SELECT 1 FROM workflows WHERE id = ?"
                                          : "SELECT 1 FROM credentials WHERE id = ?");
    s.bind(id);
    if (!s.step()) return false;
    if (on_conflict == OnConflict::Fail)
      throw std::runtime_error(std::string{table}.substr(0, table.size() - 1) + " " + id +
                               " already exists (use --overwrite or --skip-existing)");
    if (on_conflict == OnConflict::Skip) ++st.skipped;
    return on_conflict == OnConflict::Skip;
  };
  const auto str = [](const nlohmann::json& j, const char* k) {
    return j.value(k, nlohmann::json{}).is_string() ? j[k].get<std::string>() : std::string{};
  };

  c.exec("SAVEPOINT import_backup");  // nests inside storage::Writer's transaction
  try {
    for (const auto& w : b["workflows"]) {
      const auto id = w.at("id").get<std::string>();
      if (exists("workflows", id)) continue;
      const auto& settings = w.value("settings", nlohmann::json{});
      // Overwrite bumps version, so an editor holding the old one gets a 409 instead of clobbering.
      c.query(
           "INSERT INTO workflows(id, name, active, definition_json, settings_json, version, "
           "created_at, updated_at) VALUES (?1, ?2, ?3, ?4, NULLIF(?5, ''), 1, NULLIF(?6, ''), "
           "NULLIF(?7, '')) ON CONFLICT(id) DO UPDATE SET name = excluded.name, active = "
           "excluded.active, definition_json = excluded.definition_json, settings_json = "
           "excluded.settings_json, version = version + 1, updated_at = excluded.updated_at")
          .bind(id, w.at("name").get<std::string>(), w.value("active", false) ? 1 : 0,
                w["definition"].dump(), settings.is_null() ? std::string{} : settings.dump(),
                str(w, "createdAt"), str(w, "updatedAt"))
          .run();
      ++st.workflows;
    }
    for (const auto& cr : creds) {
      const auto id = cr.at("id").get<std::string>(), type = cr.at("type").get<std::string>();
      if (exists("credentials", id)) continue;
      auto plain = cr.at("data").dump();
      const auto s = seal(key, credential_aad(id, type), plain);
      OPENSSL_cleanse(plain.data(), plain.size());
      c.query(
           "INSERT INTO credentials(id, name, type, key_id, ciphertext, iv, tag, created_at, "
           "updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, strftime('%Y-%m-%dT%H:%M:%fZ'), "
           "strftime('%Y-%m-%dT%H:%M:%fZ')) ON CONFLICT(id) DO UPDATE SET name = excluded.name, "
           "type = excluded.type, key_id = excluded.key_id, ciphertext = excluded.ciphertext, iv "
           "= excluded.iv, tag = excluded.tag, updated_at = excluded.updated_at")
          .bind(id, cr.at("name").get<std::string>(), type, key.id(), std::span{s.ciphertext},
                std::span{s.iv}, std::span{s.tag})
          .run();
      ++st.credentials;
    }
    c.exec("RELEASE import_backup");
  } catch (...) {
    c.exec("ROLLBACK TO import_backup; RELEASE import_backup");
    throw;
  }
  return st;
}

}  // namespace sutra::security
