#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>

#include "mde/engine.hpp"
#include "mde/feeds.hpp"

using namespace mde;

TEST_CASE("pipeline: synthetic stream -> record -> replay gives the identical book") {
  const std::string cap = (std::filesystem::temp_directory_path() / "mde_test_capture.tsv").string();
  std::remove(cap.c_str());

  EngineConfig cfg;
  cfg.quiet = true;

  Engine live(cfg);
  live.start();
  SynthOptions so;
  so.messages = 50'000;
  so.record_path = cap;
  const FeedStats a = run_synthetic(live, so);
  live.stop();
  CHECK(a.messages == 50'000);
  CHECK(live.latency().count() == 50'000);
  CHECK(live.crossed_books() == 0);
  CHECK(live.parser().sequence_gaps() == 0);

  Engine replay(cfg);
  replay.start();
  ReplayOptions ro;
  ro.path = cap;
  const FeedStats b = run_replay(replay, ro);
  replay.stop();
  CHECK(b.messages == 50'000);

  // Same final book on both sides...
  REQUIRE(live.book().depth(Side::Bid) == replay.book().depth(Side::Bid));
  REQUIRE(live.book().depth(Side::Ask) == replay.book().depth(Side::Ask));
  for (std::size_t i = 0; i < live.book().depth(Side::Bid); ++i) {
    CHECK(live.book().level(Side::Bid, i).price == replay.book().level(Side::Bid, i).price);
    CHECK(live.book().level(Side::Bid, i).qty == replay.book().level(Side::Bid, i).qty);
  }
  // ...and a deterministic backtest: identical fills and P&L.
  CHECK(live.strategy().fills().size() == replay.strategy().fills().size());
  CHECK(live.strategy().realized_pnl() == doctest::Approx(replay.strategy().realized_pnl()));
  std::remove(cap.c_str());
}

#include <fstream>
#include <thread>

// IdleMode::Block puts the book thread to sleep when the ring is empty. Feed a
// capture with pauses long enough for it to fall asleep many times, and check that
// no message is lost or stuck (a missed wake-up would hang stop() or drop counts)
// and that the book matches a busy-polling engine fed the same messages.
TEST_CASE("pipeline: blocking idle mode wakes up for every message") {
  const std::string cap = (std::filesystem::temp_directory_path() / "mde_test_block.tsv").string();
  std::remove(cap.c_str());
  {
    EngineConfig gen_cfg;
    gen_cfg.quiet = true;
    Engine gen(gen_cfg);
    gen.start();
    SynthOptions so;
    so.messages = 3'000;
    so.record_path = cap;
    run_synthetic(gen, so);
    gen.stop();
  }

  EngineConfig cfg;
  cfg.quiet = true;
  cfg.idle = IdleMode::Block;
  Engine blocking(cfg);
  cfg.idle = IdleMode::Spin;
  Engine spinning(cfg);
  blocking.start();
  spinning.start();

  std::ifstream in(cap);
  std::string line;
  std::size_t n = 0;
  while (std::getline(in, line)) {
    const auto tab = line.find('\t');
    REQUIRE(tab != std::string::npos);
    const std::int64_t t_cap = std::stoll(line.substr(0, tab));
    const std::string_view msg(line.data() + tab + 1, line.size() - tab - 1);
    blocking.on_message(msg, now_ns(), t_cap);
    spinning.on_message(msg, now_ns(), t_cap);
    // Every 10th message, pause well past the spin budget so the consumer sleeps.
    if (++n % 10 == 0) std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  blocking.stop();
  spinning.stop();

  CHECK(n == 3'000);
  CHECK(blocking.latency().count() == spinning.latency().count());
  CHECK(blocking.events() == spinning.events());
  REQUIRE(blocking.book().depth(Side::Bid) == spinning.book().depth(Side::Bid));
  REQUIRE(blocking.book().depth(Side::Ask) == spinning.book().depth(Side::Ask));
  for (std::size_t i = 0; i < blocking.book().depth(Side::Ask); ++i) {
    CHECK(blocking.book().level(Side::Ask, i).price == spinning.book().level(Side::Ask, i).price);
    CHECK(blocking.book().level(Side::Ask, i).qty == spinning.book().level(Side::Ask, i).qty);
  }
  std::remove(cap.c_str());
}

// A ".gz" capture is written compressed by a background thread and replays to
// the identical book.
TEST_CASE("pipeline: gzip capture round-trips") {
  const std::string cap = (std::filesystem::temp_directory_path() / "mde_test_capture.tsv.gz").string();
  std::remove(cap.c_str());
  EngineConfig cfg;
  cfg.quiet = true;
  Engine live(cfg);
  live.start();
  SynthOptions so;
  so.messages = 20'000;
  so.record_path = cap;
  run_synthetic(live, so);
  live.stop();

  Engine replay(cfg);
  replay.start();
  ReplayOptions ro;
  ro.path = cap;
  const FeedStats b = run_replay(replay, ro);
  replay.stop();
  CHECK(b.messages == 20'000);
  REQUIRE(live.book().depth(Side::Bid) == replay.book().depth(Side::Bid));
  REQUIRE(live.book().depth(Side::Ask) == replay.book().depth(Side::Ask));
  CHECK(live.book().best_bid().price == replay.book().best_bid().price);
  CHECK(live.book().best_ask().qty == replay.book().best_ask().qty);
  CHECK(live.strategy().realized_pnl() == doctest::Approx(replay.strategy().realized_pnl()));
  std::remove(cap.c_str());
}
