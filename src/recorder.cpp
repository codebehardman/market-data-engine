#include <zlib.h>

#include <chrono>
#include <cstdio>
#include <string>

#include "mde/feeds.hpp"

namespace mde {

namespace {
bool ends_with(const std::string& s, const char* suffix) {
  const std::string suf(suffix);
  return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}
}  // namespace

bool Recorder::open(const std::string& path) {
  close();
  gz_ = ends_with(path, ".gz");
  if (gz_) {
    gzFile f = gzopen(path.c_str(), "ab6");  // append, level 6: ~10x on this JSON, cheap on CPU
    if (!f) return false;
    gzbuffer(f, 1 << 20);
    gzfile_ = f;
  } else {
    plain_ = std::fopen(path.c_str(), "ab");
    if (!plain_) return false;
  }
  open_ = true;
  stopping_ = false;
  pending_.reserve(1 << 20);
  writer_ = std::thread([this] { writer_loop(); });
  return true;
}

void Recorder::write(std::int64_t t_recv, std::string_view msg) {
  char ts[24];
  const int n = std::snprintf(ts, sizeof ts, "%lld\t", static_cast<long long>(t_recv));
  bool wake = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    pending_.append(ts, static_cast<std::size_t>(n));
    pending_.append(msg);
    pending_.push_back('\n');
    wake = pending_.size() >= (1u << 20);  // otherwise the writer picks it up on its timer
  }
  if (wake) cv_.notify_one();
  ++n_;
}

void Recorder::writer_loop() {
  std::string batch;
  batch.reserve(1 << 20);
  for (;;) {
    bool stop = false;
    {
      std::unique_lock<std::mutex> lk(mu_);
      cv_.wait_for(lk, std::chrono::milliseconds(200), [&] { return stopping_ || pending_.size() >= (1u << 20); });
      batch.swap(pending_);
      stop = stopping_;
    }
    if (!batch.empty()) {
      if (gz_) gzwrite(static_cast<gzFile>(gzfile_), batch.data(), static_cast<unsigned>(batch.size()));
      else std::fwrite(batch.data(), 1, batch.size(), plain_);
      batch.clear();
    }
    if (stop) return;
  }
}

void Recorder::close() {
  if (!open_) return;
  {
    std::lock_guard<std::mutex> lk(mu_);
    stopping_ = true;
  }
  cv_.notify_one();
  writer_.join();  // the writer drains pending_ before it exits
  if (gz_) gzclose(static_cast<gzFile>(gzfile_));
  else std::fclose(plain_);
  gzfile_ = nullptr;
  plain_ = nullptr;
  open_ = false;
}

}  // namespace mde
