#include "mde/engine.hpp"

#include <cstdio>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif
#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace mde {

Engine::Engine(EngineConfig cfg, Store* store)
    : cfg_(cfg), store_(store), ring_(cfg.ring_capacity), strat_(cfg.strat) {
  scratch_.reserve(4096);
}

Engine::~Engine() { stop(); }

void Engine::start() {
  running_ = true;
  producer_done_ = false;
  th_ = std::thread([this] {
#if defined(__linux__)
    if (cfg_.pin_consumer_cpu >= 0) {
      cpu_set_t set;
      CPU_ZERO(&set);
      CPU_SET(cfg_.pin_consumer_cpu, &set);
      pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    }
#endif
#if defined(__APPLE__)
    // No core pinning on macOS; the closest lever is QoS, which keeps the thread
    // on performance cores and ahead of background work.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    consume();
  });
}

void Engine::stop() {
  if (!th_.joinable()) return;
  producer_done_.store(true, std::memory_order_seq_cst);
  wake_seq_.fetch_add(1, std::memory_order_seq_cst);  // wake a blocked consumer so it can exit
  wake_seq_.notify_one();
  th_.join();
  running_ = false;
}

void Engine::on_message(std::string_view msg, std::int64_t t_recv, std::int64_t t_market) {
  ++msgs_;
  scratch_.clear();
  if (parser_.parse(msg, t_recv, scratch_) != CoinbaseParser::Result::Events) {
    ++ignored_;
    return;
  }
  for (auto& e : scratch_) {
    e.t_market = t_market;
    e.t_enq = now_ns();
    while (!ring_.try_push(e)) {  // back-pressure: the book thread is behind
      ++full_spins_;
      cpu_relax();
    }
  }
  if (cfg_.idle == IdleMode::Block) {
    // seq_cst pairs with the consumer's sleeping_ store + ring re-check, so a wake-up can't be lost.
    wake_seq_.fetch_add(1, std::memory_order_seq_cst);
    if (sleeping_.load(std::memory_order_seq_cst)) wake_seq_.notify_one();
  }
  const std::size_t occ = ring_.size_approx();
  if (occ > max_occ_.load(std::memory_order_relaxed)) max_occ_.store(occ, std::memory_order_relaxed);
}

void Engine::maybe_report(std::int64_t now) {
  if (cfg_.quiet || cfg_.report_interval_ns <= 0) return;
  if (next_report_ == 0) {
    next_report_ = now + cfg_.report_interval_ns;
    return;
  }
  if (now < next_report_) return;
  next_report_ = now + cfg_.report_interval_ns;
  const Percentiles p = lat_.summary_since(LatencyRecorder::TickToBook, report_from_);
  const std::size_t n = lat_.count() - report_from_;
  report_from_ = lat_.count();
  if (book_.has_bid() && book_.has_ask()) {
    std::printf("[live] %6zu msgs/%.0fs | tick-to-book p50 %6.2f us p99 %7.2f us | bid %.2f ask %.2f | "
                "imb %+.2f | pos %+d | pnl $%.2f\n",
                n, cfg_.report_interval_ns / 1e9, p.p50 / 1e3, p.p99 / 1e3, to_double(book_.best_bid().price),
                to_double(book_.best_ask().price), book_.imbalance(cfg_.strat.levels), strat_.position(),
                strat_.realized_pnl());
    std::fflush(stdout);
  }
}

void Engine::consume() {
  MdEvent e{};
  std::uint32_t idle = 0;
  while (true) {
    if (!ring_.try_pop(e)) {
      if (producer_done_.load(std::memory_order_acquire) && ring_.size_approx() == 0) break;
      // Busy-poll briefly for lowest latency, then back off according to cfg_.idle.
      if (cfg_.idle == IdleMode::Spin || ++idle < 20'000) {
        cpu_relax();
      } else if (cfg_.idle == IdleMode::Yield) {
        std::this_thread::yield();
      } else {
        const std::uint32_t seen = wake_seq_.load(std::memory_order_seq_cst);
        sleeping_.store(true, std::memory_order_seq_cst);
        // Re-check after announcing we sleep: anything pushed before the producer
        // saw sleeping_ == false is visible here, anything after bumps wake_seq_.
        if (ring_.size_approx() == 0 && !producer_done_.load(std::memory_order_seq_cst))
          wake_seq_.wait(seen, std::memory_order_seq_cst);
        sleeping_.store(false, std::memory_order_relaxed);
      }
      continue;
    }
    idle = 0;
    const std::int64_t t_deq = now_ns();
    ++events_;

    switch (e.type) {
      case EventType::SnapshotBegin: book_.begin_snapshot(); break;
      case EventType::Level:
        if (book_.loading_snapshot()) book_.add_snapshot_level(e.side, e.price, e.qty);
        else book_.apply(e.side, e.price, e.qty);
        break;
      case EventType::Trade:
        ++trades_;
        if (store_) {
          StoreRow r{};
          r.kind = StoreRow::TradePrint;
          r.ts_ns = e.t_market;
          r.price = e.price;
          r.size = e.qty;
          r.side = e.side;
          store_->push(r);
        }
        break;
      case EventType::Heartbeat: break;
    }

    if (!e.end_of_msg) continue;
    if (book_.loading_snapshot()) book_.end_snapshot();  // a snapshot ends with its message

    // One wire message fully applied: record latency for each stage.
    const std::int64_t t_applied = now_ns();
    lat_.record(e.t_parsed - e.t_recv, t_deq - e.t_enq, t_applied - t_deq, t_applied - e.t_recv);

    if (first_mkt_ == 0) first_mkt_ = e.t_market;
    last_mkt_ = e.t_market;
    if (book_.crossed()) ++crossed_;

    if (cfg_.strategy) strat_.on_book(book_, e.t_market);

    if (store_ && e.t_market >= next_snap_ && book_.has_bid() && book_.has_ask()) {
      next_snap_ = e.t_market + cfg_.snapshot_interval_ns;
      StoreRow r{};
      r.kind = StoreRow::BookSnap;
      r.ts_ns = e.t_market;
      r.bid = book_.best_bid().price;
      r.ask = book_.best_ask().price;
      r.bid_qty = book_.best_bid().qty;
      r.ask_qty = book_.best_ask().qty;
      r.imbalance = book_.imbalance(cfg_.strat.levels);
      r.bid_depth = static_cast<std::uint32_t>(book_.depth(Side::Bid));
      r.ask_depth = static_cast<std::uint32_t>(book_.depth(Side::Ask));
      store_->push(r);
    }
    maybe_report(t_applied);
  }
  if (cfg_.strategy) strat_.flatten(book_, last_mkt_);
}

}  // namespace mde
