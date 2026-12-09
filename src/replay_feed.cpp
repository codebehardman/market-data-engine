#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>

#include "mde/feeds.hpp"

namespace mde {

FeedStats run_replay(Engine& engine, const ReplayOptions& opt) {
  FeedStats st;
  std::ifstream in(opt.path);
  if (!in) {
    std::fprintf(stderr, "cannot open capture file %s\n", opt.path.c_str());
    return st;
  }
  std::string line;
  std::int64_t first_cap = -1;
  const std::int64_t start = now_ns();
  while (std::getline(in, line)) {
    const auto tab = line.find('\t');
    if (tab == std::string::npos) continue;
    std::int64_t t_cap = 0;
    try {
      t_cap = std::stoll(line.substr(0, tab));
    } catch (...) {
      continue;
    }
    if (first_cap < 0) first_cap = t_cap;
    if (opt.realtime) {
      const auto due = start + static_cast<std::int64_t>(static_cast<double>(t_cap - first_cap) / opt.speed);
      while (now_ns() < due) std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    const std::string_view msg(line.data() + tab + 1, line.size() - tab - 1);
    engine.on_message(msg, now_ns(), t_cap);
    ++st.messages;
  }
  st.wall_ns = now_ns() - start;
  return st;
}

}  // namespace mde
