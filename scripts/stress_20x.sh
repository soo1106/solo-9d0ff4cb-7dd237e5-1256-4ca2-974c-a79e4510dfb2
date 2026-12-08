#!/usr/bin/env bash
# 20x repeatability + peak-RSS check for the inverse stress workload.
#
# Runs the RELEASE solver 20 times on samples/inverse_stress_config.json
# (600/1200 s stages; 512 uniformly spaced 25 +/- 0.30 C readings over
# 0..7800 s). Every run must produce byte-identical result JSON, and the
# process peak resident set (VmHWM) must stay under 16 MiB.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${HEAT_SOLVER_BIN:-$ROOT/solver/build/heat_solver}"
CFG="$ROOT/samples/inverse_stress_config.json"
RUNS="${RUNS:-20}"
RSS_LIMIT_KIB=$((16 * 1024))   # 16 MiB
OUTDIR="$ROOT/.tmpbuild/stress20"
mkdir -p "$OUTDIR"

if [ ! -x "$BIN" ]; then
  echo "release solver missing: $BIN (run make -C solver release)" >&2
  exit 2
fi

max_rss_kib=0
declare -a hashes
for i in $(seq 1 "$RUNS"); do
  out="$OUTDIR/run_${i}.json"
  "$BIN" "$CFG" "$out" >/dev/null &
  pid=$!
  peak=0
  while kill -0 "$pid" 2>/dev/null; do
    hwm=$(awk '/VmHWM/{print $2}' "/proc/$pid/status" 2>/dev/null)
    if [ -n "${hwm:-}" ] && [ "$hwm" -gt "$peak" ]; then peak=$hwm; fi
  done
  wait "$pid"
  rc=$?
  if [ "$rc" -ne 0 ]; then
    echo "run $i FAILED with exit $rc" >&2
    exit 1
  fi
  if [ "$peak" -gt "$max_rss_kib" ]; then max_rss_kib=$peak; fi
  # Hash the deterministic payload: elapsed_ms is wall-clock timing and is
  # expected to vary between runs, so strip every timing field first.
  hashes[$i]=$(python3 - "$out" <<'PY'
import hashlib, json, sys
def strip(o):
    if isinstance(o, dict):
        return {k: strip(v) for k, v in o.items() if k != "elapsed_ms"}
    if isinstance(o, list):
        return [strip(v) for v in o]
    return o
d = strip(json.load(open(sys.argv[1], encoding="utf-8")))
print(hashlib.sha256(json.dumps(d, ensure_ascii=False, sort_keys=True).encode("utf-8")).hexdigest())
PY
)
  printf '  run %02d: rc=0 peakRSS=%6d KiB sha256=%s\n' "$i" "$peak" "${hashes[$i]:0:16}"
done

# All hashes must be identical.
first="${hashes[1]}"
mismatch=0
for i in $(seq 1 "$RUNS"); do
  if [ "${hashes[$i]}" != "$first" ]; then mismatch=1; fi
done

python3 - "$OUTDIR/run_1.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
assert d["ok"], d.get("error")
for t in d["inverse_tiers"]:
    assert t["status"] == "ok" and t["feasible"], (t["status"], t.get("message"))
fine = [t for t in d["inverse_tiers"] if t["cells_per_layer"] == 32][0]
print("fine interval: [%.4f, %.4f] C; steps/run=%d; polygon verts=%d"
      % (fine["peak_lower"], fine["peak_upper"],
         fine["steps_per_run"], len(fine["polygon"])))
PY

echo "------------------------------------------------------------"
echo "runs=$RUNS  distinct_hashes=$(printf '%s\n' "${hashes[@]}" | sort -u | wc -l)  peakRSS=${max_rss_kib} KiB ($((max_rss_kib / 1024)).$(( (max_rss_kib % 1024) * 10 / 1024 )) MiB)"
if [ "$mismatch" -ne 0 ]; then
  echo "FAIL: results were not identical across runs" >&2
  exit 1
fi
if [ "$max_rss_kib" -gt "$RSS_LIMIT_KIB" ]; then
  echo "FAIL: peak RSS ${max_rss_kib} KiB exceeds ${RSS_LIMIT_KIB} KiB (16 MiB)" >&2
  exit 1
fi
echo "STRESS 20x OK: identical results, peak RSS under 16 MiB"
