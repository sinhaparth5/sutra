#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <random>
#include <string>

#include <nlohmann/json.hpp>

#include "storage/codec.hpp"

using namespace sutra::storage;
using nlohmann::json;

namespace {
json random_json(std::mt19937& rng, int depth) {
  auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
  auto str = [&] {
    std::string s(static_cast<std::size_t>(pick(24)), ' ');
    for (auto& c : s) c = static_cast<char>(32 + pick(95));
    if (pick(4) == 0) s += "\xc3\xa9\xe2\x82\xac";  // some UTF-8
    return s;
  };
  switch (depth > 3 ? pick(4) : pick(6)) {
    case 0:
      return nullptr;
    case 1:
      return pick(2) == 0;
    case 2:
      return static_cast<std::int64_t>(rng()) - (1ll << 31);
    case 3:
      return str();
    case 4: {
      json a = json::array();
      for (int i = pick(6); i > 0; --i) a.push_back(random_json(rng, depth + 1));
      return a;
    }
    default: {
      json o = json::object();
      for (int i = pick(6); i > 0; --i) o[str()] = random_json(rng, depth + 1);
      return o;
    }
  }
}

// Shaped like a typical REST list response (GitHub issues / Stripe charges style).
json http_payload() {
  json items = json::array();
  for (int i = 0; i < 200; ++i)
    items.push_back(
        {{"id", 100000 + i},
         {"node_id", "MDU6SXNzdWUx" + std::to_string(i)},
         {"url", "https://api.example.com/repos/acme/widgets/issues/" + std::to_string(i)},
         {"title", "Fix flaky test in module " + std::to_string(i % 17)},
         {"state", i % 3 ? "open" : "closed"},
         {"locked", false},
         {"user",
          {{"login", "dev" + std::to_string(i % 9)},
           {"id", 5000 + i % 9},
           {"type", "User"},
           {"site_admin", false}}},
         {"labels", json::array({{{"name", "bug"}, {"color", "d73a4a"}}})},
         {"comments", i % 7},
         {"created_at", "2026-11-" + std::to_string(10 + i % 18) + "T12:34:56Z"},
         {"updated_at", "2026-11-28T08:00:00Z"},
         {"body",
          "Steps to reproduce:\n1. Run the suite\n2. Observe failure #" + std::to_string(i)}});
  return items;
}
}  // namespace

TEST_CASE("compress/decompress round-trips random JSON") {
  std::mt19937 rng{12345};
  for (int i = 0; i < 500; ++i) {
    const std::string s = random_json(rng, 0).dump();
    REQUIRE(decompress(compress(s)) == s);
  }
  CHECK(decompress(compress("")).empty());
}

TEST_CASE("corrupt or truncated blobs throw CodecError") {
  const auto good = compress(http_payload().dump());
  auto flipped = good;
  flipped[flipped.size() / 2] ^= 0xFF;
  flipped.back() ^= 0xFF;  // checksum / last block
  const std::vector<unsigned char> garbage{1, 2, 3, 4, 5, 6, 7, 8};

  CHECK_THROWS_AS(decompress(std::span(good).first(good.size() / 2)), CodecError);
  CHECK_THROWS_AS(decompress(flipped), CodecError);
  CHECK_THROWS_AS(decompress(garbage), CodecError);
  CHECK_THROWS_AS(decompress({}), CodecError);
}

TEST_CASE("decompression output is capped") {
  const auto bomb = compress(std::string(10u << 20, 'a'));  // 10 MB of 'a' → a few hundred bytes
  CHECK_THROWS_AS(decompress(bomb, 1u << 20), CodecError);
  CHECK(decompress(bomb).size() == 10u << 20);
}

TEST_CASE("compression ratio on a representative HTTP JSON payload is >= 3x") {
  const std::string s = http_payload().dump();
  const auto z = compress(s);
  const double ratio = static_cast<double>(s.size()) / static_cast<double>(z.size());
  std::printf("codec: %zu -> %zu bytes, ratio %.1fx\n", s.size(), z.size(), ratio);
  CHECK(ratio >= 3.0);
}

TEST_CASE("encode_items truncates oversize item lists with a marker") {
  const json items = http_payload();
  CHECK(encode_items(items, 1u << 30) == items.dump());

  const std::string out = encode_items(items, 10'000);
  CHECK(out.size() <= 10'000);
  const json parsed = json::parse(out);
  REQUIRE(parsed.is_array());
  REQUIRE(parsed.size() >= 2);
  CHECK(parsed.back() == json{{"_truncated", true}, {"totalItems", 200}});
  CHECK(parsed[0] == items[0]);  // kept items are a prefix, unchanged
}

TEST_CASE("encode_items replaces invalid UTF-8 instead of throwing") {
  const json items = json::array({{{"body", std::string{"ok \xff"}}}});
  CHECK(json::parse(encode_items(items, 1u << 20))[0]["body"] == "ok \xEF\xBF\xBD");
}
