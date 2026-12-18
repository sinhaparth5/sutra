#pragma once

#include <span>
#include <string>
#include <string_view>

namespace sutra::server {

// One file from ui/dist, zstd-compressed (level 19) at build time (cmake/embed_assets.cmake).
struct Asset {
  std::string_view path;  // "/index.html", "/assets/index-abc123.js"
  std::string_view mime;
  std::string_view etag;               // quoted SHA-256 of the uncompressed bytes
  std::span<const unsigned char> zst;  // one zstd frame, servable as Content-Encoding: zstd
};

// Sorted by path. Defined in the generated embedded_assets.cpp.
std::span<const Asset> all_assets();

const Asset* find_asset(std::string_view path);

// The uncompressed file. Throws storage::CodecError on a corrupt frame.
std::string raw_bytes(const Asset& a);

// The file gzipped, for clients that don't accept zstd: compressed on first use, then cached for
// the life of the process.
std::string_view gzipped(const Asset& a);

}  // namespace sutra::server
