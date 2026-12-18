#include "server/assets.hpp"

#include <zlib.h>

#include <algorithm>
#include <map>
#include <mutex>

#include "storage/codec.hpp"

namespace sutra::server {

const Asset* find_asset(std::string_view path) {
  const auto assets = all_assets();
  const auto it = std::ranges::lower_bound(assets, path, {}, &Asset::path);
  return it != assets.end() && it->path == path ? &*it : nullptr;
}

std::string raw_bytes(const Asset& a) { return storage::decompress(a.zst); }

namespace {
std::string gzip(std::string_view in) {
  z_stream zs{};
  deflateInit2(&zs, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);  // 16 = gzip header
  std::string out(deflateBound(&zs, static_cast<uLong>(in.size())), '\0');
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
  zs.avail_in = static_cast<uInt>(in.size());
  zs.next_out = reinterpret_cast<Bytef*>(out.data());
  zs.avail_out = static_cast<uInt>(out.size());
  deflate(&zs, Z_FINISH);  // one shot: deflateBound guarantees room
  out.resize(zs.total_out);
  deflateEnd(&zs);
  return out;
}
}  // namespace

std::string_view gzipped(const Asset& a) {
  // ponytail: one lock for all assets, held while compressing; only clients without zstd (plain
  // HTTP, older browsers) ever get here, and each asset is compressed once.
  static std::mutex mu;
  static std::map<const Asset*, std::string> cache;
  const std::scoped_lock lock{mu};
  auto it = cache.find(&a);
  if (it == cache.end()) it = cache.emplace(&a, gzip(raw_bytes(a))).first;
  return it->second;  // map nodes are stable; entries are never erased
}

}  // namespace sutra::server
