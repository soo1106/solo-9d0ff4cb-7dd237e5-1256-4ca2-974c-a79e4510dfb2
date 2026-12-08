#!/usr/bin/env bash
# Full delivery verification:
#   1. C++ release build + built-in numerical self test
#   2. ASan/UBSan build + 100+ assertion harness + ASan CLI on all samples
#   3. Flask server + 59-check HTTP/API self test
# Optional frontend DOM smoke (needs jsdom; see scripts/jsdom_smoke.js).
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

echo "=============================================================="
echo "[1/3] C++ release build + builtin self test"
echo "=============================================================="
make -C "$ROOT/solver" release
"$ROOT/solver/build/heat_solver" --selftest > /tmp/verify_selftest.log 2>&1 || {
  echo "builtin self test FAILED"; tail -40 /tmp/verify_selftest.log; exit 1;
}
tail -3 /tmp/verify_selftest.log

echo "=============================================================="
echo "[2/3] ASan/UBSan checks"
echo "=============================================================="
bash "$ROOT/scripts/asan_check.sh"

echo "=============================================================="
echo "[3/3] Flask web/API self test"
echo "=============================================================="
bash "$ROOT/scripts/run_web_selftest.sh"

echo
echo "ALL VERIFICATION STEPS PASSED"
