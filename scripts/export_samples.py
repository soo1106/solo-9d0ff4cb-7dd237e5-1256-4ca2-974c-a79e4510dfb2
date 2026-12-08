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

from defaults import pulse_config, sine_config  # noqa: E402


def main() -> int:
    out_dir = ROOT / "samples"
    out_dir.mkdir(parents=True, exist_ok=True)
    files = {
        "pulse_config.json": pulse_config(),
        "sine_config.json": sine_config(),
        # A deliberately tight cap used to exercise the incomplete path.
        "pulse_capped_config.json": pulse_config(cap16=40, cap32=120),
        "sine_capped_config.json": sine_config(cap16=5, cap32=20),
    }
    for name, cfg in files.items():
        path = out_dir / name
        path.write_text(json.dumps(cfg, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"wrote {path} ({path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
