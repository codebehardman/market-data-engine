#pragma once
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "mde/engine.hpp"

namespace mde {

// Appends raw wire messages to a capture file, one per line:
//   <t_recv_ns>\t<raw json>\n
// The capture can be replayed later through the exact same pipeline.
class Recorder {
 public:
  bool open(const std::string& path) {
    buf_.resize(1 << 20);  // 1 MB write buffer: one syscall per ~1 MB, not per message
    f_.rdbuf()->pubsetbuf(buf_.data(), static_cast<std::streamsize>(buf_.size()));
    f_.open(path, std::ios::out | std::ios::app);
    return static_cast<bool>(f_);
  }
  bool is_open() const { return f_.is_open(); }
  void write(std::int64_t t_recv, std::string_view msg) {
    f_ << t_recv << '\t' << msg << '\n';
    ++n_;
  }
  void close() { f_.close(); }
  std::uint64_t count() const { return n_; }

 private:
  std::vector<char> buf_;
  std::ofstream f_;
  std::uint64_t n_ = 0;
};

struct FeedStats {
  std::uint64_t messages = 0;
  std::int64_t wall_ns = 0;  // time spent feeding
};

struct LiveOptions {
  std::string url = "wss://advanced-trade-ws.coinbase.com";
  std::string product = "BTC-USD";
  int seconds = 60;          // 0 = run until Ctrl-C
  std::string record_path;   // empty = don't record
};
// Defined in live_feed.cpp (only built with MDE_LIVE).
FeedStats run_live(Engine& engine, const LiveOptions& opt);

struct ReplayOptions {
  std::string path;
  bool realtime = false;  // keep the original gaps between messages
  double speed = 1.0;     // realtime speed multiplier
};
FeedStats run_replay(Engine& engine, const ReplayOptions& opt);

struct SynthOptions {
  std::uint64_t messages = 1'000'000;
  int levels = 200;           // levels per side in the initial snapshot
  std::uint32_t seed = 42;
  std::string record_path;    // optional: write the generated stream to a capture file
};
// Generates Coinbase-format l2_data / market_trades messages (random-walk mid,
// realistic near-touch activity) so the whole pipeline can be tested offline.
FeedStats run_synthetic(Engine& engine, const SynthOptions& opt);

}  // namespace mde
