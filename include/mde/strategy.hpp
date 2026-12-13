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
  // Execution realism (both off by default so earlier results stay reproducible):
  bool depth_fills = false;       // fill by walking the book (VWAP over levels) instead of
                                  // assuming the whole clip trades at the best price
  std::int64_t latency_ns = 0;    // decision -> fill delay: the order executes against the first
                                  // book at least this much later (market time, so replay is deterministic)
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
  // Cost of filling away from the best price (depth fills), USD. Already inside realized_pnl().
  double slippage() const { return slippage_; }
  std::size_t round_trips() const { return round_trips_; }
  std::size_t winners() const { return winners_; }
  std::string summary() const;

 private:
  // Decide to trade now; executes immediately or after cfg_.latency_ns.
  void request(Side side, const OrderBook& book, std::int64_t ts, double imb, const char* reason);
  void execute(Side side, const OrderBook& book, std::int64_t ts, double imb, const char* reason);
  // Average price for buying (side == Bid) or selling the clip against this book, in USD.
  double fill_price(Side side, const OrderBook& book) const;

  StrategyConfig cfg_;
  int pos_ = 0;
  double entry_px_ = 0;
  std::int64_t entry_ts_ = 0;
  std::int64_t last_exit_ts_ = INT64_MIN / 2;
  double realized_ = 0;
  double fees_ = 0;
  double slippage_ = 0;
  // An order decided but not yet executed (latency_ns > 0).
  bool pending_ = false;
  Side pending_side_ = Side::Bid;
  std::int64_t pending_due_ = 0;
  const char* pending_reason_ = "";
  double trip_pnl_start_ = 0;
  std::size_t round_trips_ = 0;
  std::size_t winners_ = 0;
  std::vector<Fill> fills_;
};

}  // namespace mde
