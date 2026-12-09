#pragma once
#include <chrono>
#include <cstdint>
#include <string_view>

namespace mde {

// Prices and quantities are fixed-point integers with 8 decimal places
// (1.0 == 100'000'000). This avoids floating-point compare issues when
// matching price levels and keeps the hot path integer-only.
using Px = std::int64_t;
using Qty = std::int64_t;
inline constexpr std::int64_t kScale = 100'000'000;

inline double to_double(std::int64_t fx) { return static_cast<double>(fx) / kScale; }

// Monotonic nanosecond clock used for every latency timestamp.
inline std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Parse a decimal string such as "43210.12" or "0.00012" into 8-dp fixed point.
// Returns false on malformed input. Extra digits beyond 8 dp are truncated.
bool parse_decimal(std::string_view s, std::int64_t& out);

enum class Side : std::uint8_t { Bid = 0, Ask = 1 };

enum class EventType : std::uint8_t {
  SnapshotBegin,  // clear the book before a snapshot's levels arrive
  Level,          // set a price level's quantity (0 = delete)
  Trade,          // a public trade print
  Heartbeat,      // keeps latency stats flowing on quiet markets (no book change)
};

// Normalised market-data event: what the feed thread pushes through the
// lock-free ring to the book thread. Trivially copyable and cache-friendly.
struct MdEvent {
  EventType type{};
  Side side{};
  bool end_of_msg = false;  // last event produced from one wire message
  Px price = 0;
  Qty qty = 0;
  std::uint64_t seq = 0;     // exchange sequence number of the wire message
  std::int64_t t_recv = 0;   // wire message received (ns, steady clock)
  std::int64_t t_parsed = 0; // message fully parsed
  std::int64_t t_enq = 0;    // event pushed into the ring
  std::int64_t t_market = 0; // "market time": receive time as recorded (live = t_recv,
                             // replay = original capture time). Drives the strategy clock
                             // so backtests are deterministic.
};

}  // namespace mde
