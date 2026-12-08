#!/usr/bin/env python3
"""End-to-end self test against the running Flask page/API.

Usage:  python3 scripts/web_selftest.py [BASE_URL]
Checks the served HTML controls, /api/health, /api/defaults, the inverse
peak-temperature workflow (headline sample, 512-reading stress, infeasible and
step-cap paths, validation), and keeps the forward pulse/sine regressions.
"""
from __future__ import annotations

import json
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = (sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8000").rstrip("/")

REF_LO, REF_HI = 641.23, 658.62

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
        "热面峰温反求",
        'id="trial-form"',
        'id="material-pair"',
        'id="schedule-rows"',
        'id="add-stage"',
        'id="add-reading"',
        'id="reading-rows"',
        'id="inv-d1"',
        'id="inv-d2"',
        'id="interlayer-limit"',
        'id="cap16"',
        'id="cap32"',
        'id="run-btn"',
        'id="chart-polygon"',
        'id="chart-history"',
        'id="chart-profile"',
        'id="chart-sine"',
        'id="inverse-summary-body"',
        "/static/app.js",
        "/static/styles.css",
    ]:
        check(token in html, f"page contains {token}")

    status, body = get("/static/app.js")
    check(status == 200 and "LineChart" in body and "REFERENCE_INTERVAL" in body,
          "static/app.js served with inverse chart logic")
    status, body = get("/static/styles.css")
    check(status == 200 and ".tier-card" in body and ".reading-table" in body,
          "static/styles.css served")

    # ---- health + defaults ----
    status, health = get("/api/health")
    health_json = json.loads(health)
    check(status == 200 and health_json.get("ok") is True, "GET /api/health ok")
    check(health_json.get("solver_available") is True,
          f"solver binary available at {health_json.get('solver_bin')}")

    status, defaults = get("/api/defaults")
    dj = json.loads(defaults)
    check(status == 200 and {"pulse", "sine", "inverse", "inverse_stress"} <= set(dj["samples"]),
          "GET /api/defaults ships inverse + forward samples")
    check(dj.get("default_sample") == "inverse", "default landing sample is inverse")
    lim = dj.get("inverse_limits", {})
    check(lim.get("horizon") == 7800.0 and lim.get("max_readings") == 512
          and lim.get("temp_min") == 25.0 and lim.get("temp_max") == 800.0,
          "inverse limits exposed (7800 s, 512 readings, 25..800 C)")
    check(len(dj["material_pairs"]) >= 2 and len(dj["material_library"]) >= 3,
          "preset material library / pairs present")

    # =====================================================================
    # inverse headline sample
    # =====================================================================
    inv = load_sample("inverse_config.json")
    status, res = post_json("/api/solve", inv)
    check(status == 200 and res.get("ok") is True and res.get("case_type") == "inverse",
          "POST inverse config -> ok envelope")
    itiers = {t["cells_per_layer"]: t for t in res.get("inverse_tiers", [])}
    check(set(itiers) == {16, 32}, "inverse: two tiers keyed 16/32")
    i16, i32 = itiers[16], itiers[32]
    check(i16["status"] == "ok" and i32["status"] == "ok" and i16["feasible"] and i32["feasible"],
          "inverse: both tiers feasible")
    check(i16["peak_lower"] is not None and i32["peak_upper"] is not None,
          "inverse: finite interval emitted (not null)")
    # Reference interval 641.23..658.62 is the fine-grid converged value.
    e16lo, e16hi = abs(i16["peak_lower"] - REF_LO), abs(i16["peak_upper"] - REF_HI)
    e32lo, e32hi = abs(i32["peak_lower"] - REF_LO), abs(i32["peak_upper"] - REF_HI)
    print(f"  coarse interval [{i16['peak_lower']:.2f}, {i16['peak_upper']:.2f}] "
          f"errors=({e16lo:.3f},{e16hi:.3f})")
    print(f"  fine   interval [{i32['peak_lower']:.2f}, {i32['peak_upper']:.2f}] "
          f"errors=({e32lo:.3f},{e32hi:.3f})")
    check(e32lo <= 1.0 and e32hi <= 1.0, "inverse fine: both endpoint errors <= 1 C vs reference")
    check(e32lo < e16lo and e32hi < e16hi,
          "inverse: fine errors strictly smaller than coarse at BOTH ends")
    check(25.0 <= i32["peak_lower"] <= i32["peak_upper"] <= 800.0,
          "inverse: fine interval inside the 25..800 C box")
    check(i16["steps_per_run"] == 357 and i32["steps_per_run"] == 1424,
          f"inverse: coefficient run steps 357/1424 "
          f"(got {i16['steps_per_run']}/{i32['steps_per_run']})")
    check(abs(i32["time_reached"] - 7800.0) < 1e-6, "inverse: fine run reaches 7800 s")
    check(len(i32["polygon"]) >= 3, "inverse: feasible polygon has >=3 vertices")
    for p in i32["polygon"]:
        check(25.0 - 1e-7 <= p[0] <= 800.0 + 1e-7 and 25.0 - 1e-7 <= p[1] <= 800.0 + 1e-7,
              "inverse: polygon vertex inside temperature box")
    # Stage 1 dominates the peak for this sample.
    check(abs(i32["peak_lower"] - i32["t1_lower"]) < 1e-9 and
          abs(i32["peak_upper"] - i32["t1_upper"]) < 1e-9,
          "inverse: peak equals stage-1 extrema (T1 dominates)")
    check(i32["t2_upper"] < i32["t1_lower"], "inverse: stage 2 is the cooler stage")

    # =====================================================================
    # inverse 512-reading stress workload
    # =====================================================================
    stress = load_sample("inverse_stress_config.json")
    check(len(stress["inverse"]["readings"]) == 512, "stress sample carries 512 readings")
    status, sres = post_json("/api/solve", stress, timeout=120)
    check(status == 200 and sres.get("ok") is True, "POST 512-reading stress -> ok")
    st32 = {t["cells_per_layer"]: t for t in sres["inverse_tiers"]}[32]
    check(st32["status"] == "ok" and st32["feasible"], "stress: fine tier feasible")
    check(st32["peak_lower"] == 25.0 and st32["peak_upper"] < 60.0,
          f"stress: room-temp readings bound peak near room (upper={st32['peak_upper']:.2f})")

    # =====================================================================
    # inverse infeasible + step-cap paths
    # =====================================================================
    infeas = load_sample("inverse_infeasible_config.json")
    status, fres = post_json("/api/solve", infeas)
    check(status == 200 and fres.get("ok") is True, "infeasible: envelope ok (domain valid)")
    for t in fres["inverse_tiers"]:
        check(t["status"] == "infeasible" and t["feasible"] is False
              and t["peak_lower"] is None and t["peak_upper"] is None
              and t["polygon"] == [] and t["message"],
              f"infeasible {t['cells_per_layer']}: empty interval + Chinese notice")

    capped = load_sample("inverse_capped_config.json")
    status, cres = post_json("/api/solve", capped)
    check(status == 200 and cres.get("ok") is True, "step-cap: envelope ok")
    ct = {t["cells_per_layer"]: t for t in cres["inverse_tiers"]}
    check(ct[16]["status"] == "ok" and ct[16]["feasible"], "step-cap: coarse tier unaffected")
    check(ct[32]["status"] == "step_cap" and ct[32]["step_capped"] is True
          and ct[32]["peak_lower"] is None and ct[32]["peak_upper"] is None
          and ct[32]["steps_per_run"] == 200 and ct[32]["message"],
          "step-cap fine: budget exhausted, interval empty + Chinese notice")

    # =====================================================================
    # inverse Flask-side validation (HTTP 400 + Chinese errors)
    # =====================================================================
    bad = json.loads(json.dumps(inv))
    bad["inverse"]["stage1_duration"] = 5000.0
    bad["inverse"]["stage2_duration"] = 4000.0
    status, b = post_json("/api/solve", bad)
    check(status == 400 and not b.get("ok") and "7800" in b.get("error", ""),
          f"durations over 7800 s rejected ({b.get('error')})")

    bad = json.loads(json.dumps(inv))
    bad["inverse"]["readings"] = []
    status, b = post_json("/api/solve", bad)
    check(status == 400 and "读数" in b.get("error", ""), "empty readings rejected")

    bad = json.loads(json.dumps(inv))
    bad["inverse"]["readings"][0]["time"] = 9000.0
    status, b = post_json("/api/solve", bad)
    check(status == 400 and "0..7800" in b.get("error", ""), "reading past horizon rejected")

    bad = json.loads(json.dumps(inv))
    bad["inverse"]["readings"][0]["tol"] = -0.2
    status, b = post_json("/api/solve", bad)
    check(status == 400 and "误差" in b.get("error", ""), "negative tolerance rejected")

    bad = json.loads(json.dumps(inv))
    bad["inverse"]["readings"] = [{"time": 1.0, "temp": 30.0, "tol": 0.1}] * 513
    status, b = post_json("/api/solve", bad)
    check(status == 400 and "512" in b.get("error", ""), "more than 512 readings rejected")

    bad = json.loads(json.dumps(inv))
    bad["case_type"] = "bogus"
    status, b = post_json("/api/solve", bad)
    check(status == 400 and not b.get("ok"), "unknown case_type rejected")

    bad = json.loads(json.dumps(inv))
    bad["tiers"][0]["max_steps"] = 0
    status, b = post_json("/api/solve", bad)
    check(status == 400 and "步数上限" in b.get("error", ""), "zero cap rejected")

    # Missing inverse object.
    bad = json.loads(json.dumps(inv))
    del bad["inverse"]
    status, b = post_json("/api/solve", bad)
    check(status == 400 and "inverse" in b.get("error", ""), "missing inverse object rejected")

    # =====================================================================
    # forward regressions: pulse + sine + capped pulse
    # =====================================================================
    pulse = load_sample("pulse_config.json")
    status, res = post_json("/api/solve", pulse)
    check(status == 200 and res.get("ok") is True, "POST pulse config -> ok envelope")
    tiers = {t["cells_per_layer"]: t for t in res.get("tiers", [])}
    t16, t32 = tiers.get(16, {}), tiers.get(32, {})
    check(t16.get("completed") and t32.get("completed"), "pulse: both tiers completed")
    check(t16.get("steps") == 358 and t32.get("steps") == 1424,
          f"pulse: step counts 358/1424 (got {t16.get('steps')}/{t32.get('steps')})")
    check(abs(t16.get("time_reached", 0) - 7800) < 1e-6, "pulse: reaches 7800 s")
    check(res.get("comparison", {}).get("both_completed") is True,
          "pulse: comparison unlocked")
    il16, il32 = t16.get("interlayer", {}), t32.get("interlayer", {})
    check(110 < il16.get("peak_temp", 0) < 118 and 110 < il32.get("peak_temp", 0) < 118,
          "pulse: interlayer peaks ~113.7 C")

    sine = load_sample("sine_config.json")
    status, sres = post_json("/api/solve", sine)
    check(status == 200 and sres.get("ok") is True, "POST sine config -> ok")
    sc = sres.get("sine_convergence", {})
    check(sc.get("available") and sc.get("passed") is True, "sine: convergence passed")
    st = {t["cells_per_layer"]: t for t in sres["tiers"]}
    check(st[32]["sine_error"]["max_abs"] < st[16]["sine_error"]["max_abs"],
          "sine: fine-grid error lower")

    capped_pulse = load_sample("pulse_capped_config.json")
    status, cres = post_json("/api/solve", capped_pulse)
    check(status == 200 and cres.get("ok") is True, "capped pulse -> envelope ok")
    ctiers = {t["cells_per_layer"]: t for t in cres["tiers"]}
    check(ctiers[16]["stop_reason"] == "step_cap" and ctiers[16]["steps"] == 40,
          "capped 16: step_cap after 40 steps")
    check(cres["comparison"]["both_completed"] is False, "capped: comparison withheld")

    print(f"\n==== web selftest: {checks} checks, {failures} failures ====")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
