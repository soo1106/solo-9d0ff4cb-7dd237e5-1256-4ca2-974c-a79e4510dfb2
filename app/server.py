"""Flask trial page for the post-shutdown insulation interlayer heating model.

Routes:
  GET  /               single-page trial UI
  GET  /api/defaults  preset materials, sample configs and UI metadata
  POST /api/solve     validate-passthrough + run the C++ solver, return JSON
  GET  /api/health    liveness + solver binary status

Run locally (after `make -C solver release`):
  python app/server.py
or via Docker Compose (see docker-compose.yml).
"""
from __future__ import annotations

import logging
import os
from typing import Any

from flask import Flask, jsonify, render_template, request

from defaults import default_payload
from solver_runner import SolverError, run_solver, solver_available, solver_binary

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("heat-trial")


def create_app() -> Flask:
    app = Flask(__name__)
    # Emit readable UTF-8 Chinese in API responses (Flask 3 JSON provider).
    app.json.ensure_ascii = False

    @app.get("/")
    def index() -> str:
        return render_template("index.html")

    @app.get("/api/health")
    def health() -> Any:
        return jsonify(
            {
                "ok": True,
                "solver_bin": str(solver_binary()),
                "solver_available": solver_available(),
            }
        )

    @app.get("/api/defaults")
    def defaults() -> Any:
        return jsonify(default_payload())

    @app.post("/api/solve")
    def solve() -> Any:
        payload = request.get_json(silent=True)
        if not isinstance(payload, dict):
            return jsonify({"ok": False, "error": "请求体必须是 JSON 对象"}), 400

        # Lightweight request-shape checks; the C++ solver performs the full
        # physical/numerical validation and returns Chinese error messages.
        case_type = payload.get("case_type")
        if case_type not in ("composite", "sine", "inverse"):
            return jsonify({"ok": False, "error": "case_type 必须是 composite、sine 或 inverse"}), 400
        if not isinstance(payload.get("materials"), list) or not payload["materials"]:
            return jsonify({"ok": False, "error": "materials 必须是非空数组"}), 400
        if not isinstance(payload.get("tiers"), list) or len(payload["tiers"]) != 2:
            return jsonify({"ok": False, "error": "必须提供两个计算档位（16 格与 32 格）"}), 400
        for tier in payload["tiers"]:
            if not isinstance(tier, dict):
                return jsonify({"ok": False, "error": "tiers 元素格式错误"}), 400
            n = tier.get("cells_per_layer")
            cap = tier.get("max_steps")
            if not isinstance(n, int) or n not in (16, 32):
                return jsonify({"ok": False, "error": "两档每层格数必须分别为 16 和 32"}), 400
            if not isinstance(cap, int) or cap < 1 or cap > 10_000_000:
                return jsonify({"ok": False, "error": "每档步数上限须为 1..10,000,000 的整数"}), 400
        if case_type == "inverse":
            inv = payload.get("inverse")
            if not isinstance(inv, dict):
                return jsonify({"ok": False, "error": "反求请求必须包含 inverse 参数对象"}), 400
            d1, d2 = inv.get("stage1_duration"), inv.get("stage2_duration")
            horizon = inv.get("horizon", 7800.0)
            if not isinstance(d1, (int, float)) or not isinstance(d2, (int, float)) or d1 <= 0 or d2 <= 0:
                return jsonify({"ok": False, "error": "两段热面恒温时长都必须为正数"}), 400
            if not isinstance(horizon, (int, float)) or horizon <= 0:
                return jsonify({"ok": False, "error": "观测窗口 horizon 必须为正数"}), 400
            if d1 + d2 > horizon:
                return jsonify({"ok": False, "error": f"两段时长合计 {d1 + d2} s 超过观测窗口 {horizon} s（上限 7800 s）"}), 400
            tmin, tmax = inv.get("temp_min", 25.0), inv.get("temp_max", 800.0)
            if not isinstance(tmin, (int, float)) or not isinstance(tmax, (int, float)) or not (0 <= tmin < tmax):
                return jsonify({"ok": False, "error": "热面温度搜索区间 temp_min/temp_max 非法"}), 400
            readings = inv.get("readings")
            if not isinstance(readings, list) or not (1 <= len(readings) <= 512):
                return jsonify({"ok": False, "error": "夹层读数数量须在 1..512 条之间"}), 400
            for row in readings:
                if not isinstance(row, dict):
                    return jsonify({"ok": False, "error": "读数格式错误"}), 400
                tr, temp, tol = row.get("time"), row.get("temp"), row.get("tol")
                if not isinstance(tr, (int, float)) or not (0 <= tr <= horizon):
                    return jsonify({"ok": False, "error": f"读数时刻须在停炉后 0..{horizon:g} 秒内"}), 400
                if not isinstance(temp, (int, float)):
                    return jsonify({"ok": False, "error": "读数温度必须是数值"}), 400
                if not isinstance(tol, (int, float)) or tol < 0:
                    return jsonify({"ok": False, "error": "读数允许误差须为非负数"}), 400
        elif case_type == "composite":
            sched = payload.get("schedule")
            if not isinstance(sched, list) or not sched:
                return jsonify({"ok": False, "error": "热面分段恒温方案不能为空"}), 400
            for row in sched:
                if not isinstance(row, dict):
                    return jsonify({"ok": False, "error": "恒温段格式错误"}), 400
                temp = row.get("temp")
                dur = row.get("duration")
                if not isinstance(temp, (int, float)) or not isinstance(dur, (int, float)):
                    return jsonify({"ok": False, "error": "每段须包含温度 temp 与时长 duration 数值"}), 400
                if dur <= 0:
                    return jsonify({"ok": False, "error": "恒温段时长必须为正数"}), 400

        try:
            result = run_solver(payload)
        except SolverError as exc:
            log.warning("solver failed: %s", exc)
            return jsonify({"ok": False, "error": str(exc)}), 400
        except Exception as exc:  # pragma: no cover - defensive boundary
            log.exception("unexpected solver error")
            return jsonify({"ok": False, "error": f"服务内部错误: {exc}"}), 500

        log.info(
            "solved case=%s tiers=%s",
            case_type,
            [(t.get("cells_per_layer"), t.get("steps"), t.get("completed")) for t in result.get("tiers", [])],
        )
        return jsonify(result)

    return app


app = create_app()


if __name__ == "__main__":
    port = int(os.environ.get("PORT", "8000"))
    app.run(host="0.0.0.0", port=port, debug=False)
