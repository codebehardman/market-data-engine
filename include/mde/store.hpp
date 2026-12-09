#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "mde/spsc_ring.hpp"
#include "mde/strategy.hpp"
#include "mde/types.hpp"

struct sqlite3;
struct sqlite3_stmt;

namespace mde {

// One row headed for SQLite. Trivially copyable so it can ride an SpscRing.
struct StoreRow {
  enum Kind : std::uint8_t { BookSnap, TradePrint } kind;
  std::int64_t ts_ns;  // market time
  // BookSnap
  Px bid, ask;
  Qty bid_qty, ask_qty;
  double imbalance;
  std::uint32_t bid_depth, ask_depth;
  // TradePrint
  Px price;
  Qty size;
  Side side;
};

// SQLite writer running on its own thread so disk I/O never blocks the book
// thread. Rows arrive through a lock-free ring and are written in batched
// transactions. If the ring is full the row is dropped and counted (the hot
// path never waits on the database).
class Store {
 public:
  Store() : ring_(1 << 16) {}
  ~Store();

  bool open(const std::string& path, const std::string& mode, const std::string& product);
  void start();
  void stop();  // drains the ring, commits, joins the thread

  bool push(const StoreRow& r) {
    if (ring_.try_push(r)) return true;
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }

  // Called once at the end of a run (not on the hot path).
  void write_fills(const std::vector<Fill>& fills);
  void write_summary_json(const std::string& json);

  std::int64_t run_id() const { return run_id_; }
  std::uint64_t rows_written() const { return written_; }
  std::uint64_t rows_dropped() const { return dropped_.load(); }
  bool is_open() const { return db_ != nullptr; }

 private:
  void loop();
  void exec(const char* sql);

  sqlite3* db_ = nullptr;
  sqlite3_stmt* ins_book_ = nullptr;
  sqlite3_stmt* ins_trade_ = nullptr;
  SpscRing<StoreRow> ring_;
  std::thread th_;
  std::atomic<bool> stop_{false};
  std::atomic<std::uint64_t> dropped_{0};
  std::uint64_t written_ = 0;
  std::int64_t run_id_ = 0;
};

}  // namespace mde
