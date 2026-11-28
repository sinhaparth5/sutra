#include <catch2/catch_test_macros.hpp>

#include <string>

#include "core/uuid.hpp"

TEST_CASE("uuid_v7 is well-formed and strictly increasing") {
  std::string prev = sutra::uuid_v7();
  for (int i = 0; i < 10'000; ++i) {
    std::string id = sutra::uuid_v7();
    REQUIRE(id.size() == 36);
    REQUIRE(id[14] == '7');                                                    // version
    REQUIRE(std::string_view{"89ab"}.find(id[19]) != std::string_view::npos);  // variant
    REQUIRE(id > prev);
    prev = std::move(id);
  }
}
