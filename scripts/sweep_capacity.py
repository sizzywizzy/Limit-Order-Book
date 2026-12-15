#!/usr/bin/env python3
"""Latency versus configured capacity, at a fixed book size.

`--capacity` sizes FastBook's order pool (32 B per slot) and, through it, its
id index (16 B per cell, twice the capacity rounded up to a power of two). The
flow keeps the same few hundred orders resting whatever the capacity, so this
sweep changes how much memory those live entries are spread over and nothing
else: the operation stream is identical at every capacity, and the script
checks that from the `stream=` checksum ob_bench prints.

For MapBook the capacity only sizes the bucket array reserved for its
std::unordered_map, so it is the control.

Usage:
    python3 scripts/sweep_capacity.py --bench ./build/bench/ob_bench
    python3 scripts/sweep_capacity.py --bench ./build/bench/ob_bench --pin 4

Writes into --outdir:
    latency_vs_capacity.csv   one row per (capacity, engine, operation)
    latency_vs_capacity.md    p50 per operation and cancel p99, as a table
"""

from __future__ import annotations

import argparse
import csv
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

DEFAULT_CAPACITIES = [2048, 8192, 32768, 131072, 524288, 2097152]
ENGINES = ("map", "fast")
OPERATIONS = ("cancel", "add_passive", "add_aggressive", "reduce")


def parse_args(argv: list[str]) -> argparse.Namespace:
    p = argparse.ArgumentParser(
        description="Sweep configured capacity at a fixed book size.",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    p.add_argument("--bench", type=Path, required=True, help="path to ob_bench")
    p.add_argument("--outdir", type=Path, default=REPO / "docs" / "figures")
    p.add_argument("--capacities",
                   default=",".join(str(c) for c in DEFAULT_CAPACITIES))
    p.add_argument("--depth", type=int, default=50)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--ops", type=int, default=400_000)
    p.add_argument("--pin", type=int, default=None,
                   help="logical CPU to pin every run to (ob_bench --pin)")
    return p.parse_args(argv)


def human(n_bytes: int) -> str:
    return (f"{n_bytes // (1 << 20)} MiB" if n_bytes >= 1 << 20
            else f"{n_bytes // (1 << 10)} KiB")


def index_bytes(capacity: int) -> int:
    """FastBook's id index: 16 B cells, >= 2x capacity, power of two."""
    cells = 1
    while cells < 2 * capacity:
        cells *= 2
    return 16 * cells


def main(argv: list[str]) -> int:
    import numpy as np
    import pandas as pd

    args = parse_args(argv)
    if not args.bench.is_file():
        sys.exit(f"no such binary: {args.bench}")
    capacities = [int(c) for c in args.capacities.split(",")]
    args.outdir.mkdir(parents=True, exist_ok=True)

    rows = []
    streams = set()
    with tempfile.TemporaryDirectory() as tmp:
        for capacity in capacities:
            for engine in ENGINES:
                out_csv = Path(tmp) / f"{engine}_c{capacity}.csv"
                cmd = [str(args.bench), f"--engine={engine}", f"--orders={args.ops}",
                       f"--depth={args.depth}", f"--capacity={capacity}",
                       f"--seed={args.seed}", f"--out={out_csv}"]
                if args.pin is not None:
                    cmd.append(f"--pin={args.pin}")
                proc = subprocess.run(cmd, capture_output=True, text=True)
                if proc.returncode != 0:
                    sys.exit(f"ob_bench failed for {engine} capacity={capacity}:\n"
                             f"{proc.stderr}")
                resting = int(re.search(r"resting=(\d+)", proc.stdout).group(1))
                streams.add(re.search(r"stream=([0-9a-f]+)", proc.stdout).group(1))

                df = pd.read_csv(out_csv)
                line = f"{engine:5s} capacity={capacity:8d} resting={resting:5d}"
                for op in OPERATIONS:
                    v = df[df["operation"] == op]["latency_ns"].to_numpy()
                    p50 = float(np.percentile(v, 50, method="lower"))
                    p99 = float(np.percentile(v, 99, method="lower"))
                    rows.append({"capacity": capacity, "engine": engine,
                                 "operation": op, "resting": resting,
                                 "p50": p50, "p99": p99, "samples": int(v.size)})
                    line += f"  {op}={p50:.0f}"
                print(line, flush=True)

    if len(streams) != 1:
        sys.exit(f"runs emitted {len(streams)} different event streams; the "
                 "capacity changed the workload, so the rows are not comparable")

    csv_out = args.outdir / "latency_vs_capacity.csv"
    with csv_out.open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {csv_out}")

    by = {(r["capacity"], r["engine"], r["operation"]): r for r in rows}
    lines = [
        "| Capacity | FastBook id index | Engine | cancel p50 | add_passive p50 "
        "| add_aggressive p50 | reduce p50 | cancel p99 |",
        "|---|---|---|---|---|---|---|---|",
    ]
    for capacity in capacities:
        for engine in ENGINES:
            cells = [f"{by[(capacity, engine, op)]['p50']:,.0f}" for op in OPERATIONS]
            lines.append(
                f"| {capacity:,} | {human(index_bytes(capacity))} | {engine} | "
                + " | ".join(cells)
                + f" | {by[(capacity, engine, 'cancel')]['p99']:,.0f} |"
            )
    resting = rows[0]["resting"]
    lines.append("")
    lines.append(
        f"Nanoseconds per operation; {resting} resting orders at the end of every "
        f"run, identical operation stream at every capacity (seed {args.seed}, "
        f"{args.ops:,} operations). Generated by `scripts/sweep_capacity.py`; do "
        "not edit by hand."
    )
    md_out = args.outdir / "latency_vs_capacity.md"
    md_out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"wrote {md_out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
