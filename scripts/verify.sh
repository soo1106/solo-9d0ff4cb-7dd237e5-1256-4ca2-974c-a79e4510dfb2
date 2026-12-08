#!/usr/bin/env bash
# Full delivery verification:
#   1. C++ release build + built-in numerical self test
#   2. ASan/UBSan build + assertion harness + ASan CLI on all samples
#   3. Flask server + HTTP/API self test (inverse + forward paths)
#   4. Release 20x repeatability + peak-RSS check on the 512-reading workload
# Optional frontend DOM smoke (needs jsdom; see scripts/jsdom_smoke.js).
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

# Keep temp artifacts on the workspace disk (the sandbox root fs may be small).
mkdir -p "$ROOT/.tmpbuild"
export TMPDIR="${TMPDIR:-$ROOT/.tmpbuild}"
SELFTEST_LOG="$TMPDIR/verify_selftest.log"

echo "=============================================================="
echo "[1/4] C++ release build + builtin self test"
echo "=============================================================="
make -C "$ROOT/solver" release
"$ROOT/solver/build/heat_solver" --selftest > "$SELFTEST_LOG" 2>&1 || {
  echo "builtin self test FAILED"; tail -40 "$SELFTEST_LOG"; exit 1;
}
tail -3 "$SELFTEST_LOG"

echo "=============================================================="
echo "[2/4] ASan/UBSan checks"
echo "=============================================================="
bash "$ROOT/scripts/asan_check.sh"

echo "=============================================================="
echo "[3/4] Flask web/API self test"
echo "=============================================================="
bash "$ROOT/scripts/run_web_selftest.sh"

echo "=============================================================="
echo "[4/4] Release 20x repeatability + peak RSS (<=16 MiB)"
echo "=============================================================="
bash "$ROOT/scripts/stress_20x.sh"

echo
echo "ALL VERIFICATION STEPS PASSED"
