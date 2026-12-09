#include <doctest/doctest.h>

#include "mde/strategy.hpp"

using namespace mde;

TEST_CASE("strategy: enters long on bid-heavy book, exits on flip, books P&L") {
  StrategyConfig cfg;
  cfg.enter = 0.5;
  cfg.cooldown_ns = 0;
  cfg.clip = kScale;  // 1 unit
  ImbalanceStrategy s(cfg);
  OrderBook b;
  b.apply(Side::Bid, 100 * kScale, 9 * kScale);
  b.apply(Side::Ask, 101 * kScale, 1 * kScale);
  s.on_book(b, 1);
  REQUIRE(s.position() == 1);  // bought at ask = 101

  // Price moves up and the book flips ask-heavy.
  b.clear();
  b.apply(Side::Bid, 103 * kScale, 1 * kScale);
  b.apply(Side::Ask, 104 * kScale, 9 * kScale);
  s.on_book(b, 2);
  CHECK(s.position() == 0);  // sold at bid = 103
  CHECK(s.round_trips() == 1);
  CHECK(s.winners() == 1);
  CHECK(s.realized_pnl() == doctest::Approx(2.0));
  REQUIRE(s.fills().size() == 2);
}

TEST_CASE("strategy: fees reduce P&L and timeout closes the trade") {
  StrategyConfig cfg;
  cfg.enter = 0.5;
  cfg.fee_bps = 10;  // 0.1%
  cfg.clip = kScale;
  cfg.max_hold_ns = 100;
  ImbalanceStrategy s(cfg);
  OrderBook b;
  b.apply(Side::Bid, 100 * kScale, 1 * kScale);
  b.apply(Side::Ask, 100 * kScale + kScale / 100, 9 * kScale);
  s.on_book(b, 0);
  REQUIRE(s.position() == -1);  // short at bid 100
  s.on_book(b, 50);             // still short (signal holds, not timed out)
  CHECK(s.position() == -1);
  s.on_book(b, 200);            // timed out -> buy back at ask 100.01
  CHECK(s.position() == 0);
  CHECK(s.fills().back().reason == "timeout");
  CHECK(s.fees_paid() == doctest::Approx(0.1 + 0.10001));
  CHECK(s.realized_pnl() == doctest::Approx(-0.01 - 0.20001));
}
