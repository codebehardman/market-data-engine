#include <doctest/doctest.h>

#include <random>

#include "mde/order_book.hpp"

using namespace mde;

TEST_CASE("book: best bid/ask, update, delete") {
  OrderBook b;
  b.apply(Side::Bid, 100, 5);
  b.apply(Side::Bid, 101, 3);
  b.apply(Side::Bid, 99, 7);
  b.apply(Side::Ask, 103, 2);
  b.apply(Side::Ask, 102, 4);
  CHECK(b.best_bid().price == 101);
  CHECK(b.best_ask().price == 102);
  CHECK(b.depth(Side::Bid) == 3);
  CHECK(b.level(Side::Bid, 1).price == 100);
  CHECK(b.level(Side::Ask, 1).price == 103);

  b.apply(Side::Bid, 101, 9);  // modify
  CHECK(b.best_bid().qty == 9);
  b.apply(Side::Bid, 101, 0);  // delete best
  CHECK(b.best_bid().price == 100);
  b.apply(Side::Ask, 500, 0);  // delete missing level: no-op
  CHECK(b.depth(Side::Ask) == 2);
  CHECK(b.top_qty(Side::Bid, 2) == 12);
  CHECK_FALSE(b.crossed());
}

TEST_CASE("book: imbalance") {
  OrderBook b;
  b.apply(Side::Bid, 100, 30);
  b.apply(Side::Ask, 101, 10);
  CHECK(b.imbalance(5) == doctest::Approx(0.5));
}

TEST_CASE("book: matches std::map reference on 200k random updates") {
  OrderBook fast;
  MapOrderBook ref;
  std::mt19937 rng(7);
  std::uniform_int_distribution<int> off(0, 60), q(0, 4);
  for (int i = 0; i < 200'000; ++i) {
    const bool bid = rng() & 1;
    const Px px = bid ? 1000 - off(rng) : 1001 + off(rng);
    const Qty qty = q(rng);  // 0 = delete (20% of updates)
    fast.apply(bid ? Side::Bid : Side::Ask, px, qty);
    ref.apply(bid ? Side::Bid : Side::Ask, px, qty);
    REQUIRE(fast.depth(Side::Bid) == ref.depth(Side::Bid));
    REQUIRE(fast.depth(Side::Ask) == ref.depth(Side::Ask));
    if (ref.has_bid()) {
      REQUIRE(fast.best_bid().price == ref.best_bid().price);
      REQUIRE(fast.best_bid().qty == ref.best_bid().qty);
    }
    if (ref.has_ask()) {
      REQUIRE(fast.best_ask().price == ref.best_ask().price);
      REQUIRE(fast.best_ask().qty == ref.best_ask().qty);
    }
  }
}
