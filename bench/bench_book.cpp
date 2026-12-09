// Order book update cost: sorted-vector book vs std::map book on a
// realistic stream (activity concentrated near the touch).
#include <cstdio>
#include <random>
#include <vector>

#include "mde/order_book.hpp"

using namespace mde;

struct Upd { Side s; Px p; Qty q; };

template <typename Book>
double bench(const std::vector<Upd>& ups, int reps, Px& sink) {
  double best = 1e18;
  for (int r = 0; r < reps; ++r) {
    Book b;
    const std::int64_t t0 = now_ns();
    for (const auto& u : ups) {
      b.apply(u.s, u.p, u.q);
      if (b.has_bid()) sink += b.best_bid().price;  // read the top like the strategy does
    }
    const double ns = static_cast<double>(now_ns() - t0) / ups.size();
    if (ns < best) best = ns;
  }
  return best;
}

int main() {
  std::mt19937_64 rng(1);
  std::geometric_distribution<int> dist(0.15);
  std::uniform_real_distribution<double> uni(0, 1);
  std::vector<Upd> ups;
  // Seed a 2,000-level-per-side book, then 5M near-touch updates.
  for (int i = 0; i < 2000; ++i) {
    ups.push_back({Side::Bid, 5'000'000 - i, 100});
    ups.push_back({Side::Ask, 5'000'001 + i, 100});
  }
  for (int i = 0; i < 5'000'000; ++i) {
    const bool bid = uni(rng) < 0.5;
    const int d = dist(rng);
    const Px p = bid ? 5'000'000 - d : 5'000'001 + d;
    const Qty q = uni(rng) < 0.2 ? 0 : 1 + static_cast<Qty>(uni(rng) * 1000);
    ups.push_back({bid ? Side::Bid : Side::Ask, p, q});
  }
  Px sink = 0;
  const double v = bench<OrderBook>(ups, 3, sink);
  const double m = bench<MapOrderBook>(ups, 3, sink);
  std::printf("%zu updates (2,000 levels/side, activity near the touch)\n", ups.size());
  std::printf("sorted-vector book : %6.1f ns/update\n", v);
  std::printf("std::map book      : %6.1f ns/update\n", m);
  std::printf("speedup            : %.1fx   (sink %lld)\n", m / v, static_cast<long long>(sink % 7));
}
