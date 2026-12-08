#!/usr/bin/env bash
# Start the Flask app (release solver) and run scripts/web_selftest.py against it.
# Usage:  bash scripts/run_web_selftest.sh
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

export HEAT_SOLVER_BIN="${HEAT_SOLVER_BIN:-$ROOT/solver/build/heat_solver}"
PORT="${PORT:-8000}"
BASE_URL="${BASE_URL:-http://127.0.0.1:${PORT}}"
PY="${PYTHON_BIN:-python3}"

if [ ! -x "$HEAT_SOLVER_BIN" ]; then
  echo "release solver missing -> building"
  make -C "$ROOT/solver" release
fi

if ! "$PY" -c "import flask" 2>/dev/null; then
  echo "Flask not importable by $PY. Install with: $PY -m pip install -r requirements.txt"
  echo "(in this sandbox a user-site install under a writable HOME may be needed.)"
  exit 2
fi

LOG="/tmp/heat_flask_selftest.log"
: > "$LOG"
echo "starting Flask on $BASE_URL (log: $LOG)"
PORT="$PORT" "$PY" app/server.py >"$LOG" 2>&1 &
SRV_PID=$!

cleanup() {
  kill "$SRV_PID" 2>/dev/null || true
  wait "$SRV_PID" 2>/dev/null || true
}
trap cleanup EXIT

# Wait for /api/health.
ready=0
for _ in $(seq 1 80); do
  if curl -sf "$BASE_URL/api/health" >/dev/null 2>&1; then ready=1; break; fi
  if ! kill -0 "$SRV_PID" 2>/dev/null; then
    echo "Flask process exited early; last log lines:"
    tail -40 "$LOG"
    exit 1
  fi
  sleep 0.25
done
if [ "$ready" -ne 1 ]; then
  echo "server did not become ready; log tail:"
  tail -40 "$LOG"
  exit 1
fi

"$PY" scripts/web_selftest.py "$BASE_URL"
rc=$?
if [ "$rc" -ne 0 ]; then
  echo "---- Flask log tail ----"
  tail -40 "$LOG"
fi
exit "$rc"
