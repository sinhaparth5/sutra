#include <openssl/evp.h>
#include <zlib.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdio>
#include <string>

#include "server/assets.hpp"

using namespace sutra::server;

namespace {
std::string sha256_hex(const std::string& data) {
  unsigned char md[EVP_MAX_MD_SIZE];
  unsigned int len = 0;
  EVP_Digest(data.data(), data.size(), md, &len, EVP_sha256(), nullptr);
  std::string hex;
  char b[3];
  for (unsigned i = 0; i < len; ++i) {
    std::snprintf(b, sizeof b, "%02x", md[i]);
    hex += b;
  }
  return hex;
}
}  // namespace

TEST_CASE("asset table is non-empty, sorted, and has index.html") {
  const auto assets = all_assets();
  REQUIRE_FALSE(assets.empty());
  REQUIRE(std::ranges::is_sorted(assets, {}, &Asset::path));
  REQUIRE(find_asset("/index.html") != nullptr);
  REQUIRE(find_asset("/does-not-exist") == nullptr);
}

TEST_CASE("every asset is findable and its decompressed bytes hash to its ETag") {
  for (const auto& a : all_assets()) {
    INFO(a.path);
    REQUIRE(find_asset(a.path) == &a);
    REQUIRE(a.etag == "\"" + sha256_hex(raw_bytes(a)) + "\"");
  }
}

TEST_CASE("the gzip fallback inflates back to the asset") {
  const Asset& a = *find_asset("/index.html");
  const auto gz = gzipped(a);
  REQUIRE(gz.starts_with("\x1f\x8b"));      // gzip magic
  REQUIRE(gzipped(a).data() == gz.data());  // cached, not recompressed

  z_stream zs{};
  REQUIRE(inflateInit2(&zs, 16 + MAX_WBITS) == Z_OK);
  std::string out(raw_bytes(a).size(), '\0');
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(gz.data()));
  zs.avail_in = static_cast<uInt>(gz.size());
  zs.next_out = reinterpret_cast<Bytef*>(out.data());
  zs.avail_out = static_cast<uInt>(out.size());
  REQUIRE(inflate(&zs, Z_FINISH) == Z_STREAM_END);
  inflateEnd(&zs);
  REQUIRE(out == raw_bytes(a));
}
