#include "mde/latency.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <sstream>

namespace mde {

const char* LatencyRecorder::stage_name(int s) {
  static const char* names[] = {"parse", "queue", "apply", "tick_to_book"};
  return names[s];
}

LatencyRecorder::LatencyRecorder(std::size_t reserve) {
  for (auto& v : s_) v.reserve(reserve);
}

namespace {
Percentiles compute(std::vector<std::int64_t> v) {
  Percentiles p;
  p.count = v.size();
  if (v.empty()) return p;
  std::sort(v.begin(), v.end());
  auto at = [&](double q) {
    const std::size_t idx = std::min(v.size() - 1, static_cast<std::size_t>(q * static_cast<double>(v.size())));
    return static_cast<double>(v[idx]);
  };
  p.mean = static_cast<double>(std::accumulate(v.begin(), v.end(), std::int64_t{0})) /
           static_cast<double>(v.size());
  p.p50 = at(0.50);
  p.p90 = at(0.90);
  p.p99 = at(0.99);
  p.p999 = at(0.999);
  p.max = static_cast<double>(v.back());
  return p;
}
}  // namespace

Percentiles LatencyRecorder::summary(Stage st) const { return compute(s_[st]); }

Percentiles LatencyRecorder::summary_since(Stage st, std::size_t from) const {
  const auto& v = s_[st];
  if (from >= v.size()) return {};
  return compute(std::vector<std::int64_t>(v.begin() + static_cast<std::ptrdiff_t>(from), v.end()));
}

std::string LatencyRecorder::table() const {
  std::ostringstream os;
  char line[200];
  std::snprintf(line, sizeof line, "%-13s %10s %9s %9s %9s %9s %9s %9s\n", "stage (us)", "count",
                "mean", "p50", "p90", "p99", "p99.9", "max");
  os << line;
  for (int s = 0; s < kStages; ++s) {
    const Percentiles p = summary(static_cast<Stage>(s));
    std::snprintf(line, sizeof line, "%-13s %10zu %9.2f %9.2f %9.2f %9.2f %9.2f %9.2f\n",
                  stage_name(s), p.count, p.mean / 1e3, p.p50 / 1e3, p.p90 / 1e3, p.p99 / 1e3,
                  p.p999 / 1e3, p.max / 1e3);
    os << line;
  }
  return os.str();
}

bool LatencyRecorder::write_csv(const std::string& path) const {
  std::ofstream f(path);
  if (!f) return false;
  f << "parse_ns,queue_ns,apply_ns,tick_to_book_ns\n";
  for (std::size_t i = 0; i < count(); ++i)
    f << s_[Parse][i] << ',' << s_[Queue][i] << ',' << s_[Apply][i] << ',' << s_[TickToBook][i] << '\n';
  return static_cast<bool>(f);
}

}  // namespace mde
