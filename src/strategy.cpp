#include "mde/strategy.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mde {

double ImbalanceStrategy::fill_price(Side side, const OrderBook& book) const {
  // Buying takes from the asks, selling from the bids.
  const Side take = side == Side::Bid ? Side::Ask : Side::Bid;
  if (!cfg_.depth_fills) return to_double(take == Side::Ask ? book.best_ask().price : book.best_bid().price);
  Qty left = cfg_.clip;
  double cost = 0;
  const std::size_t depth = book.depth(take);
  Level lv{};
  for (std::size_t i = 0; i < depth && left > 0; ++i) {
    lv = book.level(take, i);
    const Qty q = std::min(left, lv.qty);
    cost += to_double(lv.price) * to_double(q);
    left -= q;
  }
  if (left > 0) cost += to_double(lv.price) * to_double(left);  // book too thin: rest at the last level
  return cost / to_double(cfg_.clip);
}

void ImbalanceStrategy::execute(Side side, const OrderBook& book, std::int64_t ts, double imb, const char* reason) {
  const double px = fill_price(side, book);
  const double touch = to_double(side == Side::Bid ? book.best_ask().price : book.best_bid().price);
  const double qty = to_double(cfg_.clip);
  slippage_ += (side == Side::Bid ? px - touch : touch - px) * qty;
  const double fee = px * qty * cfg_.fee_bps / 1e4;
  fees_ += fee;
  realized_ -= fee;

  if (pos_ == 0) {
    pos_ = side == Side::Bid ? +1 : -1;
    entry_px_ = px;
    entry_ts_ = ts;
    trip_pnl_start_ = realized_ + fee;  // P&L before this trip's entry fee
  } else {
    realized_ += (pos_ > 0 ? (px - entry_px_) : (entry_px_ - px)) * qty;
    pos_ = 0;
    last_exit_ts_ = ts;
    ++round_trips_;
    if (realized_ > trip_pnl_start_) ++winners_;
  }
  fills_.push_back(Fill{ts, side, static_cast<Px>(std::llround(px * kScale)), cfg_.clip, imb, realized_, reason});
}

void ImbalanceStrategy::request(Side side, const OrderBook& book, std::int64_t ts, double imb, const char* reason) {
  if (cfg_.latency_ns <= 0) {
    execute(side, book, ts, imb, reason);
    return;
  }
  pending_ = true;
  pending_side_ = side;
  pending_due_ = ts + cfg_.latency_ns;
  pending_reason_ = reason;
}

void ImbalanceStrategy::on_book(const OrderBook& book, std::int64_t ts) {
  if (!book.has_bid() || !book.has_ask() || book.crossed()) return;
  const double imb = book.imbalance(cfg_.levels);

  if (pending_) {  // an order is in flight: it fills against the first book after it arrives
    if (ts >= pending_due_) {
      pending_ = false;
      execute(pending_side_, book, ts, imb, pending_reason_);
    }
    return;
  }

  if (pos_ == 0) {
    if (ts - last_exit_ts_ < cfg_.cooldown_ns) return;
    if (imb > cfg_.enter) request(Side::Bid, book, ts, imb, "enter_long");
    else if (imb < -cfg_.enter) request(Side::Ask, book, ts, imb, "enter_short");
    return;
  }
  const bool timeout = ts - entry_ts_ > cfg_.max_hold_ns;
  if (pos_ > 0 && (imb < cfg_.exit || timeout))
    request(Side::Ask, book, ts, imb, timeout ? "timeout" : "signal_flip");
  else if (pos_ < 0 && (imb > -cfg_.exit || timeout))
    request(Side::Bid, book, ts, imb, timeout ? "timeout" : "signal_flip");
}

void ImbalanceStrategy::flatten(const OrderBook& book, std::int64_t ts) {
  pending_ = false;  // an entry still in flight at the end never happened; an exit is done now
  if (pos_ == 0 || !book.has_bid() || !book.has_ask()) return;
  const double imb = book.imbalance(cfg_.levels);
  execute(pos_ > 0 ? Side::Ask : Side::Bid, book, ts, imb, "end_of_run");
}

std::string ImbalanceStrategy::summary() const {
  char buf[256];
  const double win = round_trips_ ? 100.0 * static_cast<double>(winners_) / static_cast<double>(round_trips_) : 0.0;
  std::snprintf(buf, sizeof buf,
                "round trips %zu | win rate %.1f%% | net P&L $%.2f | fees $%.2f | slippage $%.2f | gross $%.2f",
                round_trips_, win, realized_, fees_, slippage_, realized_ + fees_ + slippage_);
  return buf;
}

}  // namespace mde
