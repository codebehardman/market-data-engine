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
