#!/usr/bin/env bash
# The measurement run for a bare-metal Linux machine.
#
# STATUS: never run on bare metal. Every number in RESULTS.md so far comes
# from a laptop running Windows. This script has been run end to end only
# under WSL with small sizes, which checks that its steps work and nothing
# about the numbers. Treat its first real run as a test of the script as
# much as of the engine.
#
#   scripts/bare_metal.sh [options]
#     --cpu=N            logical CPU for the single-thread benchmarks
#                        (default: the first isolated CPU, else 2)
#     --pipeline=A,B,C   three CPUs on different physical cores for the
#                        reader, matcher and publisher (default: skip)
#     --itch=FILE        an ITCH 5.0 file, plain or .gz (default: skip)
#     --symbol=SYM       symbol to replay from it (default: AAPL)
#     --out=DIR          where results go (default: results/<host>-<date>)
#     --orders=N         operations per benchmark run (default: 2000000)
#
# It refuses nothing: on a machine that is not set up for measurement it
# says what is wrong and carries on, and the warnings are saved with the
# results so nobody reads the numbers without them.
#
# What "set up for measurement" means, and how to get there:
#
#   1. Not a virtual machine, not WSL.
#   2. The benchmark CPUs kept away from the scheduler and from interrupts.
#      Kernel command line, then reboot:
#          isolcpus=2-7 nohz_full=2-7 rcu_nocbs=2-7
#   3. Fixed frequency:
#          sudo cpupower frequency-set -g performance
#          echo 1 | sudo tee /sys/devices/system/cpu/intel_pstate/no_turbo
#   4. Hyper-threading siblings of the benchmark CPUs idle or offline:
#          cat /sys/devices/system/cpu/cpu2/topology/thread_siblings_list
#          echo 0 | sudo tee /sys/devices/system/cpu/cpuN/online
#   5. Hardware counters readable without root:
#          sudo sysctl kernel.perf_event_paranoid=1
#   6. On a CPU with performance and efficiency cores, pick performance
#      cores. The counters are opened on the core PMU: a thread that runs on
#      an efficiency core is not counted, and ob_bench then reports the
#      counts as "[multiplexed, scaled]". If it says that, the pin is wrong.
set -uo pipefail
cd "$(dirname "$0")/.."

CPU=""
PIPELINE=""
ITCH=""
SYMBOL="AAPL"
OUT=""
ORDERS=2000000
for arg in "$@"; do
    case "$arg" in
        --cpu=*) CPU="${arg#*=}" ;;
        --pipeline=*) PIPELINE="${arg#*=}" ;;
        --itch=*) ITCH="${arg#*=}" ;;
        --symbol=*) SYMBOL="${arg#*=}" ;;
        --out=*) OUT="${arg#*=}" ;;
        --orders=*) ORDERS="${arg#*=}" ;;
        *) echo "unknown option: $arg" >&2; exit 2 ;;
    esac
done

if [ "$(uname -s)" != "Linux" ]; then
    echo "This script is for Linux." >&2
    exit 2
fi

ISOLATED="$(cat /sys/devices/system/cpu/isolated 2>/dev/null || true)"
if [ -z "$CPU" ]; then
    CPU="${ISOLATED%%[-,]*}"
    CPU="${CPU:-2}"
fi
OUT="${OUT:-results/$(hostname)-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$OUT"
ENV="$OUT/environment.txt"
WARNINGS=0
warn() {
    echo "WARNING: $*" | tee -a "$ENV"
    WARNINGS=$((WARNINGS + 1))
}

# ---- record the machine, and say what is wrong with it ---------------------
{
    echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "host: $(hostname)"
    echo "kernel: $(uname -r)"
    echo "cmdline: $(cat /proc/cmdline)"
    echo "commit: $(git rev-parse HEAD 2>/dev/null) $(git status --porcelain 2>/dev/null | wc -l) uncommitted files"
    echo "compiler: $(${CXX:-c++} --version | head -1)"
    echo "benchmark cpu: $CPU    pipeline cpus: ${PIPELINE:-none}"
    echo "isolated cpus: ${ISOLATED:-none}"
    echo
    lscpu
    echo
} > "$ENV" 2>&1

if grep -qi microsoft /proc/version; then
    warn "this is WSL: the hypervisor schedules these CPUs, and hardware counters are not available"
elif grep -q '^flags.* hypervisor' /proc/cpuinfo; then
    warn "this is a virtual machine: another tenant's work appears in these numbers"
fi
GOV="/sys/devices/system/cpu/cpu$CPU/cpufreq/scaling_governor"
if [ -r "$GOV" ] && [ "$(cat "$GOV")" != "performance" ]; then
    warn "cpu$CPU frequency governor is '$(cat "$GOV")', not 'performance'"
fi
if [ -r /sys/devices/system/cpu/intel_pstate/no_turbo ] &&
   [ "$(cat /sys/devices/system/cpu/intel_pstate/no_turbo)" = "0" ]; then
    warn "turbo boost is on: frequency depends on temperature and on what other cores are doing"
fi
# /sys/.../isolated prints ranges ("2-7,10"); expand them before deciding.
if ! python3 - "$ISOLATED" "$CPU" <<'PY' 2>/dev/null
import sys
cpus = set()
for part in filter(None, sys.argv[1].strip().split(",")):
    lo, _, hi = part.partition("-")
    cpus.update(range(int(lo), int(hi or lo) + 1))
