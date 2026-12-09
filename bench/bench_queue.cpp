// Throughput + per-item latency of the lock-free SpscRing vs a mutex queue,
// one producer thread and one consumer thread, MdEvent-sized payloads.
#include <cstdio>
#include <thread>
#include <vector>
#include <algorithm>

#include "mde/mutex_queue.hpp"
#include "mde/spsc_ring.hpp"
#include "mde/types.hpp"

using namespace mde;

// paced = false: flood the queue (throughput). paced = true: one item every
// ~2 us so the queue is usually empty and we measure pure hand-off latency.
template <typename Q>
void run(const char* name, Q& q, std::uint64_t n, bool paced) {
  std::vector<std::int64_t> lat;
  lat.reserve(n);
  const std::int64_t t0 = now_ns();
  std::thread prod([&] {
    MdEvent e{};
    for (std::uint64_t i = 0; i < n; ++i) {
      e.seq = i;
      e.t_enq = now_ns();
      while (!q.try_push(e)) cpu_relax();
      if (paced) {
        const std::int64_t until = now_ns() + 2'000;
        while (now_ns() < until) cpu_relax();
      }
    }
  });
  MdEvent e{};
  for (std::uint64_t got = 0; got < n;) {
    if (q.try_pop(e)) {
      lat.push_back(now_ns() - e.t_enq);
      ++got;
    } else {
      cpu_relax();
    }
  }
  prod.join();
  const double secs = (now_ns() - t0) / 1e9;
  std::sort(lat.begin(), lat.end());
  auto pct = [&](double p) { return lat[std::min(lat.size() - 1, static_cast<std::size_t>(p * lat.size()))] / 1e3; };
  if (paced)
    std::printf("  %-22s hand-off latency  p50 %6.0f ns | p99 %7.0f ns | p99.9 %8.0f ns\n", name, pct(0.5) * 1e3,
                pct(0.99) * 1e3, pct(0.999) * 1e3);
  else
    std::printf("  %-22s %6.1f M items/s | %6.1f ns/item\n", name, n / secs / 1e6, secs * 1e9 / n);
}

int main(int argc, char** argv) {
  const std::uint64_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 10'000'000;
  std::printf("%llu items of %zu bytes, 1 producer -> 1 consumer\n", static_cast<unsigned long long>(n),
              sizeof(MdEvent));
  std::printf("throughput (flooded queue):\n");
  for (int rep = 0; rep < 2; ++rep) {
    SpscRing<MdEvent> ring(1 << 16);
    run("SpscRing (lock-free)", ring, n, false);
    MutexQueue<MdEvent> mq;
    run("std::mutex + deque", mq, n, false);
  }
  const std::uint64_t m = std::min<std::uint64_t>(n / 10, 1'000'000);
  std::printf("latency (%llu items, one every ~2 us):\n", static_cast<unsigned long long>(m));
  {
    SpscRing<MdEvent> ring(1 << 16);
    run("SpscRing (lock-free)", ring, m, true);
    MutexQueue<MdEvent> mq;
    run("std::mutex + deque", mq, m, true);
  }
}
