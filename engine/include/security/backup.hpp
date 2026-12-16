#pragma once

#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "security/master_key.hpp"

namespace sutra::storage {
class Connection;
}

namespace sutra::security {

// {sutraBackup: 1, workflows: [...], credentials?: {kdf, iv, ciphertext, tag}}.
// key == nullptr strips credentials: the backup then holds no secret material. Otherwise every
// credential (or, with workflow_id, those it references) is decrypted with key and re-sealed as one
// AES-256-GCM blob under scrypt(passphrase). workflow_id "" exports all workflows.
nlohmann::json export_backup(storage::Connection& c, const MasterKey* key,
                             std::string_view passphrase, const std::string& workflow_id = "");

enum class OnConflict { Fail, Overwrite, Skip };
struct ImportStats {
  int workflows = 0, credentials = 0, skipped = 0;
};

// Inserts the backup's workflows and credentials (re-sealed under key) by id, in one transaction:
// any error rolls everything back. Fail throws on the first id already present.
ImportStats import_backup(storage::Connection& c, const MasterKey& key, const nlohmann::json& b,
                          std::string_view passphrase, OnConflict on_conflict);

}  // namespace sutra::security
