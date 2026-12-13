#pragma once
#include <cstddef>
#include <map>
#include <vector>

#include "mde/types.hpp"

namespace mde {

struct Level {
  Px price;
  Qty qty;
};

// Price-level limit order book (L2: aggregated quantity per price).
//
// Each side is a contiguous sorted std::vector with the best price at the
// BACK (bids ascending, asks descending). Almost all market activity happens
// near the top of the book, so inserts/erases there touch the end of the
// vector and move very little memory, and best bid/ask is O(1).
// Lookups use binary search. This is much more cache-friendly than a
// node-based std::map (see bench_book for the comparison).
class OrderBook {
 public:
  void clear();
  // Set quantity at a price; qty == 0 deletes the level.
  void apply(Side side, Px price, Qty qty);

  // Bulk snapshot load. Exchanges send snapshots best price first, which is the
  // worst order for apply() (every level would be inserted at the front of the
  // vector: O(n^2) memmove for ~40k levels). Instead, levels are appended
  // unsorted and sorted once in end_snapshot(). The result is identical to
  // clear() followed by apply() for each level in order.
  void begin_snapshot();
  void add_snapshot_level(Side side, Px price, Qty qty);
  void end_snapshot();
  bool loading_snapshot() const { return loading_; }

  bool has_bid() const { return !bids_.empty(); }
  bool has_ask() const { return !asks_.empty(); }
  Level best_bid() const { return bids_.back(); }
  Level best_ask() const { return asks_.back(); }
  std::size_t depth(Side s) const { return s == Side::Bid ? bids_.size() : asks_.size(); }

  // Level i from the top (0 = best). Caller checks depth().
  Level level(Side s, std::size_t i) const {
    const auto& v = s == Side::Bid ? bids_ : asks_;
    return v[v.size() - 1 - i];
  }

  // Sum of quantity over the top n levels.
  Qty top_qty(Side s, std::size_t n) const;

  // (bidQty - askQty) / (bidQty + askQty) over the top n levels, in [-1, 1].
  double imbalance(std::size_t n) const;

  bool crossed() const {
    return has_bid() && has_ask() && best_bid().price >= best_ask().price;
  }

 private:
  std::vector<Level> bids_;  // ascending price, best bid at back
  std::vector<Level> asks_;  // descending price, best ask at back
  bool loading_ = false;     // between begin_snapshot() and end_snapshot(): unsorted
};

// Reference implementation on std::map, kept for correctness tests and
// the benchmark. Same interface subset.
class MapOrderBook {
 public:
  void clear() {
    bids_.clear();
    asks_.clear();
  }
  void apply(Side side, Px price, Qty qty) {
    if (side == Side::Bid) {
      if (qty == 0) bids_.erase(price); else bids_[price] = qty;
    } else {
      if (qty == 0) asks_.erase(price); else asks_[price] = qty;
    }
  }
  Level best_bid() const { return {bids_.begin()->first, bids_.begin()->second}; }
  Level best_ask() const { return {asks_.begin()->first, asks_.begin()->second}; }
  bool has_bid() const { return !bids_.empty(); }
  bool has_ask() const { return !asks_.empty(); }
  std::size_t depth(Side s) const { return s == Side::Bid ? bids_.size() : asks_.size(); }

 private:
  std::map<Px, Qty, std::greater<Px>> bids_;
  std::map<Px, Qty> asks_;
};

}  // namespace mde
