#pragma once

#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace sutra::storage {

struct CodecError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// zstd frame of `data`. Bytes are unsigned char to bind straight into Stmt::bind / Stmt::blob.
std::vector<unsigned char> compress(std::string_view data, int level = 3);

// Inverse of compress(). Throws CodecError on a corrupt or truncated frame, or if the output would
// exceed max_out (guards against decompression bombs).
std::string decompress(std::span<const unsigned char> blob, std::size_t max_out = 64u << 20);

// Serializes a JSON array of items for node_runs storage. If the dump exceeds max_bytes, keeps the
// longest prefix of items that fits and appends {"_truncated": true, "totalItems": N}.
std::string encode_items(const nlohmann::json& items, std::size_t max_bytes);
std::string encode_items(const nlohmann::json& items);  // SUTRA_MAX_RUN_DATA_BYTES, default 4 MB

}  // namespace sutra::storage
