#include "mde/strategy.hpp"

#include <cstdio>

namespace mde {

void ImbalanceStrategy::trade(Side side, const Level& touch, std::int64_t ts, double imb,
                              const char* reason) {
  const double px = to_double(touch.price);
  const double qty = to_double(cfg_.clip);
  const double notional = px * qty;
  const double fee = notional * cfg_.fee_bps / 1e4;
  fees_ += fee;
  realized_ -= fee;

  const bool opening = pos_ == 0;
  if (opening) {
    pos_ = side == Side::Bid ? +1 : -1;
    entry_px_ = touch.price;
    entry_ts_ = ts;
    trip_pnl_start_ = realized_ + fee;  // P&L before this trip's entry fee
  } else {
    const double entry = to_double(entry_px_);
    realized_ += (pos_ > 0 ? (px - entry) : (entry - px)) * qty;
    pos_ = 0;
    last_exit_ts_ = ts;
    ++round_trips_;
    if (realized_ > trip_pnl_start_) ++winners_;
  }
  fills_.push_back(Fill{ts, side, touch.price, cfg_.clip, imb, realized_, reason});
}

void ImbalanceStrategy::on_book(const OrderBook& book, std::int64_t ts) {
  if (!book.has_bid() || !book.has_ask() || book.crossed()) return;
  const double imb = book.imbalance(cfg_.levels);

  if (pos_ == 0) {
    if (ts - last_exit_ts_ < cfg_.cooldown_ns) return;
    if (imb > cfg_.enter) trade(Side::Bid, book.best_ask(), ts, imb, "enter_long");
    else if (imb < -cfg_.enter) trade(Side::Ask, book.best_bid(), ts, imb, "enter_short");
    return;
  }
  const bool timeout = ts - entry_ts_ > cfg_.max_hold_ns;
  if (pos_ > 0 && (imb < cfg_.exit || timeout))
    trade(Side::Ask, book.best_bid(), ts, imb, timeout ? "timeout" : "signal_flip");
  else if (pos_ < 0 && (imb > -cfg_.exit || timeout))
    trade(Side::Bid, book.best_ask(), ts, imb, timeout ? "timeout" : "signal_flip");
}

void ImbalanceStrategy::flatten(const OrderBook& book, std::int64_t ts) {
  if (pos_ == 0 || !book.has_bid() || !book.has_ask()) return;
  const double imb = book.imbalance(cfg_.levels);
  if (pos_ > 0) trade(Side::Ask, book.best_bid(), ts, imb, "end_of_run");
  else trade(Side::Bid, book.best_ask(), ts, imb, "end_of_run");
}

std::string ImbalanceStrategy::summary() const {
  char buf[256];
  const double win = round_trips_ ? 100.0 * static_cast<double>(winners_) / static_cast<double>(round_trips_) : 0.0;
  std::snprintf(buf, sizeof buf,
                "round trips %zu | win rate %.1f%% | net P&L $%.2f | fees $%.2f | gross $%.2f",
                round_trips_, win, realized_, fees_, realized_ + fees_);
  return buf;
}

}  // namespace mde
