#!/usr/bin/env bash
# The headline benchmark set: every engine on every seed for the same number
# of operations.
#
#   scripts/run_bench.sh path/to/ob_bench [outdir] [orders]
#   SEEDS="1 2 3" PIN=4 scripts/run_bench.sh ./build/bench/ob_bench data 2000000
#
# PIN, when set, is passed as --pin: every run holds that logical CPU.
#
# Two things here are what make the engines comparable:
#
#   - The order the engines run in rotates from seed to seed, so thermal drift
#     and background load do not always land on the same engine.
#   - ob_bench prints a checksum of the event stream it produced. For a given
#     seed every engine must print the same one; if they differ the engines
#     did different work and the script stops.
#
# Writes <outdir>/<engine>_s<seed>.csv, the input to scripts/plot.py.
set -euo pipefail

BENCH=${1:?usage: run_bench.sh path/to/ob_bench [outdir] [orders]}
OUT=${2:-data}
ORDERS=${3:-2000000}
SEEDS=${SEEDS:-"1 2 3 4 5"}
PIN_ARG=${PIN:+--pin=$PIN}
ENGINES=(fast map naive)

mkdir -p "$OUT"
turn=0
for seed in $SEEDS; do
  ref=""
  for k in 0 1 2; do
    engine=${ENGINES[$(((turn + k) % 3))]}
    log=$("$BENCH" --engine="$engine" --orders="$ORDERS" --seed="$seed" \
        $PIN_ARG --out="$OUT/${engine}_s${seed}.csv")
    stream=$(grep -o 'stream=[0-9a-f]*' <<<"$log")
    printf 'seed=%s %-5s %s %s %s\n' "$seed" "$engine" "$stream" \
        "$(grep -o 'throughput=[0-9]* ops/s' <<<"$log")" \
        "$(grep -o 'timer_overhead_ns=[0-9.]*' <<<"$log")"
    if [ -z "$ref" ]; then
      ref=$stream
    elif [ "$stream" != "$ref" ]; then
      echo "seed=$seed: $engine emitted a different event stream ($stream, expected $ref)" >&2
      exit 1
    fi
  done
  turn=$((turn + 1))
done
