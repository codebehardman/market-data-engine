#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace mde {

struct Percentiles {
  std::size_t count = 0;
  double mean = 0, p50 = 0, p90 = 0, p99 = 0, p999 = 0, max = 0;  // nanoseconds
};

// Collects per-message latency samples for each pipeline stage.
// Samples are appended to pre-reserved vectors (no allocation on the hot path
// until the reserve is exhausted) and summarised at the end.
class LatencyRecorder {
 public:
  enum Stage { Parse = 0, Queue, Apply, TickToBook, kStages };
  static const char* stage_name(int s);

  explicit LatencyRecorder(std::size_t reserve = 4'000'000);

  void record(std::int64_t parse_ns, std::int64_t queue_ns, std::int64_t apply_ns,
              std::int64_t total_ns) {
    s_[Parse].push_back(parse_ns);
    s_[Queue].push_back(queue_ns);
    s_[Apply].push_back(apply_ns);
    s_[TickToBook].push_back(total_ns);
  }

  std::size_t count() const { return s_[TickToBook].size(); }
  Percentiles summary(Stage st) const;
  // Summary over samples [from, end) of a stage, for periodic live stats.
  Percentiles summary_since(Stage st, std::size_t from) const;

  std::string table() const;                 // human-readable table (microseconds)
  bool write_csv(const std::string& path) const;  // one row per message, ns

 private:
  std::vector<std::int64_t> s_[kStages];
};

}  // namespace mde
