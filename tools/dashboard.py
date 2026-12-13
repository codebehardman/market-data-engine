#!/usr/bin/env python3
"""Build a single-file HTML dashboard for one engine run.

    python tools/dashboard.py --out out --db data/market.db
    python tools/dashboard.py --out out --db data/market.db --png-dir docs/img   # also save each chart as a PNG

Reads out/summary.json, out/latency.csv, out/fills.csv and the run's
book_snapshots / trades from SQLite, and writes out/dashboard.html with
the charts embedded (no server needed, open it in a browser).
"""
import argparse
import base64
import io
import json
import sqlite3
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

INK = "#1f2933"
ACCENT = "#2563eb"
GOOD = "#16a34a"
BAD = "#dc2626"
MUTED = "#9aa5b1"


def fig_to_b64(fig) -> str:
    buf = io.BytesIO()
    fig.savefig(buf, format="png", dpi=130, bbox_inches="tight", facecolor="white")
    plt.close(fig)
    return base64.b64encode(buf.getvalue()).decode()


# Chart file names for --png-dir, in the order the charts are produced.
CHART_NAMES = ["latency_hist", "latency_stages", "mid_fills", "spread", "pnl"]


def style(ax, title):
    ax.set_title(title, loc="left", fontsize=11, color=INK, fontweight="bold")
    for s in ("top", "right"):
        ax.spines[s].set_visible(False)
    ax.tick_params(colors=INK, labelsize=8)
    ax.grid(axis="y", color="#e4e7eb", linewidth=0.6)


def latency_charts(lat: pd.DataFrame):
    charts = []
    t2b = lat["tick_to_book_ns"].to_numpy() / 1e3
    fig, ax = plt.subplots(figsize=(7, 3))
    lo, hi = max(t2b.min(), 0.05), max(t2b.max(), 1)
    bins = np.logspace(np.log10(lo), np.log10(hi), 80)
    ax.hist(t2b, bins=bins, color=ACCENT, alpha=0.85)
    ax.set_xscale("log")
    for q, c in ((50, INK), (99, BAD)):
        v = np.percentile(t2b, q)
        ax.axvline(v, color=c, linestyle="--", linewidth=1)
        ax.text(v, ax.get_ylim()[1] * 0.92, f" p{q} {v:.1f} µs", color=c, fontsize=8)
    ax.set_xlabel("tick-to-book latency (µs, log scale)", fontsize=8)
    ax.set_ylabel("messages", fontsize=8)
    style(ax, "Tick-to-book latency distribution")
    charts.append(fig_to_b64(fig))

    stages = ["parse_ns", "queue_ns", "apply_ns"]
    labels = ["parse (simdjson)", "ring hand-off", "book apply"]
    p50 = [np.percentile(lat[s], 50) / 1e3 for s in stages]
    p99 = [np.percentile(lat[s], 99) / 1e3 for s in stages]
    fig, ax = plt.subplots(figsize=(7, 2.6))
    y = np.arange(len(stages))
    ax.barh(y - 0.18, p50, height=0.34, color=ACCENT, label="p50")
    ax.barh(y + 0.18, p99, height=0.34, color=MUTED, label="p99")
    ax.set_yticks(y, labels)
    ax.set_xscale("log")
    ax.set_xlabel("µs (log scale)", fontsize=8)
    ax.legend(frameon=False, fontsize=8)
    for i, (a, b) in enumerate(zip(p50, p99)):
        ax.text(a, i - 0.18, f" {a:.2f}", va="center", fontsize=7, color=INK)
        ax.text(b, i + 0.18, f" {b:.2f}", va="center", fontsize=7, color=INK)
    style(ax, "Where the time goes, per pipeline stage")
    ax.grid(axis="x", color="#e4e7eb", linewidth=0.6)
    charts.append(fig_to_b64(fig))
    return charts


