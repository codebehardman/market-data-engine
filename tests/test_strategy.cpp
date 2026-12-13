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

TEST_CASE("strategy: depth fills walk the book and report slippage") {
  StrategyConfig cfg;
  cfg.enter = 0.5;
  cfg.clip = 3 * kScale;  // 3 units
  cfg.depth_fills = true;
  ImbalanceStrategy s(cfg);
  OrderBook b;
  b.apply(Side::Bid, 100 * kScale, 50 * kScale);
  b.apply(Side::Ask, 101 * kScale, 1 * kScale);  // only 1 unit at the best ask
  b.apply(Side::Ask, 102 * kScale, 1 * kScale);
  b.apply(Side::Ask, 104 * kScale, 5 * kScale);
  s.on_book(b, 1);
  REQUIRE(s.position() == 1);
  // 1 @ 101 + 1 @ 102 + 1 @ 104 = 307 / 3
  CHECK(to_double(s.fills().back().price) == doctest::Approx(307.0 / 3));
  CHECK(s.slippage() == doctest::Approx(307.0 - 3 * 101.0));  // vs 3 @ the touch
}

TEST_CASE("strategy: latency fills against the book after the delay") {
  StrategyConfig cfg;
  cfg.enter = 0.5;
  cfg.cooldown_ns = 0;
  cfg.clip = kScale;
  cfg.latency_ns = 50;
  ImbalanceStrategy s(cfg);
  OrderBook b;
  b.apply(Side::Bid, 100 * kScale, 9 * kScale);
  b.apply(Side::Ask, 101 * kScale, 1 * kScale);
  s.on_book(b, 0);  // decides to buy at t=0, order in flight until t=50
  CHECK(s.position() == 0);
  CHECK(s.fills().empty());

  b.clear();  // the market moves before the order arrives
  b.apply(Side::Bid, 102 * kScale, 9 * kScale);
  b.apply(Side::Ask, 103 * kScale, 1 * kScale);
  s.on_book(b, 30);  // too early
  CHECK(s.position() == 0);
  s.on_book(b, 60);  // arrives: fills at the ask now on the book, 103 (not 101)
  REQUIRE(s.position() == 1);
  CHECK(to_double(s.fills().back().price) == doctest::Approx(103.0));

  // An entry still in flight at the end of the run never fills.
  ImbalanceStrategy s2(cfg);
  s2.on_book(b, 0);
  s2.flatten(b, 10);
  CHECK(s2.position() == 0);
  CHECK(s2.fills().empty());
}
