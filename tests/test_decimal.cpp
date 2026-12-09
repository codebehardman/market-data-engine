#include <doctest/doctest.h>

#include "mde/types.hpp"

using mde::parse_decimal;

TEST_CASE("parse_decimal fixed point") {
  std::int64_t v = 0;
  REQUIRE(parse_decimal("43210.12", v));
  CHECK(v == 4'321'012'000'000);
  REQUIRE(parse_decimal("0.00012", v));
  CHECK(v == 12'000);
  REQUIRE(parse_decimal("7", v));
  CHECK(v == 700'000'000);
  REQUIRE(parse_decimal("0.123456789", v));  // 9th decimal truncated
  CHECK(v == 12'345'678);
  REQUIRE(parse_decimal("0", v));
  CHECK(v == 0);
  REQUIRE(parse_decimal("-1.5", v));
  CHECK(v == -150'000'000);
  CHECK_FALSE(parse_decimal("", v));
  CHECK_FALSE(parse_decimal("12a.3", v));
  CHECK_FALSE(parse_decimal(".", v));
}
