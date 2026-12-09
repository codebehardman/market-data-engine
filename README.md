# Low-Latency Market Data & Paper-Trading Engine

A C++20 engine that streams live Level-2 crypto order-book data from Coinbase over WebSockets, rebuilds the limit order book in memory, measures its own latency at every stage, records everything to SQLite for replay, and runs an order-book-imbalance strategy against a paper broker. The same pipeline runs on live data, on recorded captures (deterministic backtests), and on a synthetic generator for offline testing.

```
 feed thread                         book thread                       store thread
 ───────────                         ───────────                       ────────────
 WebSocket msg ──► simdjson parse ──► SpscRing<MdEvent> ──► OrderBook.apply ──► SpscRing<StoreRow> ──► SQLite
 (IXWebSocket)     t_recv, t_parsed,   lock-free,           strategy.on_book       lock-free           batched
                   t_enq               cache-line padded    latency samples                           transactions
       │
       └──► capture file (raw messages + receive timestamps) ──► mde replay
```

## What's in it

| Piece | Where | Notes |
|---|---|---|
| Lock-free SPSC ring buffer | `include/mde/spsc_ring.hpp` | Power-of-two capacity, head/tail on separate cache lines, cached opposite index, acquire/release only (no locks, no CAS) |
| Feed handler | `src/live_feed.cpp` | Coinbase Advanced Trade WS (`level2`, `market_trades`, `heartbeats`), auto-reconnect, optional raw capture |
| Parser | `src/coinbase_parser.cpp` | simdjson On-Demand, integer fixed-point prices (8 dp), sequence-gap detection |
| Order book | `src/order_book.cpp` | Sorted contiguous vectors with the best price at the back; short backwards scan then binary search; checked against a `std::map` reference |
| Latency instrumentation | `src/latency.cpp` | Per message: parse, ring hand-off, book apply, tick-to-book; p50/p90/p99/p99.9/max |
| Storage | `src/store.cpp` | Separate writer thread fed by its own ring; book snapshots every 100 ms, every trade, all fills, run summary |
| Strategy + backtest | `src/strategy.cpp` | Top-N order-book imbalance, taker fills at the touch, timeout, cooldown, fees; replay uses capture time, so backtests are deterministic |
| Dashboard | `tools/dashboard.py` | One self-contained HTML file: latency histogram, per-stage breakdown, mid + fills, imbalance, spread, P&L |
| AI report | `tools/ai_report.py` | Sends the run's numbers to the Claude API for a short operations report (rule-based fallback without a key) |
| Tests / benchmarks | `tests/`, `bench/` | doctest unit + pipeline tests; ring vs mutex queue; vector book vs `std::map` book |

## Build

Needs CMake ≥ 3.20, a C++20 compiler, SQLite, and (for the live feed) TLS. Dependencies (simdjson, IXWebSocket, doctest) are fetched by CMake.

**macOS**
```bash
xcode-select --install          # compiler
brew install cmake              # SQLite + TLS come with macOS
cmake -S . -B build && cmake --build build -j
```

**Linux / WSL2 (Ubuntu)**
```bash
sudo apt install build-essential cmake libssl-dev libsqlite3-dev
cmake -S . -B build && cmake --build build -j
```

Build without the live feed (no TLS needed): `cmake -S . -B build -DMDE_LIVE=OFF`.

## Run

```bash
./build/mde_tests                                       # unit + pipeline tests

# Live: 5 minutes of BTC-USD, saving the raw feed for replay
./build/mde live --product BTC-USD --seconds 300 --record data/btc.tsv

# Backtest on the capture (max speed) or replay it in real time
./build/mde replay --file data/btc.tsv
./build/mde replay --file data/btc.tsv --realtime

# Offline: synthetic Coinbase-format stream
./build/mde synth --messages 1000000

# Benchmarks
./build/bench_queue
./build/bench_book

# Dashboard + report for the last run
pip install -r tools/requirements.txt
python tools/dashboard.py --out out --db data/market.db      # -> out/dashboard.html
python tools/ai_report.py --out out --db data/market.db      # -> out/report.md (set ANTHROPIC_API_KEY for the AI version)
```

Useful flags: `--enter 0.6` (imbalance threshold), `--levels 5`, `--fee-bps 0`, `--no-strategy`, `--db none`, `--out DIR`, `--pin CPU` (Linux: pin the book thread).

## Results

Measured on a shared 2-vCPU cloud VM (noisy neighbours, no core pinning), synthetic Coinbase-format stream. **Re-run on your own machine and with live data before quoting numbers.**

| Measurement | Result |
|---|---|
| Tick-to-book latency, real-time replay (50k msgs) | p50 **2.2 µs**, p99 **17 µs** |
| Stage p50: parse / ring hand-off / book apply | 1.2 µs / 0.5 µs / 0.1 µs |
| Max replay throughput (500k msgs, 1.29M book events) | **~810k msgs/s** |
| SPSC ring vs `std::mutex` + `deque`, throughput | ~7–8M vs ~2M items/s (**~4×**) |
| Hand-off latency p50 (paced, one item every 2 µs) | 0.36 µs vs 1.06 µs |
| Book update: sorted vector vs `std::map` (2,000 levels/side) | 36 ns vs 60 ns (**1.7×**) |
| Record → replay | identical final book and identical fills/P&L (tested) |
| Tests | 13 test cases, 1.2M assertions, all passing |

## Design notes

- **Why fixed-point integers:** price levels are matched by exact equality; `double` keys would make "is this the same level?" unreliable. Parsing `"43210.12"` straight to an `int64` also avoids `strtod`.
- **Why one ring per stage:** each queue has exactly one producer and one consumer, so it can be wait-free with plain acquire/release atomics. The database is behind its own ring so disk I/O can never stall the book thread; if the store falls behind, rows are dropped and counted rather than blocking.
- **Why a vector book:** activity is concentrated within a few ticks of the touch, which sits at the end of each vector, so inserts and erases move little memory and the data stays in cache. `std::map` pays a pointer chase and allocation per level.
- **Market time vs wall time:** every event carries both. Latency uses the steady clock at receive time; the strategy and snapshots use capture time, so a backtest replays identically regardless of machine speed.
- **Back-pressure:** if the book thread falls behind, the producer spins on a full ring (counted as `full_spins`) instead of dropping market data, so the book never silently diverges.

## Limitations

- Paper fills are taker fills at the touch with no queue position, partial fills, or market impact. The strategy is a baseline that shows the backtest loop working, not a profitable model; it usually loses the spread.
- The latency measured is in-process (from the moment the WebSocket library hands over a message). It does not include network or kernel time.
- Coinbase's public feed is JSON over TLS. Real venues use binary protocols (ITCH/SBE) over UDP multicast, where the same ring/book design applies.
