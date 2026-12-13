#pragma once
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <string>
#include <string_view>
#include <vector>

#include "mde/engine.hpp"

namespace mde {

// Appends raw wire messages to a capture file, one per line:
//   <t_recv_ns>\t<raw json>\n
// A path ending in ".gz" is gzip-compressed (about 10x smaller for this JSON).
// The capture can be replayed later through the exact same pipeline.
//
// write() runs on the feed thread, so it only appends to a buffer under a mutex.
// A background thread does the compression and disk I/O: compressing the 4 MB
// startup snapshot inline would hold up the messages behind it.
class Recorder {
 public:
  Recorder() = default;
  ~Recorder() { close(); }
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  bool open(const std::string& path);
  bool is_open() const { return open_; }
  void write(std::int64_t t_recv, std::string_view msg);
  void close();  // flushes everything and joins the writer thread
  std::uint64_t count() const { return n_; }

 private:
  void writer_loop();

  bool open_ = false;
  bool gz_ = false;
  void* gzfile_ = nullptr;  // gzFile (kept opaque so zlib.h stays out of this header)
  std::FILE* plain_ = nullptr;
  std::uint64_t n_ = 0;

  std::mutex mu_;
  std::condition_variable cv_;
  std::string pending_;  // filled by write(), swapped out by the writer thread
  bool stopping_ = false;
  std::thread writer_;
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
