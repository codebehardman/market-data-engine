# Low-Latency Market Data & Paper-Trading Engine

[![CI](https://github.com/codebehardman/market-data-engine/actions/workflows/ci.yml/badge.svg)](https://github.com/codebehardman/market-data-engine/actions/workflows/ci.yml)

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

All numbers below were measured on an **Apple M1 MacBook (8 cores, 8 GB, macOS 15.7)**, Release build, no core pinning. Results on other machines will differ, so re-run before you quote them.

### Live: 30 minutes of Coinbase BTC-USD

35,232 messages (33,429 book/trade updates), **0 sequence gaps, 0 parse errors, 0 crossed books, no reconnects**, about 39k price levels in the book.

![Tick-to-book latency distribution](docs/img/latency_hist.png)

*The chart includes every message, startup snapshot included, so its p99 is higher than the steady-state table below.*

| Stage (steady state, µs) | p50 | p90 | p99 | p99.9 |
|---|---|---|---|---|
| Parse (simdjson) | 1.5 | 4.0 | 8.9 | 27 |
| Ring hand-off | 2.7 | 7.8 | 198 | 7,811 |
| Book apply | 0.2 | 2.4 | 6.0 | 27 |
| **Tick-to-book** | **5.7** | **13.5** | **285** | **7,816** |

The median stays at 5.4–6.2 µs in every 5-minute window. The tail does not: p99 ranged from 45 µs to 847 µs between windows. Two causes are measured and kept in the data:

- **Startup snapshot.** The first message is a 4.3 MB snapshot with about 39k levels. Applying it takes about 130 ms, and the next 10 messages queue behind it. This happens once per connection, so the steady-state table leaves out those first 11 messages.
- **Scheduler wake-ups.** At about 20 msgs/s the book thread is idle most of the time and backs off with `yield()`. 196 of 33,418 messages (0.6%) waited more than 1 ms (at most 20 ms) for macOS to schedule the thread again, and how often that happens depends on what else the laptop is doing. Parse and book apply, the code's own work, stay under 30 µs at p99.9. That is why nearly all of the tail is in the ring hand-off stage. On Linux, `--pin CPU` on an isolated core with pure busy-polling would remove most of it.

![Mid price with paper fills](docs/img/mid_fills.png)

![Where the time goes, per pipeline stage](docs/img/latency_stages.png)

### Benchmarks and replay

| Measurement | Result |
|---|---|
| SPSC ring vs `std::mutex` + `deque`, flooded throughput | **29–33M vs 5–6M items/s (~5×)** |
| Hand-off latency, paced (one item every ~2 µs), p50 / p99 | **83 / 125 ns** vs 6.6 / 51 µs |
| Book update: sorted vector vs `std::map` (2,000 levels/side) | **20 ns vs 42 ns (2.1×)** |
| Max replay throughput (500k synthetic msgs, 1.29M book events) | **~550k msgs/s** |
| Tick-to-book, real-time replay of 50k synthetic msgs, p50 / p99 | 3.9 / 29 µs |
| Record → replay of the 30-min live capture | Identical result: 244 round trips, same P&L to the cent |
| Tests | 14 test cases, 1.2M assertions, all passing; CI on Ubuntu and macOS |

Reproduce:

```bash
./build/mde live --product BTC-USD --seconds 1800 --record data/btc.tsv --out out/live
./build/mde replay --file data/btc.tsv              # same fills and P&L as the live run
./build/bench_queue && ./build/bench_book
python tools/dashboard.py --out out/live --db data/market.db --png-dir docs/img
```

## Design notes

- **Why fixed-point integers:** price levels are matched by exact equality; `double` keys would make "is this the same level?" unreliable. Parsing `"43210.12"` straight to an `int64` also avoids `strtod`.
- **Why one ring per stage:** each queue has exactly one producer and one consumer, so it can be wait-free with plain acquire/release atomics. The database is behind its own ring so disk I/O can never stall the book thread; if the store falls behind, rows are dropped and counted rather than blocking.
- **Why a vector book:** activity is concentrated within a few ticks of the touch, which sits at the end of each vector, so inserts and erases move little memory and the data stays in cache. `std::map` pays a pointer chase and allocation per level.
- **Market time vs wall time:** every event carries both. Latency uses the steady clock at receive time; the strategy and snapshots use capture time, so a backtest replays identically regardless of machine speed.
- **Back-pressure:** if the book thread falls behind, the producer spins on a full ring (counted as `full_spins`) instead of dropping market data, so the book never silently diverges.

## Limitations

- Paper fills are taker fills at the touch with no queue position, partial fills, or market impact. The strategy is a baseline that shows the backtest loop working, not a profitable model: results like the +$5 over 30 minutes above are noise, not an edge.
- Startup cost: the first L2 snapshot (about 39k levels for BTC-USD) is applied level by level and takes about 130 ms. A bulk load (sort once, assign) would make it much faster.
- The latency measured is in-process (from the moment the WebSocket library hands over a message). It does not include network or kernel time.
- Coinbase's public feed is JSON over TLS. Real venues use binary protocols (ITCH/SBE) over UDP multicast, where the same ring/book design applies.
