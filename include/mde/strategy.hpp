#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "mde/order_book.hpp"

namespace mde {

struct StrategyConfig {
  std::size_t levels = 5;         // depth used for the imbalance signal
  double enter = 0.60;            // |imbalance| needed to open a position
  double exit = 0.0;              // close a long when imbalance < exit (short: > -exit)
  Qty clip = kScale / 100;        // order size (0.01 BTC)
  std::int64_t max_hold_ns = 30'000'000'000;  // force-close after 30 s
  std::int64_t cooldown_ns = 1'000'000'000;   // wait 1 s after closing
  double fee_bps = 0.0;           // taker fee per fill, basis points of notional
};

struct Fill {
  std::int64_t ts_ns;   // engine time of the decision
  Side side;            // Bid = we bought, Ask = we sold
  Px price;
  Qty qty;
  double imbalance;
  double realized_pnl;  // cumulative realised P&L (USD, after fees) after this fill
  std::string reason;
};

// Order-book-imbalance strategy with a paper broker.
// Fills are simulated as aggressive (taker) orders at the touch: buys at the
// best ask, sells at the best bid, for the configured clip size. No queue
// position or partial fills are modelled; that's stated in the README.
class ImbalanceStrategy {
 public:
  explicit ImbalanceStrategy(StrategyConfig cfg = {}) : cfg_(cfg) {}

  // Called after every book update. ts_ns is the engine clock (live) or the
  // recorded receive time (replay), so backtests are deterministic.
  void on_book(const OrderBook& book, std::int64_t ts_ns);
  // Close any open position at the current touch (end of run).
  void flatten(const OrderBook& book, std::int64_t ts_ns);

  const std::vector<Fill>& fills() const { return fills_; }
  int position() const { return pos_; }  // -1 short, 0 flat, +1 long
  double realized_pnl() const { return realized_; }
  double fees_paid() const { return fees_; }
  std::size_t round_trips() const { return round_trips_; }
  std::size_t winners() const { return winners_; }
  std::string summary() const;

 private:
  void trade(Side side, const Level& touch, std::int64_t ts, double imb, const char* reason);

  StrategyConfig cfg_;
  int pos_ = 0;
  Px entry_px_ = 0;
  std::int64_t entry_ts_ = 0;
  std::int64_t last_exit_ts_ = INT64_MIN / 2;
  double realized_ = 0;
  double fees_ = 0;
  double trip_pnl_start_ = 0;
  std::size_t round_trips_ = 0;
  std::size_t winners_ = 0;
  std::vector<Fill> fills_;
};

}  // namespace mde
