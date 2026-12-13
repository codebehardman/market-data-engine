// mde: low-latency market data engine + paper-trading backtester.
//
//   mde live   [--product BTC-USD] [--seconds 60] [--record data/capture.tsv]
//   mde replay --file data/capture.tsv [--realtime] [--speed 1.0]
//   mde synth  [--messages 1000000] [--record data/synth.tsv]
//
// Common options:
//   --out DIR          where latency.csv / fills.csv / summary.json go (default: out)
//   --db FILE          SQLite database (default: data/market.db, "none" to disable)
//   --no-strategy      only build the book
//   --enter X          imbalance threshold to open a position (default 0.6)
//   --levels N         book depth used for imbalance (default 5)
//   --fee-bps X        taker fee per fill in basis points (default 0)
//   --pin CPU          (Linux) pin the book thread to a CPU core
//   --quiet            no periodic stats lines
//   --fill MODE        paper fills: touch (default, whole clip at the best price) or depth (walk the book)
//   --clip X           paper order size in BTC (default 0.01)
//   --latency-ms X     decision -> fill delay for paper orders (default 0)
//   --idle MODE        book thread when idle: spin (default), block (low CPU), yield

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "mde/engine.hpp"
#include "mde/feeds.hpp"
#include "mde/store.hpp"

using namespace mde;
namespace fs = std::filesystem;

namespace {

struct Args {
  std::string mode;
  std::string product = "BTC-USD";
  int seconds = 60;
  std::string record;
  std::string file;
  bool realtime = false;
  double speed = 1.0;
  std::uint64_t messages = 1'000'000;
  std::string out = "out";
  std::string db = "data/market.db";
  bool strategy = true;
  StrategyConfig strat{};
  int pin = -1;
  bool quiet = false;
  IdleMode idle = IdleMode::Spin;
};

void usage() {
  std::puts(
      "usage:\n"
      "  mde live   [--product BTC-USD] [--seconds 60] [--record FILE]\n"
      "  mde replay --file FILE [--realtime] [--speed X]\n"
      "  mde synth  [--messages N] [--record FILE]\n"
      "options: --out DIR --db FILE|none --no-strategy --enter X --levels N --fee-bps X --clip X --fill touch|depth --latency-ms X --pin CPU --quiet --idle yield|spin|block");
}

bool parse_args(int argc, char** argv, Args& a) {
  if (argc < 2) return false;
  a.mode = argv[1];
  for (int i = 2; i < argc; ++i) {
    const std::string k = argv[i];
    auto next = [&]() -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", k.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (k == "--product") a.product = next();
    else if (k == "--seconds") a.seconds = std::atoi(next());
    else if (k == "--record") a.record = next();
    else if (k == "--file") a.file = next();
    else if (k == "--realtime") a.realtime = true;
    else if (k == "--speed") a.speed = std::atof(next());
    else if (k == "--messages") a.messages = std::strtoull(next(), nullptr, 10);
    else if (k == "--out") a.out = next();
    else if (k == "--db") a.db = next();
    else if (k == "--no-strategy") a.strategy = false;
    else if (k == "--enter") a.strat.enter = std::atof(next());
    else if (k == "--levels") a.strat.levels = static_cast<std::size_t>(std::atoi(next()));
    else if (k == "--fee-bps") a.strat.fee_bps = std::atof(next());
    else if (k == "--clip") a.strat.clip = static_cast<Qty>(std::llround(std::atof(next()) * kScale));
    else if (k == "--latency-ms") a.strat.latency_ns = static_cast<std::int64_t>(std::atof(next()) * 1e6);
    else if (k == "--fill") {
      const std::string m = next();
      if (m == "touch") a.strat.depth_fills = false;
      else if (m == "depth") a.strat.depth_fills = true;
      else return false;
    }
    else if (k == "--pin") a.pin = std::atoi(next());
    else if (k == "--quiet") a.quiet = true;
    else if (k == "--idle") {
      const std::string m = next();
      if (m == "yield") a.idle = IdleMode::Yield;
      else if (m == "spin") a.idle = IdleMode::Spin;
      else if (m == "block") a.idle = IdleMode::Block;
      else return false;
    }
    else {
      std::fprintf(stderr, "unknown option %s\n", k.c_str());
      return false;
    }
  }
  return a.mode == "live" || a.mode == "replay" || a.mode == "synth";
}

std::string pjson(const Percentiles& p) {
  char b[256];
  std::snprintf(b, sizeof b,
                "{\"count\":%zu,\"mean_ns\":%.0f,\"p50_ns\":%.0f,\"p90_ns\":%.0f,\"p99_ns\":%.0f,"
                "\"p999_ns\":%.0f,\"max_ns\":%.0f}",
                p.count, p.mean, p.p50, p.p90, p.p99, p.p999, p.max);
  return b;
}

}  // namespace

