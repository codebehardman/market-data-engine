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
| Feed handler | `src/live_feed.cpp` | Coinbase Advanced Trade WS (`level2`, `market_trades`, `heartbeats`), auto-reconnect, optional raw capture; on macOS it stops the Mac sleeping during a run |
| Parser | `src/coinbase_parser.cpp` | simdjson On-Demand, integer fixed-point prices (8 dp), sequence-gap detection; reconnects (sequence restarting at 0) are counted separately, so replay reports them too |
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

Useful flags: `--enter 0.6` (imbalance threshold), `--levels 5`, `--fee-bps 0`, `--no-strategy`, `--db none`, `--out DIR`, `--pin CPU` (Linux: pin the book thread), `--idle spin|block|yield` (how the book thread waits when idle: `spin` is lowest latency and uses a full core, `block` uses almost no CPU).

## Results

All numbers below were measured on an **Apple M1 MacBook (8 cores, 8 GB, macOS 15.7)**, Release build, no core pinning. Results on other machines will differ, so re-run before you quote them.

### Live: 30 minutes of Coinbase BTC-USD

48,850 messages (47,046 book/trade updates), **0 sequence gaps, 0 parse errors, 0 crossed books, no reconnects**, about 39k price levels in the book. On macOS, `mde live` keeps the Mac awake for the length of the run, using the same power assertions as `caffeinate -i -s`.

![Tick-to-book latency distribution](docs/img/latency_hist.png)

| Stage (µs, all messages after the startup snapshot) | p50 | p90 | p99 | p99.9 |
|---|---|---|---|---|
| Parse (simdjson) | 1.4 | 3.9 | 9.4 | 30 |
| Ring hand-off | 0.9 | 4.8 | 13 | 183 |
| Book apply | 0.1 | 0.8 | 3.8 | 12 |
| **Tick-to-book** | **3.4** | **10.1** | **26.5** | **358** |

p99 stays between 24 and 31 µs in every 5-minute window. 10 of 47,045 messages (0.02%) took more than 1 ms, at most 10 ms. Almost all of that is the book thread being preempted by macOS, which can't pin a thread to a core.

#### Before and after: two latency fixes

Same machine, same product, two 30-minute live runs. Before: commit `d469f51`. After: the bulk snapshot load and the `spin` idle mode.

| Live BTC-USD, 30 min | Before | After | Change |
|---|---|---|---|
| Startup snapshot message (4.3 MB, ~39k levels) | ~130 ms | **8.4 ms** | 15× faster |
| Tick-to-book p50 | 5.7 µs | **3.4 µs** | 1.7× |
| Tick-to-book p99 | 285 µs | **26.5 µs** | 11× |
| Tick-to-book p99.9 | 7,816 µs | **358 µs** | 22× |
| Messages slower than 1 ms | 196 (0.59%) | **10 (0.02%)** | 28× fewer |
| p99 across 5-minute windows | 45–847 µs | **24–31 µs** | stable |

- **Bulk snapshot load.** Coinbase sends snapshots best price first, but the book keeps the best price at the back of each vector. Every one of the ~39k levels was inserted at the front, shifting the whole vector each time, which is O(n²). The book now collects a snapshot's levels, sorts once and dedups. The result is identical to applying them one by one, and a randomized test checks this.
- **Idle mode (`--idle`).** At 20–30 msgs/s the book thread is idle more than 99% of the time. It used to spin briefly and then call `sched_yield()`. That still used a full core, mostly in the kernel, and macOS sometimes took milliseconds to run the thread again. Pure busy-polling uses the same CPU and removes most of those stalls. Measured on a 5-minute real-time replay of the same capture:

| `--idle` mode | p50 | p99 | p99.9 | > 1 ms | CPU |
|---|---|---|---|---|---|
| `yield` (old behaviour) | 11.0 µs | 56 µs | 1,088 µs | 8 | ~1 core |
| **`spin` (default)** | **5.9 µs** | **24 µs** | **242 µs** | **1** | ~1 core |
| `block` (sleeps on an atomic) | 20.9 µs | 63 µs | 1,658 µs | 7 | **~1%** |

  `block` is the laptop-friendly option: almost no idle CPU, at about 15 µs extra per wake-up.

The startup message is now mostly JSON parsing (5.9 ms of the 8.4 ms). The book apply takes 0.9 ms.

![Mid price with paper fills](docs/img/mid_fills.png)

![Where the time goes, per pipeline stage](docs/img/latency_stages.png)

### Benchmarks and replay

| Measurement | Result |
|---|---|
| SPSC ring vs `std::mutex` + `deque`, flooded throughput | **29–33M vs 5–6M items/s (~5×)** |
| Hand-off latency, paced (one item every ~2 µs), p50 / p99 | **83 / 125 ns** vs 6.6 / 51 µs |
| Book update: sorted vector vs `std::map` (2,000 levels/side) | **20 ns vs 42 ns (2.1×)** |
| Max replay throughput (500k synthetic msgs, 1.29M book events) | **~500–550k msgs/s** |
| Tick-to-book, real-time replay of 50k synthetic msgs, p50 / p99 | 1.1 / 21 µs |
| Record → replay of the 30-min live capture | Identical result: 415 round trips, same P&L to the cent, in every `--idle` mode |
| Tests | 16 test cases, 1.28M assertions, all passing; CI on Ubuntu and macOS |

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
- **Idle waiting:** the book thread busy-polls by default. `sched_yield()` looked cheaper but used the same CPU and was slower, and blocking adds a wake-up on every message. See the `--idle` table above.
- **Back-pressure:** if the book thread falls behind, the producer spins on a full ring (counted as `full_spins`) instead of dropping market data, so the book never silently diverges.

## Limitations

- Paper fills are taker fills at the touch with no queue position, partial fills, or market impact. The strategy is a baseline that shows the backtest loop working, not a profitable model: results like the +$10 over 30 minutes above are noise, not an edge.
- Startup cost: the first L2 snapshot is a 4.3 MB JSON message. Parsing it takes about 6 ms, and that is now most of the startup cost.
- The default `spin` idle mode keeps one core at 100% for the whole run. Use `--idle block` on a laptop if you care more about battery than about microseconds.
- The latency measured is in-process (from the moment the WebSocket library hands over a message). It does not include network or kernel time.
- Coinbase's public feed is JSON over TLS. Real venues use binary protocols (ITCH/SBE) over UDP multicast, where the same ring/book design applies.
