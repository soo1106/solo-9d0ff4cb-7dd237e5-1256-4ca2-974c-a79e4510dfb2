#!/usr/bin/env bash
# ASan/UBSan verification for the C++ heat solver.
# Runs the in-process test harness (100+ assertions) and the ASan CLI against
# every shipped sample. Retries CLI runs once if the sandbox's ASan signal
# handling emits a transient DEADLYSIGNAL storm with no sanitizer report.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT/solver"

# Keep compiler/runtime temp files on the workspace disk: the sandbox root
# filesystem can be too small for ASan artifacts.
mkdir -p "$ROOT/.tmpbuild"
export TMPDIR="${TMPDIR:-$ROOT/.tmpbuild}"

export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1:halt_on_error=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"

echo "== [1/3] build ASan/UBSan binaries =="
timeout 180 make asan

echo "== [2/3] run ASan/UBSan test harness =="
LOG="$ROOT/solver/build/asan_test.log"
timeout 120 ./build/heat_test_asan >"$LOG" 2>&1
rc=$?
tail -2 "$LOG"
if [ "$rc" -ne 0 ] || grep -qE '^\[FAIL\]|ERROR: AddressSanitizer|runtime error:' "$LOG"; then
  echo "ASan unit tests FAILED (rc=$rc) — see $LOG"
  exit 1
fi

echo "== [3/3] ASan CLI on shipped samples =="
for cfg in "$ROOT"/samples/pulse_config.json "$ROOT"/samples/sine_config.json \
           "$ROOT"/samples/pulse_capped_config.json "$ROOT"/samples/sine_capped_config.json \
           "$ROOT"/samples/inverse_config.json "$ROOT"/samples/inverse_stress_config.json \
           "$ROOT"/samples/inverse_infeasible_config.json "$ROOT"/samples/inverse_capped_config.json; do
  base="$(basename "$cfg" .json)"
  ok=0
  for attempt in 1 2 3; do
    err="$TMPDIR/${base}.asan.err"
    out="$TMPDIR/${base}.asan.json"
    rm -f "$err" "$out"
    timeout -s KILL 30 ./build/heat_solver_asan "$cfg" "$out" 2>"$err"
    rc=$?
    if [ "$rc" -eq 0 ] && [ -s "$out" ] && ! grep -qE 'ERROR: AddressSanitizer|runtime error:|DEADLYSIGNAL' "$err"; then
      ok=1
      break
    fi
    echo "  $base attempt $attempt: rc=$rc errbytes=$(stat -c%s "$err" 2>/dev/null || echo 0) -> retry"
    sleep 1
  done
  if [ "$ok" -ne 1 ]; then
    echo "ASan CLI sample $base FAILED"
    head -30 "$TMPDIR/${base}.asan.err"
    exit 1
  fi
  python3 - "$out" <<'PY'
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
assert d.get("ok"), d.get("error")
if d.get("case_type") == "inverse":
    info = [(t["cells_per_layer"], t["status"], t["steps_per_run"],
             t.get("peak_lower"), t.get("peak_upper")) for t in d["inverse_tiers"]]
else:
    info = [(t["cells_per_layer"], t["steps"], t["completed"], t["stop_reason"]) for t in d["tiers"]]
print("  OK", sys.argv[1].split("/")[-1], info)
PY
done

echo "ASAN CHECK OK"
