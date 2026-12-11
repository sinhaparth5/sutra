#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace sutra {

// Points at binary data stored outside the item JSON (file contents, downloads).
struct BinaryRef {
  std::string key;  // storage key
  std::string mime_type;
  std::string file_name;
  std::uint64_t size = 0;
};

// Which upstream item this one was derived from: `item` index on input `input`.
struct PairedItem {
  int item = 0;
  int input = 0;
};

// The unit of data flowing along an edge.
struct Item {
  nlohmann::json json = nlohmann::json::object();
  std::optional<BinaryRef> binary;
  std::optional<PairedItem> paired;
};

using Items = std::vector<Item>;

// {"json", "binary"?, "pairedItem"?}: how items are stored and shown to expressions.
inline nlohmann::json item_json(const Item& it) {
  nlohmann::json j = {{"json", it.json}};
  if (it.binary)
    j["binary"] = {{"key", it.binary->key},
                   {"mimeType", it.binary->mime_type},
                   {"fileName", it.binary->file_name},
                   {"size", it.binary->size}};
  if (it.paired) j["pairedItem"] = {{"item", it.paired->item}, {"input", it.paired->input}};
  return j;
}

}  // namespace sutra
