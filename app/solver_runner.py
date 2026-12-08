"""Invoke the C++ heat_solver binary as a subprocess and parse its JSON."""
from __future__ import annotations

import json
import os
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BIN = ROOT / "solver" / "build" / "heat_solver"


class SolverError(RuntimeError):
    """The solver rejected the request or failed to run."""


def solver_binary() -> Path:
    return Path(os.environ.get("HEAT_SOLVER_BIN", str(DEFAULT_BIN)))


def solver_available() -> bool:
    return solver_binary().is_file() and os.access(solver_binary(), os.X_OK)


def run_solver(config: dict, timeout: float = 120.0) -> dict:
    """Run the solver with `config` on stdin; return the result envelope."""
    binary = solver_binary()
    if not solver_available():
        raise SolverError(
            f"未找到 C++ 求解器可执行文件: {binary}；请先执行 make release 或使用 Docker 镜像。"
        )

    payload = json.dumps(config, ensure_ascii=False)
    try:
        proc = subprocess.run(
            [str(binary), "-"],
            input=payload,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        raise SolverError(f"求解器在 {timeout:.0f} s 内未完成") from exc
    except OSError as exc:
        raise SolverError(f"无法启动求解器 {binary}: {exc}") from exc

    stdout = (proc.stdout or "").strip()
    try:
        result = json.loads(stdout)
    except json.JSONDecodeError as exc:
        detail = (proc.stderr or stdout or "").strip()[:800]
        raise SolverError(
            f"求解器输出不是合法 JSON（exit={proc.returncode}）: {detail}"
        ) from exc

    if not isinstance(result, dict) or not result.get("ok", False):
        msg = result.get("error") if isinstance(result, dict) else None
        raise SolverError(msg or f"求解失败（exit={proc.returncode}）")

    result["_solver_returncode"] = proc.returncode
    return result
