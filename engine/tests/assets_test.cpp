#include <openssl/evp.h>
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

TEST_CASE("every asset is findable and its gunzipped bytes hash to its ETag") {
  for (const auto& a : all_assets()) {
    INFO(a.path);
    REQUIRE(find_asset(a.path) == &a);
    const auto raw = gunzip(a.gz);
    REQUIRE(raw.has_value());
    REQUIRE(a.etag == "\"" + sha256_hex(*raw) + "\"");
  }
}