def market_charts(db: str, run_id: int, fills: pd.DataFrame):
    charts = []
    con = sqlite3.connect(db)
    book = pd.read_sql_query(
        "SELECT ts_ns, bid, ask, mid, spread, imbalance FROM book_snapshots WHERE run_id=? ORDER BY ts_ns",
        con, params=(run_id,))
    con.close()
    if book.empty:
        return charts
    t0 = book["ts_ns"].iloc[0]
    book["t"] = (book["ts_ns"] - t0) / 1e9

    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(7, 4.2), sharex=True, gridspec_kw={"height_ratios": [3, 1]})
    ax1.plot(book["t"], book["mid"], color=INK, linewidth=0.8, label="mid")
    if not fills.empty:
        f = fills.copy()
        f["t"] = (f["ts_ns"] - t0) / 1e9
        buys, sells = f[f["side"] == "BUY"], f[f["side"] == "SELL"]
        ax1.scatter(buys["t"], buys["price"], marker="^", color=GOOD, s=14, label="paper buy", zorder=3)
        ax1.scatter(sells["t"], sells["price"], marker="v", color=BAD, s=14, label="paper sell", zorder=3)
    ax1.ticklabel_format(axis="y", useOffset=False, style="plain")
    ax1.legend(fontsize=8, loc="best", framealpha=0.9, edgecolor="none")
    style(ax1, "Mid price with paper fills")
    ax2.plot(book["t"], book["imbalance"], color=ACCENT, linewidth=0.6)
    ax2.axhline(0, color=MUTED, linewidth=0.6)
    ax2.set_ylim(-1, 1)
    ax2.set_ylabel("imbalance", fontsize=8)
    ax2.set_xlabel("seconds", fontsize=8)
    style(ax2, "")
    charts.append(fig_to_b64(fig))

    fig, ax = plt.subplots(figsize=(7, 2.2))
    ax.plot(book["t"], book["spread"], color=INK, linewidth=0.6)
    ax.set_ylabel("USD", fontsize=8)
    ax.set_xlabel("seconds", fontsize=8)
    style(ax, "Bid-ask spread")
    charts.append(fig_to_b64(fig))

    if not fills.empty:
        f = fills.copy()
        f["t"] = (f["ts_ns"] - t0) / 1e9
        fig, ax = plt.subplots(figsize=(7, 2.4))
        ax.step(f["t"], f["realized_pnl"], where="post", color=GOOD if f["realized_pnl"].iloc[-1] >= 0 else BAD)
        ax.axhline(0, color=MUTED, linewidth=0.6)
        ax.set_ylabel("USD", fontsize=8)
        ax.set_xlabel("seconds", fontsize=8)
        style(ax, "Cumulative realised P&L (after fees)")
        charts.append(fig_to_b64(fig))
    return charts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="out")
    ap.add_argument("--db", default="data/market.db")
    ap.add_argument("--png-dir", help="also write each chart as a PNG into this directory")
    args = ap.parse_args()
    out = Path(args.out)

    summary = json.loads((out / "summary.json").read_text())
    lat = pd.read_csv(out / "latency.csv")
    fills = pd.read_csv(out / "fills.csv")

    imgs = latency_charts(lat)
    if Path(args.db).exists() and summary.get("run_id"):
        imgs += market_charts(args.db, summary["run_id"], fills)

    if args.png_dir:
        png_dir = Path(args.png_dir)
        png_dir.mkdir(parents=True, exist_ok=True)
        # market_charts skips the P&L chart when there are no fills, so names stay aligned.
        for name, b in zip(CHART_NAMES, imgs):
            (png_dir / f"{name}.png").write_bytes(base64.b64decode(b))
        print(f"wrote {len(imgs)} PNGs to {png_dir}")

    L = summary["latency"]
    s = summary["strategy"]
    rows = [
        ("Mode", f"{summary['mode']} · {summary['product']}"),
        ("Messages", f"{summary['messages']:,} ({summary['messages_per_sec']:,.0f} msgs/s)"),
        ("Tick-to-book p50 / p99", f"{L['tick_to_book']['p50_ns']/1e3:.2f} µs / {L['tick_to_book']['p99_ns']/1e3:.2f} µs"),
        ("Parse p50", f"{L['parse']['p50_ns']/1e3:.2f} µs"),
        ("Ring hand-off p50", f"{L['queue']['p50_ns']/1e3:.2f} µs"),
        ("Book apply p50", f"{L['apply']['p50_ns']/1e3:.2f} µs"),
        ("Reconnects / sequence gaps / parse errors",
         f"{summary.get('reconnects', 0)} / {summary['sequence_gaps']} / {summary['parse_errors']}"),
        ("Ring max occupancy", f"{summary['ring']['max_occupancy']:,} / {summary['ring']['capacity']:,}"),
    ]
    if s["enabled"]:
        win = 100 * s["winners"] / s["round_trips"] if s["round_trips"] else 0
        rows += [
            ("Strategy round trips / win rate", f"{s['round_trips']} / {win:.1f}%"),
            ("Net P&L (fees)", f"${s['net_pnl_usd']:.2f} (${s['fees_usd']:.2f})"),
        ]
    table = "\n".join(f"<tr><th>{k}</th><td>{v}</td></tr>" for k, v in rows)
    figs = "\n".join(f'<img src="data:image/png;base64,{b}"/>' for b in imgs)
    html = f"""<!DOCTYPE html><html><head><meta charset="utf-8"><title>Market data engine run</title>
<style>
body{{font-family:-apple-system,Segoe UI,Helvetica,Arial,sans-serif;color:{INK};max-width:820px;margin:32px auto;padding:0 16px}}
h1{{font-size:20px;margin-bottom:4px}} p.sub{{color:#616e7c;margin-top:0}}
table{{border-collapse:collapse;margin:16px 0 24px;width:100%}} th,td{{text-align:left;padding:6px 10px;border-bottom:1px solid #e4e7eb;font-size:14px}}
th{{color:#616e7c;font-weight:500;width:45%}} img{{width:100%;margin:8px 0 18px}}
</style></head><body>
<h1>Low-latency market data engine</h1>
<p class="sub">run {summary.get('run_id')} · {summary['wall_seconds']:.1f} s wall · {summary['market_seconds']:.1f} s of market time</p>
<table>{table}</table>
{figs}
</body></html>"""
    (out / "dashboard.html").write_text(html, encoding="utf-8")
    print(f"wrote {out / 'dashboard.html'}")


if __name__ == "__main__":
    main()
