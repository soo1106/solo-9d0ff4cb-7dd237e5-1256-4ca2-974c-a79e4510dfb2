#!/usr/bin/env python3
"""Export the canonical Flask default configs to samples/*.json.

These JSON files are used by the C++ CLI / ASan checks and can also be posted
directly to /api/solve. Run from anywhere:  python3 scripts/export_samples.py
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "app"))

from defaults import (  # noqa: E402
    inverse_config,
    inverse_stress_config,
    pulse_config,
    sine_config,
)


def main() -> int:
    out_dir = ROOT / "samples"
    out_dir.mkdir(parents=True, exist_ok=True)
    files = {
        "pulse_config.json": pulse_config(),
        "sine_config.json": sine_config(),
        # A deliberately tight cap used to exercise the incomplete path.
        "pulse_capped_config.json": pulse_config(cap16=40, cap32=120),
        "sine_capped_config.json": sine_config(cap16=5, cap32=20),
        # Inverse headline sample: 600/1200 s stages, two interlayer readings.
        "inverse_config.json": inverse_config(),
        # 512 uniform 25 +/- 0.30 C readings over 0..7800 s (stress/repeatability).
        "inverse_stress_config.json": inverse_stress_config(),
        # Incompatible readings -> empty interval notice.
        "inverse_infeasible_config.json": inverse_config(readings=[
            {"time": 1800.0, "temp": 73.02, "tol": 0.30},
            {"time": 3600.0, "temp": 200.0, "tol": 0.30},
        ]),
        # Fine tier capped before the first reading -> step-cap empty interval.
        "inverse_capped_config.json": inverse_config(cap16=2000, cap32=200),
    }
    for name, cfg in files.items():
        path = out_dir / name
        path.write_text(json.dumps(cfg, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"wrote {path} ({path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
