#include "mde/order_book.hpp"

#include <algorithm>

namespace mde {

void OrderBook::clear() {
  bids_.clear();
  asks_.clear();
}

namespace {
// v is sorted so that the best price is at the back. `better(a, b)` is true when
// price a is better than price b for this side. The vector is therefore sorted
// "worst first", i.e. ascending by `better`.
template <typename Better>
inline void apply_side(std::vector<Level>& v, Px price, Qty qty, Better better) {
  // Fast path: most updates hit the best few levels, which sit at the back.
  // Scan backwards a few slots before falling back to binary search.
  const std::size_t n = v.size();
  std::size_t pos = n;  // insertion point: first index whose price is better than `price`
  constexpr std::size_t kLinear = 8;
  std::size_t i = n;
  std::size_t steps = 0;
  while (i > 0 && steps < kLinear && better(v[i - 1].price, price)) {
    --i;
    ++steps;
  }
  if (i > 0 && steps < kLinear) {
    pos = i;  // v[i-1] is not better than price
  } else if (i == 0) {
    pos = 0;
  } else {
    // Binary search in [0, i): find first element better than price.
    auto it = std::partition_point(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i),
                                   [&](const Level& l) { return !better(l.price, price); });
    pos = static_cast<std::size_t>(it - v.begin());
  }
  // Element at pos-1 (if any) is <= price in "better" order; check for exact match.
  if (pos > 0 && v[pos - 1].price == price) {
    if (qty == 0) v.erase(v.begin() + static_cast<std::ptrdiff_t>(pos - 1));
    else v[pos - 1].qty = qty;
    return;
  }
  if (qty == 0) return;  // delete of a level we don't have
  v.insert(v.begin() + static_cast<std::ptrdiff_t>(pos), Level{price, qty});
}
}  // namespace

void OrderBook::apply(Side side, Px price, Qty qty) {
  if (side == Side::Bid) {
    apply_side(bids_, price, qty, [](Px a, Px b) { return a > b; });  // higher bid is better
  } else {
    apply_side(asks_, price, qty, [](Px a, Px b) { return a < b; });  // lower ask is better
  }
}

Qty OrderBook::top_qty(Side s, std::size_t n) const {
  const auto& v = s == Side::Bid ? bids_ : asks_;
  Qty sum = 0;
  const std::size_t m = std::min(n, v.size());
  for (std::size_t i = 0; i < m; ++i) sum += v[v.size() - 1 - i].qty;
  return sum;
}

double OrderBook::imbalance(std::size_t n) const {
  const double b = static_cast<double>(top_qty(Side::Bid, n));
  const double a = static_cast<double>(top_qty(Side::Ask, n));
  if (a + b <= 0) return 0.0;
  return (b - a) / (a + b);
}

}  // namespace mde
