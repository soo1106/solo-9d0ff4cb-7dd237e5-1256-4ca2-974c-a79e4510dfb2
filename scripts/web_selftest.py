#!/usr/bin/env python3
"""End-to-end self test against the running Flask page/API.

Usage:  python3 scripts/web_selftest.py [BASE_URL]
Checks the served HTML controls, /api/health, /api/defaults, and exercises
/api/solve with the shipped pulse/sine/capped configs plus a edited schedule
and an invalid request. Exits non-zero on the first failed assertion summary.
"""
from __future__ import annotations

import json
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = (sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8000").rstrip("/")

checks = 0
failures = 0


def check(cond: bool, msg: str) -> None:
    global checks, failures
    checks += 1
    print(("[PASS] " if cond else "[FAIL] ") + msg)
    if not cond:
        failures += 1


def get(path: str, timeout: float = 30):
    with urllib.request.urlopen(BASE + path, timeout=timeout) as resp:
        body = resp.read().decode("utf-8")
        return resp.status, body


def post_json(path: str, obj: dict, timeout: float = 120):
    data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        BASE + path, data=data, headers={"Content-Type": "application/json"}, method="POST"
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        body = exc.read().decode("utf-8", errors="replace")
        try:
            return exc.code, json.loads(body)
        except json.JSONDecodeError:
            return exc.code, {"ok": False, "error": body[:500]}


def load_sample(name: str) -> dict:
    return json.loads((ROOT / "samples" / name).read_text(encoding="utf-8"))


def main() -> int:
    # ---- page shell ----
    status, html = get("/")
    check(status == 200, "GET / returns 200")
    for token in [
        "停炉后隔热板夹层升温试算",
        "id=\"trial-form\"",
        "id=\"material-pair\"",
        "id=\"schedule-rows\"",
        "id=\"add-stage\"",
        "id=\"interlayer-limit\"",
        "id=\"cap16\"",
        "id=\"cap32\"",
        "id=\"run-btn\"",
        "id=\"chart-history\"",
        "id=\"chart-profile\"",
        "id=\"chart-sine\"",
        "id=\"comparison-body\"",
        "id=\"sine-table\"",
        "/static/app.js",
        "/static/styles.css",
    ]:
        check(token in html, f"page contains {token}")

    status, body = get("/static/app.js")
    check(status == 200 and "LineChart" in body, "static/app.js served")
    status, body = get("/static/styles.css")
    check(status == 200 and ".tier-card" in body, "static/styles.css served")

    # ---- health + defaults ----
    status, health = get("/api/health")
    health_json = json.loads(health)
    check(status == 200 and health_json.get("ok") is True, "GET /api/health ok")
    check(health_json.get("solver_available") is True,
          f"solver binary available at {health_json.get('solver_bin')}")

    status, defaults = get("/api/defaults")
    dj = json.loads(defaults)
    check(status == 200 and "pulse" in dj["samples"] and "sine" in dj["samples"],
          "GET /api/defaults ships both samples")
    check(len(dj["material_pairs"]) >= 2 and len(dj["material_library"]) >= 3,
          "preset material library / pairs present")

    # ---- pulse full run ----
    pulse = load_sample("pulse_config.json")
    status, res = post_json("/api/solve", pulse)
    check(status == 200 and res.get("ok") is True, "POST pulse config -> ok envelope")
    tiers = {t["cells_per_layer"]: t for t in res.get("tiers", [])}
    check(set(tiers) == {16, 32}, "pulse: two tiers keyed 16/32")
    t16, t32 = tiers.get(16, {}), tiers.get(32, {})
    check(t16.get("completed") and t32.get("completed"), "pulse: both tiers completed")
    check(t16.get("steps") == 358 and t32.get("steps") == 1424,
          f"pulse: step counts 358/1424 (got {t16.get('steps')}/{t32.get('steps')})")
    check(abs(t16.get("time_reached", 0) - 7800) < 1e-6 and
          abs(t32.get("time_reached", 0) - 7800) < 1e-6, "pulse: both reach 7800 s")
    check(res.get("comparison", {}).get("both_completed") is True,
          "pulse: comparison unlocked after both complete")
    il16, il32 = t16.get("interlayer", {}), t32.get("interlayer", {})
    check(110 < il16.get("peak_temp", 0) < 118 and 110 < il32.get("peak_temp", 0) < 118,
          f"pulse: interlayer peaks ~113.7 C (16={il16.get('peak_temp'):.2f}, 32={il32.get('peak_temp'):.2f})")
    check(il16.get("exceeded") and il32.get("exceeded"), "pulse: both tiers exceed 100 C limit")
    check(0 < il16.get("first_exceed_time", -1) <= 7800 and
          0 < il32.get("first_exceed_time", -1) <= 7800,
          "pulse: first exceed times recorded within horizon")
    check(abs(res["comparison"].get("peak_diff", 99) - abs(il32["peak_temp"] - il16["peak_temp"])) < 1e-5,
          "pulse: comparison peak_diff consistent (JSON rounding tolerance)")
    # Switch alignment evidence: stage end times equal cumulative durations.
    for t in (t16, t32):
        ends = t.get("stage_end_times", [])
        check(len(ends) == 4 and abs(ends[-1] - 7800) < 1e-6,
              f"pulse {t['cells_per_layer']}: four aligned stage boundaries")
        for k, row in enumerate(pulse["schedule"]):
            # stage_dt is serialized with %.10g, so allow JSON rounding slack.
            check(abs(t["stage_dt"][k] * t["stage_steps_planned"][k] - row["duration"]) < 1e-6,
                  f"pulse {t['cells_per_layer']}: stage {k+1} dt*n == duration")

    # ---- sine verification ----
    sine = load_sample("sine_config.json")
    status, sres = post_json("/api/solve", sine)
    check(status == 200 and sres.get("ok") is True, "POST sine config -> ok")
    sc = sres.get("sine_convergence", {})
    check(sc.get("available") and sc.get("passed") is True,
          f"sine: convergence passed (max {sc.get('coarse_max'):.4f}->{sc.get('fine_max'):.4f}, "
          f"l2 {sc.get('coarse_l2'):.4f}->{sc.get('fine_l2'):.4f})")
    st = {t["cells_per_layer"]: t for t in sres["tiers"]}
    e16, e32 = st[16]["sine_error"], st[32]["sine_error"]
    check(e16["computed"] and e32["computed"], "sine: errors computed at endpoint")
    check(e32["max_abs"] < e16["max_abs"] and e32["l2"] < e16["l2"],
          "sine: fine-grid errors strictly lower at the same endpoint")
    check(abs(e16["end_time"] - 1800) < 1e-6 and abs(e32["end_time"] - 1800) < 1e-6,
          "sine: same endpoint 1800 s for both tiers")
    check(abs(e16["max_abs"] - 0.1587) < 0.01 and abs(e32["max_abs"] - 0.0398) < 0.01,
          "sine: error magnitudes match verified reference values")

    # ---- capped pulse: incomplete + comparison withheld ----
    capped = load_sample("pulse_capped_config.json")
    status, cres = post_json("/api/solve", capped)
    check(status == 200 and cres.get("ok") is True, "POST capped pulse -> envelope ok")
    ctiers = {t["cells_per_layer"]: t for t in cres["tiers"]}
    check(ctiers[16]["completed"] is False and ctiers[16]["stop_reason"] == "step_cap"
          and ctiers[16]["steps"] == 40, "capped 16: incomplete after exactly 40 steps")
    check(ctiers[32]["completed"] is False and ctiers[32]["stop_reason"] == "step_cap"
          and ctiers[32]["steps"] == 120, "capped 32: incomplete after exactly 120 steps")
    check(cres["comparison"]["both_completed"] is False,
          "capped: comparison withheld unless both complete")

    # ---- edited schedule (add a stage + raise first temp) still aligns ----
    edited = json.loads(json.dumps(pulse))
    edited["schedule"][0]["temp"] = 700
    edited["schedule"].append({"temp": 25.0, "duration": 900.0, "label": "追加尾段"})
    edited["tiers"][0]["max_steps"] = 5000
    edited["tiers"][1]["max_steps"] = 20000
    status, eres = post_json("/api/solve", edited)
    check(status == 200 and eres.get("ok") is True, "edited 5-stage schedule solves")
    if eres.get("ok"):
        et = {t["cells_per_layer"]: t for t in eres["tiers"]}
        target = sum(s["duration"] for s in edited["schedule"])
        check(et[16]["completed"] and abs(et[16]["time_reached"] - target) < 1e-6,
              f"edited: reaches new total {target} s with added stage")
        check(len(et[16]["stage_end_times"]) == 5, "edited: five stage boundaries")

    # ---- invalid payloads ----
    bad = json.loads(json.dumps(pulse))
    bad["tiers"][0]["max_steps"] = 0
    status, bres = post_json("/api/solve", bad)
    check(status == 400 and bres.get("ok") is False and "步数上限" in bres.get("error", ""),
          f"zero cap rejected with Chinese error ({bres.get('error')})")

    bad2 = json.loads(json.dumps(pulse))
    bad2["case_type"] = "bogus"
    status, bres2 = post_json("/api/solve", bad2)
    check(status == 400 and bres2.get("ok") is False, "unknown case_type rejected")

    bad3 = json.loads(json.dumps(pulse))
    bad3["schedule"][0]["duration"] = -10
    status, bres3 = post_json("/api/solve", bad3)
    check(status == 400 and bres3.get("ok") is False, "negative stage duration rejected")

    print(f"\n==== web selftest: {checks} checks, {failures} failures ====")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
