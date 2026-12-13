#!/usr/bin/env python3
"""Does order-book imbalance predict short-term price moves, and by how much?

    # 1. replay each capture into its own database (100 ms book snapshots)
    ./build/mde replay --file data/btc.tsv --db data/research/btc.db --no-strategy --quiet
    # 2. study the signal
    python tools/signal_study.py data/research/*.db

For every 100 ms book snapshot, it measures the mid-price change over the next
H seconds (in basis points) and averages it by imbalance bucket. Compare that
with trading costs: a taker round trip pays the fee twice (plus the spread).
"""
import argparse
import sqlite3
from pathlib import Path

import numpy as np
import pandas as pd

HORIZONS_S = [1, 5, 30]
BUCKETS = [-1.0001, -0.9, -0.6, -0.3, 0.3, 0.6, 0.9, 1.0001]
CLIP_BTC = 0.01  # strategy order size


def load(db: str) -> pd.DataFrame:
    con = sqlite3.connect(db)
    df = pd.read_sql_query(
        "SELECT ts_ns, bid, ask, bid_qty, ask_qty, mid, spread, imbalance FROM book_snapshots ORDER BY ts_ns", con)
    con.close()
    df["capture"] = Path(db).stem
    for h in HORIZONS_S:
        # Mid H seconds later; skip if no snapshot within 1 s of that time (e.g. a feed gap).
        fut = df[["ts_ns", "mid"]].rename(columns={"ts_ns": "t_fut", "mid": f"mid_{h}s"})
        tgt = df[["ts_ns"]].assign(t_fut=df["ts_ns"] + h * 1_000_000_000)
        m = pd.merge_asof(tgt, fut, on="t_fut", direction="forward", tolerance=1_000_000_000)
        df[f"ret_{h}s"] = (m[f"mid_{h}s"].to_numpy() / df["mid"].to_numpy() - 1) * 1e4  # bps
    return df


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dbs", nargs="+")
    args = ap.parse_args()
    df = pd.concat([load(d) for d in args.dbs], ignore_index=True)

    print(f"{len(df):,} snapshots (100 ms) from {df.capture.nunique()} captures: {', '.join(sorted(df.capture.unique()))}")
    print(f"mid {df.mid.min():,.0f}–{df.mid.max():,.0f}, median spread {df.spread.median():.2f} USD "
          f"= {(df.spread / df.mid * 1e4).median():.4f} bps\n")

    df["bucket"] = pd.cut(df.imbalance, BUCKETS)
    cols = [f"ret_{h}s" for h in HORIZONS_S]
    g = df.groupby("bucket", observed=True)
    table = g[cols].mean().round(3)
    table.insert(0, "share", (g.size() / len(df) * 100).round(1).astype(str) + "%")
    print("Mean forward mid move (bps) by top-5 imbalance:")
    print(table.to_string(), "\n")

    print("Correlation of imbalance with forward move, per capture (same sign everywhere = consistent signal):")
    corr = df.groupby("capture").apply(lambda d: d[cols].corrwith(d.imbalance), include_groups=False)
    print(corr.round(3).to_string(), "\n")

    strong_buy = df.imbalance > 0.6
    strong_sell = df.imbalance < -0.6
    thin = pd.concat([df.ask_qty[strong_buy] < CLIP_BTC, df.bid_qty[strong_sell] < CLIP_BTC])
    print(f"When |imbalance| > 0.6, the side the strategy takes from shows less than {CLIP_BTC} BTC at the "
          f"touch {thin.mean() * 100:.0f}% of the time (so a full-clip fill at the touch is optimistic).")


if __name__ == "__main__":
    main()
