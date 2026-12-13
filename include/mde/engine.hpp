#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "mde/coinbase_parser.hpp"
#include "mde/latency.hpp"
#include "mde/order_book.hpp"
#include "mde/spsc_ring.hpp"
#include "mde/store.hpp"
#include "mde/strategy.hpp"

namespace mde {

// What the book thread does when the ring is empty.
//   Spin:  busy-poll forever. Default: lowest latency. Uses one full core.
//   Block: spin briefly, then sleep on an atomic until the feed thread wakes it.
//          About 1% CPU when idle, but each wake-up adds roughly 15 us on macOS.
//   Yield: spin briefly, then sched_yield() in a loop. Kept for comparison: it uses
//          as much CPU as Spin (mostly in the kernel) with a worse tail.
enum class IdleMode { Yield, Spin, Block };

struct EngineConfig {
  std::size_t ring_capacity = 1 << 16;
  bool strategy = true;
  StrategyConfig strat{};
  std::int64_t snapshot_interval_ns = 100'000'000;  // sample top of book to SQL every 100 ms
  std::int64_t report_interval_ns = 5'000'000'000;  // live stats line every 5 s (0 = off)
  int pin_consumer_cpu = -1;                        // Linux only: pin book thread to a core
  bool quiet = false;
  IdleMode idle = IdleMode::Spin;
};

// The pipeline:
//
//   feed thread                      book thread                 store thread
//   -----------                      -----------                 ------------
//   wire msg -> parse (simdjson) --> SpscRing<MdEvent> --> OrderBook.apply --> SpscRing<StoreRow> --> SQLite
//              stamps t_recv,           (lock-free)        strategy.on_book
//              t_parsed, t_enq                             latency samples
//
// on_message() is called on the feed thread (the single producer).
// The book thread is the single consumer.
class Engine {
 public:
  explicit Engine(EngineConfig cfg, Store* store = nullptr);
  ~Engine();

  void start();  // launches the book thread
  void stop();   // waits until the ring is drained, then joins

  // Producer side. t_market = capture time (replay) or t_recv (live).
  void on_message(std::string_view msg, std::int64_t t_recv, std::int64_t t_market);

  // Results (read after stop()).
  const OrderBook& book() const { return book_; }
  const LatencyRecorder& latency() const { return lat_; }
  const ImbalanceStrategy& strategy() const { return strat_; }
  ImbalanceStrategy& strategy() { return strat_; }
  const CoinbaseParser& parser() const { return parser_; }
  std::uint64_t messages() const { return msgs_; }
  std::uint64_t events() const { return events_; }
  std::uint64_t ignored() const { return ignored_; }
  std::uint64_t ring_full_spins() const { return full_spins_; }
  std::size_t ring_capacity() const { return ring_.capacity(); }
  std::size_t ring_max_occupancy() const { return max_occ_.load(); }
  std::uint64_t trades_seen() const { return trades_; }
  std::uint64_t crossed_books() const { return crossed_; }
  std::int64_t first_market_ns() const { return first_mkt_; }
  std::int64_t last_market_ns() const { return last_mkt_; }

 private:
  void consume();
  void maybe_report(std::int64_t now);

  EngineConfig cfg_;
  Store* store_;
  SpscRing<MdEvent> ring_;
  CoinbaseParser parser_;          // producer-owned
  std::vector<MdEvent> scratch_;   // producer-owned
  std::uint64_t msgs_ = 0, ignored_ = 0, full_spins_ = 0;  // producer-owned

  OrderBook book_;                 // consumer-owned
  LatencyRecorder lat_;            // consumer-owned
  ImbalanceStrategy strat_;        // consumer-owned
  std::uint64_t events_ = 0, trades_ = 0, crossed_ = 0;     // consumer-owned
  std::int64_t first_mkt_ = 0, last_mkt_ = 0, next_snap_ = 0;
  std::int64_t next_report_ = 0;
  std::size_t report_from_ = 0;
  std::atomic<std::size_t> max_occ_{0};

  std::thread th_;
  std::atomic<bool> running_{false};
  std::atomic<bool> producer_done_{false};
  // IdleMode::Block: producer bumps wake_seq_ after each message and notifies if the consumer sleeps.
  std::atomic<std::uint32_t> wake_seq_{0};
  std::atomic<bool> sleeping_{false};
};

}  // namespace mde
