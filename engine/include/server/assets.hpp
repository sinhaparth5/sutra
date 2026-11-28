#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace sutra::server {

// One file from ui/dist, gzipped at build time (cmake/embed_assets.cmake).
struct Asset {
  std::string_view path;  // "/index.html", "/assets/index-abc123.js"
  std::string_view mime;
  std::string_view etag;  // quoted SHA-256 of the uncompressed bytes
  std::span<const unsigned char> gz;
};

// Sorted by path. Defined in the generated embedded_assets.cpp.
std::span<const Asset> all_assets();

const Asset* find_asset(std::string_view path);

// Decompresses a gzip stream; nullopt on corrupt input.
std::optional<std::string> gunzip(std::span<const unsigned char> gz);

}  // namespace sutra::server
