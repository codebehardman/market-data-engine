#include "mde/store.hpp"

#include <sqlite3.h>

#include <chrono>
#include <cstdio>

namespace mde {

Store::~Store() {
  stop();
  if (ins_book_) sqlite3_finalize(ins_book_);
  if (ins_trade_) sqlite3_finalize(ins_trade_);
  if (db_) sqlite3_close(db_);
}

void Store::exec(const char* sql) {
  char* err = nullptr;
  if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
    std::fprintf(stderr, "[store] sqlite error: %s\n", err ? err : "?");
    sqlite3_free(err);
  }
}

bool Store::open(const std::string& path, const std::string& mode, const std::string& product) {
  if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
    std::fprintf(stderr, "[store] cannot open %s\n", path.c_str());
    db_ = nullptr;
    return false;
  }
  exec("PRAGMA journal_mode=WAL;");
  exec("PRAGMA synchronous=NORMAL;");
  exec(
      "CREATE TABLE IF NOT EXISTS runs (run_id INTEGER PRIMARY KEY, mode TEXT, product TEXT,"
      " started_unix_ms INTEGER, summary_json TEXT);"
      "CREATE TABLE IF NOT EXISTS book_snapshots (run_id INTEGER, ts_ns INTEGER, bid REAL, ask REAL,"
      " bid_qty REAL, ask_qty REAL, mid REAL, spread REAL, imbalance REAL, bid_depth INTEGER,"
      " ask_depth INTEGER);"
      "CREATE TABLE IF NOT EXISTS trades (run_id INTEGER, ts_ns INTEGER, price REAL, size REAL,"
      " side TEXT);"
      "CREATE TABLE IF NOT EXISTS fills (run_id INTEGER, ts_ns INTEGER, side TEXT, price REAL,"
      " qty REAL, imbalance REAL, realized_pnl REAL, reason TEXT);"
      "CREATE INDEX IF NOT EXISTS idx_book_run_ts ON book_snapshots(run_id, ts_ns);"
      "CREATE INDEX IF NOT EXISTS idx_trades_run_ts ON trades(run_id, ts_ns);");

  run_id_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count();
  sqlite3_stmt* st = nullptr;
  sqlite3_prepare_v2(db_, "INSERT INTO runs(run_id, mode, product, started_unix_ms) VALUES(?,?,?,?)", -1,
                     &st, nullptr);
  sqlite3_bind_int64(st, 1, run_id_);
  sqlite3_bind_text(st, 2, mode.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 3, product.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 4, run_id_);
  sqlite3_step(st);
  sqlite3_finalize(st);

  sqlite3_prepare_v2(db_,
                     "INSERT INTO book_snapshots VALUES(?,?,?,?,?,?,?,?,?,?,?)", -1, &ins_book_, nullptr);
  sqlite3_prepare_v2(db_, "INSERT INTO trades VALUES(?,?,?,?,?)", -1, &ins_trade_, nullptr);
  return true;
}

void Store::start() {
  if (!db_) return;
  stop_ = false;
  th_ = std::thread([this] { loop(); });
}

void Store::stop() {
  if (!th_.joinable()) return;
  stop_ = true;
  th_.join();
}

void Store::loop() {
  StoreRow r{};
  while (true) {
    const bool stopping = stop_.load(std::memory_order_acquire);
    std::size_t n = 0;
    exec("BEGIN;");
    while (n < 5000 && ring_.try_pop(r)) {
      if (r.kind == StoreRow::BookSnap) {
        const double bid = to_double(r.bid), ask = to_double(r.ask);
        sqlite3_bind_int64(ins_book_, 1, run_id_);
        sqlite3_bind_int64(ins_book_, 2, r.ts_ns);
        sqlite3_bind_double(ins_book_, 3, bid);
        sqlite3_bind_double(ins_book_, 4, ask);
        sqlite3_bind_double(ins_book_, 5, to_double(r.bid_qty));
        sqlite3_bind_double(ins_book_, 6, to_double(r.ask_qty));
        sqlite3_bind_double(ins_book_, 7, (bid + ask) / 2);
        sqlite3_bind_double(ins_book_, 8, ask - bid);
        sqlite3_bind_double(ins_book_, 9, r.imbalance);
        sqlite3_bind_int(ins_book_, 10, static_cast<int>(r.bid_depth));
        sqlite3_bind_int(ins_book_, 11, static_cast<int>(r.ask_depth));
        sqlite3_step(ins_book_);
        sqlite3_reset(ins_book_);
      } else {
        sqlite3_bind_int64(ins_trade_, 1, run_id_);
        sqlite3_bind_int64(ins_trade_, 2, r.ts_ns);
        sqlite3_bind_double(ins_trade_, 3, to_double(r.price));
        sqlite3_bind_double(ins_trade_, 4, to_double(r.size));
        sqlite3_bind_text(ins_trade_, 5, r.side == Side::Bid ? "BUY" : "SELL", -1, SQLITE_STATIC);
        sqlite3_step(ins_trade_);
        sqlite3_reset(ins_trade_);
      }
      ++n;
    }
    exec("COMMIT;");
    written_ += n;
    if (n == 0) {
      if (stopping) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
}

void Store::write_fills(const std::vector<Fill>& fills) {
  if (!db_) return;
  sqlite3_stmt* st = nullptr;
  sqlite3_prepare_v2(db_, "INSERT INTO fills VALUES(?,?,?,?,?,?,?,?)", -1, &st, nullptr);
  exec("BEGIN;");
  for (const auto& f : fills) {
    sqlite3_bind_int64(st, 1, run_id_);
    sqlite3_bind_int64(st, 2, f.ts_ns);
    sqlite3_bind_text(st, 3, f.side == Side::Bid ? "BUY" : "SELL", -1, SQLITE_STATIC);
    sqlite3_bind_double(st, 4, to_double(f.price));
    sqlite3_bind_double(st, 5, to_double(f.qty));
    sqlite3_bind_double(st, 6, f.imbalance);
    sqlite3_bind_double(st, 7, f.realized_pnl);
    sqlite3_bind_text(st, 8, f.reason.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_reset(st);
  }
  exec("COMMIT;");
  sqlite3_finalize(st);
}

void Store::write_summary_json(const std::string& json) {
  if (!db_) return;
  sqlite3_stmt* st = nullptr;
  sqlite3_prepare_v2(db_, "UPDATE runs SET summary_json=? WHERE run_id=?", -1, &st, nullptr);
  sqlite3_bind_text(st, 1, json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 2, run_id_);
  sqlite3_step(st);
  sqlite3_finalize(st);
}

}  // namespace mde
