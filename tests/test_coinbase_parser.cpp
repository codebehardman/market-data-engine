#include <doctest/doctest.h>

#include "mde/coinbase_parser.hpp"

using namespace mde;

static const char* kSnapshot =
    R"({"channel":"l2_data","client_id":"","timestamp":"2023-02-09T20:32:50.714964855Z","sequence_num":0,)"
    R"("events":[{"type":"snapshot","product_id":"BTC-USD","updates":[)"
    R"({"side":"bid","event_time":"1970-01-01T00:00:00Z","price_level":"21921.73","new_quantity":"0.06317902"},)"
    R"({"side":"bid","event_time":"1970-01-01T00:00:00Z","price_level":"21921.30","new_quantity":"0.02"},)"
    R"({"side":"offer","event_time":"1970-01-01T00:00:00Z","price_level":"21921.74","new_quantity":"0.5"}]}]})";

static const char* kUpdate =
    R"({"channel":"l2_data","client_id":"","timestamp":"2023-02-09T20:32:50.8Z","sequence_num":1,)"
    R"("events":[{"type":"update","product_id":"BTC-USD","updates":[)"
    R"({"side":"bid","event_time":"2023-02-09T20:32:50.7Z","price_level":"21921.73","new_quantity":"0"}]}]})";

static const char* kTrades =
    R"({"channel":"market_trades","client_id":"","timestamp":"2023-02-09T20:19:35.39625135Z","sequence_num":2,)"
    R"("events":[{"type":"update","trades":[{"trade_id":"000000000","product_id":"BTC-USD","price":"21921.74",)"
    R"("size":"0.3","side":"BUY","time":"2019-08-14T20:42:27.265Z"}]}]})";

TEST_CASE("parser: l2 snapshot") {
  CoinbaseParser p;
  std::vector<MdEvent> ev;
  REQUIRE(p.parse(kSnapshot, 123, ev) == CoinbaseParser::Result::Events);
  REQUIRE(ev.size() == 4);
  CHECK(ev[0].type == EventType::SnapshotBegin);
  CHECK(ev[1].type == EventType::Level);
  CHECK(ev[1].side == Side::Bid);
  CHECK(ev[1].price == 2'192'173'000'000);
  CHECK(ev[1].qty == 6'317'902);
  CHECK(ev[3].side == Side::Ask);
  CHECK(ev[3].t_recv == 123);
  CHECK(ev[3].end_of_msg);
  CHECK_FALSE(ev[2].end_of_msg);
}

TEST_CASE("parser: update, trades, sequence tracking, ignored channels") {
  CoinbaseParser p;
  std::vector<MdEvent> ev;
  REQUIRE(p.parse(kSnapshot, 1, ev) == CoinbaseParser::Result::Events);
  ev.clear();
  REQUIRE(p.parse(kUpdate, 2, ev) == CoinbaseParser::Result::Events);
  REQUIRE(ev.size() == 1);
  CHECK(ev[0].qty == 0);
  ev.clear();
  REQUIRE(p.parse(kTrades, 3, ev) == CoinbaseParser::Result::Events);
  REQUIRE(ev.size() == 1);
  CHECK(ev[0].type == EventType::Trade);
  CHECK(ev[0].side == Side::Bid);
  CHECK(ev[0].qty == 30'000'000);
  CHECK(p.sequence_gaps() == 0);

  ev.clear();
  CHECK(p.parse(R"({"channel":"heartbeats","sequence_num":5,"events":[]})", 4, ev) ==
        CoinbaseParser::Result::Ignored);
  CHECK(p.parse(R"({"channel":"subscriptions","sequence_num":6,"events":[]})", 5, ev) ==
        CoinbaseParser::Result::Ignored);
  CHECK(p.parse("not json", 6, ev) == CoinbaseParser::Result::Error);
  CHECK(p.parse(R"({"type":"error","message":"bad"})", 7, ev) == CoinbaseParser::Result::Error);
}

TEST_CASE("parser: detects sequence gaps") {
  CoinbaseParser p;
  std::vector<MdEvent> ev;
  p.parse(kSnapshot, 1, ev);  // seq 0
  p.parse(kTrades, 2, ev);    // seq 2 -> gap
  CHECK(p.sequence_gaps() == 1);
}

TEST_CASE("parser: sequence restarting at 0 is a reconnect, not a gap") {
  CoinbaseParser p;
  std::vector<MdEvent> ev;
  p.parse(kSnapshot, 1, ev);  // seq 0
  p.parse(kUpdate, 2, ev);    // seq 1
  p.parse(kSnapshot, 3, ev);  // seq 0 again: new connection
  p.parse(kUpdate, 4, ev);    // seq 1
  CHECK(p.reconnects() == 1);
  CHECK(p.sequence_gaps() == 0);
  p.parse(kTrades, 5, ev);    // seq 2: contiguous
  p.parse(kTrades, 6, ev);    // seq 2 again: a real gap (not 0, not last + 1)
  CHECK(p.reconnects() == 1);
  CHECK(p.sequence_gaps() == 1);
}

// Coinbase numbers sequence_num per connection across all channels, so heartbeats and
// subscription messages consume sequence numbers too. They must not show up as gaps.
TEST_CASE("parser: ignored channels advance the sequence") {
  CoinbaseParser p;
  std::vector<MdEvent> ev;
  REQUIRE(p.parse(kSnapshot, 1, ev) == CoinbaseParser::Result::Events);  // seq 0
  CHECK(p.parse(R"({"channel":"heartbeats","client_id":"","timestamp":"2023-02-09T20:32:50.7Z",)"
                R"("sequence_num":1,"events":[{"current_time":"x","heartbeat_counter":1}]})",
                2, ev) == CoinbaseParser::Result::Ignored);
  CHECK(p.sequence_gaps() == 0);
  // kTrades is seq 2: contiguous after the heartbeat.
  ev.clear();
  REQUIRE(p.parse(kTrades, 3, ev) == CoinbaseParser::Result::Events);
  CHECK(ev.size() == 1);
  CHECK(p.sequence_gaps() == 0);
}