int main(int argc, char** argv) {
  Args a;
  if (!parse_args(argc, argv, a)) {
    usage();
    return 2;
  }
  if (a.mode == "replay" && a.file.empty()) {
    std::fprintf(stderr, "replay needs --file\n");
    return 2;
  }
  if (a.mode == "replay" && !fs::exists(a.file)) {
    std::fprintf(stderr, "capture file not found: %s\n", a.file.c_str());
    return 2;
  }
#ifndef MDE_HAVE_LIVE
  if (a.mode == "live") {
    std::fprintf(stderr, "built without the live feed (configure with -DMDE_LIVE=ON)\n");
    return 2;
  }
#endif

  fs::create_directories(a.out);
  if (!a.record.empty() && fs::path(a.record).has_parent_path())
    fs::create_directories(fs::path(a.record).parent_path());

  Store store;
  const bool use_db = a.db != "none";
  if (use_db) {
    if (fs::path(a.db).has_parent_path()) fs::create_directories(fs::path(a.db).parent_path());
    if (store.open(a.db, a.mode, a.product)) store.start();
  }

  EngineConfig cfg;
  cfg.strategy = a.strategy;
  cfg.strat = a.strat;
  cfg.pin_consumer_cpu = a.pin;
  cfg.idle = a.idle;
  cfg.quiet = a.quiet || a.mode != "live";
  Engine engine(cfg, store.is_open() ? &store : nullptr);
  engine.start();

  FeedStats fs_stats;
  if (a.mode == "live") {
#ifdef MDE_HAVE_LIVE
    LiveOptions o;
    o.product = a.product;
    o.seconds = a.seconds;
    o.record_path = a.record;
    fs_stats = run_live(engine, o);
#endif
  } else if (a.mode == "replay") {
    ReplayOptions o;
    o.path = a.file;
    o.realtime = a.realtime;
    o.speed = a.speed;
    fs_stats = run_replay(engine, o);
  } else {
    SynthOptions o;
    o.messages = a.messages;
    o.record_path = a.record;
    fs_stats = run_synthetic(engine, o);
  }

  engine.stop();
  const std::int64_t pipeline_ns = fs_stats.wall_ns;
  store.stop();
  if (store.is_open()) store.write_fills(engine.strategy().fills());

  // ---- report ----
  const auto& lat = engine.latency();
  const double secs = pipeline_ns / 1e9;
  const double rate = secs > 0 ? static_cast<double>(engine.messages()) / secs : 0;
  std::printf("\n=== %s run ===\n", a.mode.c_str());
  std::printf("messages %llu (book/trade msgs %zu, ignored %llu) | events %llu | %.2f s | %.0f msgs/s\n",
              static_cast<unsigned long long>(engine.messages()), lat.count(),
              static_cast<unsigned long long>(engine.ignored()),
              static_cast<unsigned long long>(engine.events()), secs, rate);
  std::printf("reconnects %llu | sequence gaps %llu | parse errors %llu | crossed-book msgs %llu | ring full spins %llu | "
              "ring max occupancy %zu/%zu\n",
              static_cast<unsigned long long>(engine.parser().reconnects()),
              static_cast<unsigned long long>(engine.parser().sequence_gaps()),
              static_cast<unsigned long long>(engine.parser().errors()),
              static_cast<unsigned long long>(engine.crossed_books()),
              static_cast<unsigned long long>(engine.ring_full_spins()), engine.ring_max_occupancy(),
              engine.ring_capacity());
  const auto& book = engine.book();
  if (book.has_bid() && book.has_ask())
    std::printf("final book: bid %.2f x %.8f | ask %.2f x %.8f | depth %zu/%zu\n",
                to_double(book.best_bid().price), to_double(book.best_bid().qty), to_double(book.best_ask().price),
                to_double(book.best_ask().qty), book.depth(Side::Bid), book.depth(Side::Ask));
  std::printf("\n%s", lat.table().c_str());
  if (a.strategy) std::printf("\nstrategy: %s\n", engine.strategy().summary().c_str());
  if (store.is_open())
    std::printf("sqlite: %llu rows written, %llu dropped -> %s (run_id %lld)\n",
                static_cast<unsigned long long>(store.rows_written()),
                static_cast<unsigned long long>(store.rows_dropped()), a.db.c_str(),
                static_cast<long long>(store.run_id()));

  lat.write_csv(a.out + "/latency.csv");
  {
    std::ofstream f(a.out + "/fills.csv");
    f << "ts_ns,side,price,qty,imbalance,realized_pnl,reason\n";
    for (const auto& x : engine.strategy().fills())
      f << x.ts_ns << ',' << (x.side == Side::Bid ? "BUY" : "SELL") << ',' << to_double(x.price) << ','
        << to_double(x.qty) << ',' << x.imbalance << ',' << x.realized_pnl << ',' << x.reason << '\n';
  }

  std::ostringstream js;
  const auto& s = engine.strategy();
  js << "{\n  \"mode\": \"" << a.mode << "\",\n  \"product\": \"" << a.product << "\",\n"
     << "  \"run_id\": " << store.run_id() << ",\n"
     << "  \"wall_seconds\": " << secs << ",\n"
     << "  \"market_seconds\": " << (engine.last_market_ns() - engine.first_market_ns()) / 1e9 << ",\n"
     << "  \"messages\": " << engine.messages() << ",\n  \"book_messages\": " << lat.count() << ",\n"
     << "  \"events\": " << engine.events() << ",\n  \"messages_per_sec\": " << rate << ",\n"
     << "  \"reconnects\": " << engine.parser().reconnects() << ",\n"
     << "  \"sequence_gaps\": " << engine.parser().sequence_gaps() << ",\n"
     << "  \"parse_errors\": " << engine.parser().errors() << ",\n"
     << "  \"crossed_book_msgs\": " << engine.crossed_books() << ",\n"
     << "  \"ring\": {\"capacity\": " << engine.ring_capacity() << ", \"max_occupancy\": "
     << engine.ring_max_occupancy() << ", \"full_spins\": " << engine.ring_full_spins() << "},\n"
     << "  \"latency\": {\n";
  for (int st = 0; st < LatencyRecorder::kStages; ++st)
    js << "    \"" << LatencyRecorder::stage_name(st) << "\": "
       << pjson(lat.summary(static_cast<LatencyRecorder::Stage>(st)))
       << (st + 1 < LatencyRecorder::kStages ? ",\n" : "\n");
  js << "  },\n  \"strategy\": {\"enabled\": " << (a.strategy ? "true" : "false")
     << ", \"round_trips\": " << s.round_trips() << ", \"winners\": " << s.winners()
     << ", \"net_pnl_usd\": " << s.realized_pnl() << ", \"fees_usd\": " << s.fees_paid()
     << ", \"slippage_usd\": " << s.slippage()
     << ", \"enter\": " << a.strat.enter << ", \"levels\": " << a.strat.levels
     << ", \"fee_bps\": " << a.strat.fee_bps << ", \"depth_fills\": " << (a.strat.depth_fills ? "true" : "false")
     << ", \"latency_ms\": " << a.strat.latency_ns / 1e6 << "},\n"
     << "  \"sqlite\": {\"rows_written\": " << store.rows_written() << ", \"rows_dropped\": " << store.rows_dropped()
     << "}\n}\n";
  std::ofstream(a.out + "/summary.json") << js.str();
  store.write_summary_json(js.str());
  std::printf("\nwrote %s/latency.csv, %s/fills.csv, %s/summary.json\n", a.out.c_str(), a.out.c_str(),
              a.out.c_str());
  return 0;
}
