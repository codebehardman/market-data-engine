#!/usr/bin/env python3
"""Replay captures across a grid of strategy / execution settings and tabulate the results.

    python tools/backtest_sweep.py realism data/showcase/*.tsv.gz
    python tools/backtest_sweep.py params  data/showcase/*.tsv.gz --train btc_30m btc_5m

Each grid point is one `mde replay` per capture (deterministic, so no repeats are needed).
P&L is in USD for a 0.01 BTC clip; "bps/trip" is P&L per round trip as a share of notional.
"""
import argparse
import itertools
import json
import subprocess
import tempfile
from pathlib import Path

import pandas as pd

MDE = Path(__file__).resolve().parent.parent / "build" / "mde"


def run(capture: str, **flags) -> dict:
    with tempfile.TemporaryDirectory() as out:
        cmd = [str(MDE), "replay", "--file", capture, "--db", "none", "--quiet", "--out", out]
        for k, v in flags.items():
            cmd += [f"--{k.replace('_', '-')}", str(v)]
        subprocess.run(cmd, check=True, capture_output=True)
        s = json.loads((Path(out) / "summary.json").read_text())
    st = s["strategy"]
    trips = st["round_trips"]
    clip = float(flags.get("clip", 0.01))
    return {
        "capture": Path(capture).name.split(".")[0],
        "trips": trips,
        "gross_touch": st["net_pnl_usd"] + st["fees_usd"] + st["slippage_usd"],
        "slippage": st["slippage_usd"],
        "fees": st["fees_usd"],
        "net": st["net_pnl_usd"],
        "notional": 48_000 * clip,  # captures sit at 47.7k-48.1k; only used to express P&L in bps
        **flags,
    }


def totals(df: pd.DataFrame, keys: list[str]) -> pd.DataFrame:
    g = df.groupby(keys, sort=False)
    t = g[["trips", "slippage", "fees", "net"]].sum()
    t["net_bps_per_trip"] = t["net"] / t["trips"] / g["notional"].first() * 1e4
    t["captures_positive"] = g["net"].apply(lambda x: f"{(x > 0).sum()}/{len(x)}")
    return t.round(3)


def clip_size(captures):
    rows = [run(c, fill="depth", latency_ms=50, clip=q) for c in captures for q in [0.0001, 0.001, 0.003, 0.01, 0.03]]
    print("Default strategy, depth fills, 50 ms latency, no fees, by order size (BTC):\n")
    print(totals(pd.DataFrame(rows), ["clip"]).to_string())


def realism(captures):
    rows = [run(c, fill=f, latency_ms=l) for c in captures
            for f, l in itertools.product(["touch", "depth"], [0, 10, 50, 100, 250])]
    df = pd.DataFrame(rows)
    print("Default strategy (enter 0.6, top 5 levels), no fees, all captures combined:\n")
    print(totals(df, ["fill", "latency_ms"]).to_string())


def params(captures, train, fill, latency_ms, fee_bps):
    names = {Path(c).name.split(".")[0]: c for c in captures}
    train_c = [names[n] for n in train]
    test_c = [c for n, c in names.items() if n not in train]
    grid = list(itertools.product([0.3, 0.6, 0.8, 0.95], [1, 3, 5, 10, 20]))
    print(f"Execution: fill={fill}, latency={latency_ms} ms, fee={fee_bps} bps per fill")
    print(f"Train: {', '.join(train)} | Test: {', '.join(Path(c).name.split('.')[0] for c in test_c)}\n")
    common = dict(fill=fill, latency_ms=latency_ms, fee_bps=fee_bps)
    tr = totals(pd.DataFrame([run(c, enter=e, levels=l, **common) for c in train_c for e, l in grid]),
                ["enter", "levels"])
    print("Train set, sorted by net P&L (top 8):")
    print(tr.sort_values("net", ascending=False).head(8).to_string(), "\n")
    best = tr["net"].idxmax()
    te = totals(pd.DataFrame([run(c, enter=best[0], levels=best[1], **common) for c in test_c]
                             + [run(c, enter=0.6, levels=5, **common) for c in test_c]), ["enter", "levels"])
    print(f"Test set: best train setting {best} vs the default (0.6, 5):")
    print(te.to_string())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["realism", "clip", "params"])
    ap.add_argument("captures", nargs="+")
    ap.add_argument("--train", nargs="+", default=["btc_30m", "btc_5m"])
    ap.add_argument("--fill", default="depth")
    ap.add_argument("--latency-ms", type=float, default=50)
    ap.add_argument("--fee-bps", type=float, default=0)
    a = ap.parse_args()
    if a.mode == "realism":
        realism(a.captures)
    elif a.mode == "clip":
        clip_size(a.captures)
    else:
        params(a.captures, a.train, a.fill, a.latency_ms, a.fee_bps)


if __name__ == "__main__":
    main()
