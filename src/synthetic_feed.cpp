#include <cstdio>
#include <random>
#include <string>

#include "mde/feeds.hpp"

namespace mde {

namespace {

// Prices are generated in integer cents (tick = $0.01) around $50,000.
struct SynthBook {
  std::int64_t best_bid = 5'000'000;  // cents
  std::int64_t best_ask = 5'000'001;
};

void px_str(std::int64_t cents, char* out, std::size_t n) {
  std::snprintf(out, n, "%lld.%02lld", static_cast<long long>(cents / 100), static_cast<long long>(cents % 100));
}

void append_update(std::string& s, bool bid, std::int64_t cents, double qty, bool& first) {
  char px[32], line[160];
  px_str(cents, px, sizeof px);
  std::snprintf(line, sizeof line,
                "%s{\"side\":\"%s\",\"event_time\":\"2026-12-03T00:00:00Z\",\"price_level\":\"%s\","
                "\"new_quantity\":\"%.8f\"}",
                first ? "" : ",", bid ? "bid" : "offer", px, qty);
  s += line;
  first = false;
}

std::string header(const char* channel, std::uint64_t seq) {
  char h[200];
  std::snprintf(h, sizeof h,
                "{\"channel\":\"%s\",\"client_id\":\"\",\"timestamp\":\"2026-12-03T00:00:00.000000Z\","
                "\"sequence_num\":%llu,\"events\":[",
                channel, static_cast<unsigned long long>(seq));
  return h;
}

}  // namespace

FeedStats run_synthetic(Engine& engine, const SynthOptions& opt) {
  FeedStats st;
  std::mt19937_64 rng(opt.seed);
  std::uniform_real_distribution<double> uni(0.0, 1.0);
  std::geometric_distribution<int> dist_ticks(0.35);  // most activity within a few ticks of the touch
  std::exponential_distribution<double> size_dist(4.0);

  Recorder rec;
  if (!opt.record_path.empty()) rec.open(opt.record_path);

  SynthBook b;
  std::uint64_t seq = 0;
  std::int64_t t_market = 1'000'000'000'000;  // arbitrary epoch for market time
  std::string msg;
  msg.reserve(1 << 16);

  auto emit = [&](const std::string& m) {
    const std::int64_t t = now_ns();
    if (rec.is_open()) rec.write(t_market, m);
    engine.on_message(m, t, t_market);
    ++st.messages;
  };

  const std::int64_t start = now_ns();

  // 1) Snapshot
  msg = header("l2_data", seq++);
  msg += "{\"type\":\"snapshot\",\"product_id\":\"BTC-USD\",\"updates\":[";
  bool first = true;
  for (int i = 0; i < opt.levels; ++i) append_update(msg, true, b.best_bid - i, 0.01 + size_dist(rng), first);
  for (int i = 0; i < opt.levels; ++i) append_update(msg, false, b.best_ask + i, 0.01 + size_dist(rng), first);
  msg += "]}]}";
  emit(msg);

  // 2) Incremental updates and trades
  for (std::uint64_t n = 1; n < opt.messages; ++n) {
    t_market += 1'000'000 + static_cast<std::int64_t>(uni(rng) * 4'000'000);  // 1-5 ms apart

    if (uni(rng) < 0.08) {  // a trade print at the touch
      const bool buy = uni(rng) < 0.5;
      char px[32], line[400];
      px_str(buy ? b.best_ask : b.best_bid, px, sizeof px);
      std::snprintf(line, sizeof line,
                    "{\"type\":\"update\",\"trades\":[{\"trade_id\":\"%llu\",\"product_id\":\"BTC-USD\","
                    "\"price\":\"%s\",\"size\":\"%.8f\",\"side\":\"%s\",\"time\":\"2026-12-03T00:00:00Z\"}]}]}",
                    static_cast<unsigned long long>(n), px, 0.0001 + size_dist(rng) / 10, buy ? "BUY" : "SELL");
      msg = header("market_trades", seq++);
      msg += line;
      emit(msg);
      continue;
    }

    msg = header("l2_data", seq++);
    msg += "{\"type\":\"update\",\"product_id\":\"BTC-USD\",\"updates\":[";
    first = true;
    const int k = 1 + static_cast<int>(uni(rng) * 4);
    for (int j = 0; j < k; ++j) {
      const bool bid = uni(rng) < 0.5;
      const double r = uni(rng);
      if (r < 0.10) {
        // Improve the touch by one tick (if the spread allows), moving the mid.
        if (b.best_ask - b.best_bid > 1) {
          if (bid) append_update(msg, true, ++b.best_bid, 0.01 + size_dist(rng), first);
          else append_update(msg, false, --b.best_ask, 0.01 + size_dist(rng), first);
        } else {
          // Spread is one tick: shift the whole touch instead.
          if (bid) {
            append_update(msg, false, b.best_ask, 0.0, first);  // ask level consumed
            ++b.best_ask;
            append_update(msg, false, b.best_ask, 0.01 + size_dist(rng), first);
          } else {
            append_update(msg, true, b.best_bid, 0.0, first);
            --b.best_bid;
            append_update(msg, true, b.best_bid, 0.01 + size_dist(rng), first);
          }
        }
      } else if (r < 0.18) {
        // Touch level cancelled: best price backs off by one tick.
        if (bid) {
          append_update(msg, true, b.best_bid, 0.0, first);
          --b.best_bid;
          append_update(msg, true, b.best_bid, 0.01 + size_dist(rng), first);
        } else {
          append_update(msg, false, b.best_ask, 0.0, first);
          ++b.best_ask;
          append_update(msg, false, b.best_ask, 0.01 + size_dist(rng), first);
        }
      } else {
        // Size change (or delete) a few ticks behind the touch.
        const int d = dist_ticks(rng);
        const std::int64_t px = bid ? b.best_bid - d : b.best_ask + d;
        const double q = (d > 0 && uni(rng) < 0.25) ? 0.0 : 0.01 + size_dist(rng);
        append_update(msg, bid, px, q, first);
      }
    }
    msg += "]}]}";
    emit(msg);
  }

  st.wall_ns = now_ns() - start;
  return st;
}

}  // namespace mde