sys.exit(0 if int(sys.argv[2]) in cpus else 1)
PY
then
    warn "cpu$CPU is not isolated (isolcpus): the scheduler can put other work on it"
fi
SIBLINGS="/sys/devices/system/cpu/cpu$CPU/topology/thread_siblings_list"
if [ -r "$SIBLINGS" ] && [ "$(cat "$SIBLINGS")" != "$CPU" ]; then
    warn "cpu$CPU shares a physical core with $(cat "$SIBLINGS"): keep the sibling idle or offline"
fi
PARANOID="$(cat /proc/sys/kernel/perf_event_paranoid 2>/dev/null || echo 9)"
if [ "$PARANOID" -gt 2 ]; then
    warn "kernel.perf_event_paranoid=$PARANOID: hardware counters will be unavailable"
fi
PLOTS=1
if ! python3 -c "import pandas, matplotlib" 2>/dev/null; then
    warn "python3 has no pandas or matplotlib: the tables, figures and sweeps are skipped (the raw CSVs are still written)"
    PLOTS=0
fi

# ---- build -----------------------------------------------------------------
BUILD="build-bare-metal"
cmake -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DOB_NATIVE=ON -DOB_BUILD_TESTS=OFF \
    > "$OUT/build.log" 2>&1 &&
    cmake --build "$BUILD" -j"$(nproc)" >> "$OUT/build.log" 2>&1 ||
    { echo "build failed; see $OUT/build.log" >&2; exit 1; }
BENCH="$BUILD/bench/ob_bench"

# ---- 1. latency, every book on every seed ----------------------------------
echo "== latency: three books, five seeds, pinned to cpu$CPU"
PIN="$CPU" bash scripts/run_bench.sh "$BENCH" "$OUT/latency" "$ORDERS" \
    2>&1 | tee "$OUT/run_bench.log"
[ "${PIPESTATUS[0]}" -eq 0 ] || warn "run_bench.sh failed: the books did not agree, or a run crashed"
if [ "$PLOTS" = 1 ]; then
    python3 scripts/plot.py "$OUT"/latency/*.csv --outdir "$OUT/figures" \
        > "$OUT/plot.log" 2>&1 || warn "plot.py failed; see $OUT/plot.log"
fi

# ---- 2. hardware counters over the measured region -------------------------
echo "== hardware counters"
for engine in fast map; do
    "$BENCH" --engine="$engine" --orders="$ORDERS" --seed=1 --pin="$CPU" --counters \
        --out="$OUT/counters_$engine.csv" > "$OUT/counters_$engine.txt" 2>&1 ||
        warn "ob_bench --counters failed for $engine"
    grep -q "multiplexed" "$OUT/counters_$engine.txt" &&
        warn "$engine: counters were multiplexed or the thread left the counted core type; see step 6 above"
    grep -q "counters unavailable" "$OUT/counters_$engine.txt" &&
        warn "$engine: $(grep -m1 "counters unavailable" "$OUT/counters_$engine.txt" | cut -c1-160)"
done
grep -h -A12 "counters over the measured region" "$OUT"/counters_*.txt 2>/dev/null

# ---- 3. how latency moves with book size and with capacity -----------------
if [ "$PLOTS" = 1 ]; then
    echo "== sweeps"
    python3 scripts/sweep_depth.py --bench "$BENCH" --outdir "$OUT/figures" --pin "$CPU" \
        > "$OUT/sweep_depth.log" 2>&1 || warn "sweep_depth.py failed; see $OUT/sweep_depth.log"
    python3 scripts/sweep_capacity.py --bench "$BENCH" --outdir "$OUT/figures" --pin "$CPU" \
        > "$OUT/sweep_capacity.log" 2>&1 || warn "sweep_capacity.py failed; see $OUT/sweep_capacity.log"
fi

# ---- 4. real data ----------------------------------------------------------
if [ -n "$ITCH" ]; then
    echo "== ITCH replay: $SYMBOL from $ITCH"
    case "$ITCH" in
        *.gz) READ=(gzip -dc "$ITCH") ;;
        *) READ=(cat "$ITCH") ;;
    esac
    "${READ[@]}" | "$BUILD/tools/itch_replay" --symbol="$SYMBOL" --pin="$CPU" - \
        2>&1 | tee "$OUT/itch_$SYMBOL.txt"
    [ "${PIPESTATUS[1]}" -eq 0 ] || warn "itch_replay exited non-zero; see $OUT/itch_$SYMBOL.txt"
fi

# ---- 5. three threads ------------------------------------------------------
if [ -n "$PIPELINE" ]; then
    echo "== pipeline on cpus $PIPELINE"
    "$BUILD/tools/ob_pipeline" --orders="$ORDERS" --cpus="$PIPELINE" \
        2>&1 | tee "$OUT/pipeline.txt"
    [ "${PIPESTATUS[0]}" -eq 0 ] || warn "ob_pipeline exited non-zero; see $OUT/pipeline.txt"
fi

echo
echo "results in $OUT"
if [ "$WARNINGS" -gt 0 ]; then
    echo "$WARNINGS warning(s), recorded in $ENV. Numbers from this run carry them."
fi
