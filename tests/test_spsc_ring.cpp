#include <doctest/doctest.h>

#include <thread>

#include "mde/spsc_ring.hpp"

using mde::SpscRing;

TEST_CASE("ring rounds capacity up to a power of two") {
  SpscRing<int> r(100);
  CHECK(r.capacity() == 128);
}

TEST_CASE("ring push/pop, full and empty, wrap-around") {
  SpscRing<int> r(4);
  int v = 0;
  CHECK_FALSE(r.try_pop(v));
  for (int round = 0; round < 10; ++round) {  // wraps the indices many times
    for (int i = 0; i < 4; ++i) CHECK(r.try_push(round * 10 + i));
    CHECK_FALSE(r.try_push(999));  // full
    for (int i = 0; i < 4; ++i) {
      REQUIRE(r.try_pop(v));
      CHECK(v == round * 10 + i);  // FIFO
    }
    CHECK_FALSE(r.try_pop(v));  // empty
  }
}

TEST_CASE("ring preserves order across two threads (5M items)") {
  constexpr std::uint64_t N = 5'000'000;
  SpscRing<std::uint64_t> r(1024);
  std::thread prod([&] {
    for (std::uint64_t i = 0; i < N; ++i)
      while (!r.try_push(i)) mde::cpu_relax();
  });
  std::uint64_t expect = 0, v = 0;
  bool ordered = true;
  while (expect < N) {
    if (r.try_pop(v)) {
      if (v != expect) ordered = false;
      ++expect;
    }
  }
  prod.join();
  CHECK(ordered);
  CHECK(expect == N);
}
