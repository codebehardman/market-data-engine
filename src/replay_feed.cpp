#include <zlib.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "mde/feeds.hpp"

namespace mde {

namespace {
// Reads lines from a capture. zlib's gz* functions read gzip files and also pass
// plain (uncompressed) files through unchanged, so old .tsv captures still work.
class LineReader {
 public:
  explicit LineReader(const std::string& path) : f_(gzopen(path.c_str(), "rb")) {
    if (f_) gzbuffer(f_, 1 << 20);
    buf_.resize(1 << 20);
  }
  ~LineReader() {
    if (f_) gzclose(f_);
  }
  LineReader(const LineReader&) = delete;
  LineReader& operator=(const LineReader&) = delete;
  bool ok() const { return f_ != nullptr; }

  // Lines can be several MB (order book snapshots), so read in chunks and split.
  bool next(std::string_view& line) {
    for (;;) {
      if (const void* nl = std::memchr(buf_.data() + pos_, '\n', end_ - pos_)) {
        const std::size_t e = static_cast<const char*>(nl) - buf_.data();
        line = std::string_view(buf_.data() + pos_, e - pos_);
        pos_ = e + 1;
        return true;
      }
      if (eof_) {
        if (pos_ == end_) return false;
        line = std::string_view(buf_.data() + pos_, end_ - pos_);  // last line without '\n'
        pos_ = end_;
        return true;
      }
      // Move the partial line to the front, grow if one line fills the buffer, read more.
      std::memmove(buf_.data(), buf_.data() + pos_, end_ - pos_);
      end_ -= pos_;
      pos_ = 0;
      if (end_ == buf_.size()) buf_.resize(buf_.size() * 2);
      const int n = gzread(f_, buf_.data() + end_, static_cast<unsigned>(buf_.size() - end_));
      if (n <= 0) eof_ = true;
      else end_ += static_cast<std::size_t>(n);
    }
  }

 private:
  gzFile f_;
  std::string buf_;
  std::size_t pos_ = 0, end_ = 0;
  bool eof_ = false;
};
}  // namespace

FeedStats run_replay(Engine& engine, const ReplayOptions& opt) {
  FeedStats st;
  LineReader in(opt.path);
  if (!in.ok()) {
    std::fprintf(stderr, "cannot open capture file %s\n", opt.path.c_str());
    return st;
  }
  std::string_view line;
  std::int64_t first_cap = -1;
  const std::int64_t start = now_ns();
  while (in.next(line)) {
    const auto tab = line.find('\t');
    if (tab == std::string_view::npos || tab == 0) continue;
    std::int64_t t_cap = 0;
    bool digits = true;
    for (std::size_t i = 0; i < tab; ++i) {
      const char c = line[i];
      if (c < '0' || c > '9') { digits = false; break; }
      t_cap = t_cap * 10 + (c - '0');
    }
    if (!digits) continue;
    if (first_cap < 0) first_cap = t_cap;
    if (opt.realtime) {
      const auto due = start + static_cast<std::int64_t>(static_cast<double>(t_cap - first_cap) / opt.speed);
      while (now_ns() < due) std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    const std::string_view msg = line.substr(tab + 1);
    engine.on_message(msg, now_ns(), t_cap);
    ++st.messages;
  }
  st.wall_ns = now_ns() - start;
  return st;
}

}  // namespace mde
