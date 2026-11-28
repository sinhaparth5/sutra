#include "server/assets.hpp"

#include <zlib.h>

#include <algorithm>

namespace sutra::server {

const Asset* find_asset(std::string_view path) {
  const auto assets = all_assets();
  const auto it = std::ranges::lower_bound(assets, path, {}, &Asset::path);
  return it != assets.end() && it->path == path ? &*it : nullptr;
}

std::optional<std::string> gunzip(std::span<const unsigned char> gz) {
  z_stream zs{};
  if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) return std::nullopt;  // 16 = gzip header
  zs.next_in = const_cast<Bytef*>(gz.data());
  zs.avail_in = static_cast<uInt>(gz.size());

  std::string out;
  char buf[16384];
  int rc = Z_OK;
  while (rc == Z_OK) {
    zs.next_out = reinterpret_cast<Bytef*>(buf);
    zs.avail_out = sizeof buf;
    rc = inflate(&zs, Z_NO_FLUSH);
    out.append(buf, sizeof buf - zs.avail_out);
  }
  inflateEnd(&zs);
  if (rc != Z_STREAM_END) return std::nullopt;
  return out;
}

}  // namespace sutra::server
