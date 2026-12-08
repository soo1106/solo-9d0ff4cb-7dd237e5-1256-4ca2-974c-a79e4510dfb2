"""Default trial configurations and the preset material library.

The numbers here are the canonical samples exercised by the C++ self tests
and the ASan harness (see solver/tests/test_solver.cpp and samples/*.json).
"""
from __future__ import annotations

# Room temperature in degC: used both as the uniform initial field and as the
# cold-face Dirichlet boundary (and as the sine-case boundary temperature).
ROOM_TEMP = 25.0

# Preset materials for the double-layer insulation board. Properties are
# temperature-independent trial values (rho kg/m^3, cp J/(kg K), k W/(m K),
# thickness m). They are fixed presets by design of the trial page.
MATERIAL_LIBRARY: dict[str, dict] = {
    "ceramic_fiber": {
        "id": "ceramic_fiber",
        "name": "硅酸铝纤维板",
        "thickness": 0.08,
        "rho": 260.0,
        "cp": 1050.0,
        "k": 0.14,
        "description": "热面侧常用耐火隔热材料，α≈5.1e-7 m²/s",
    },
    "rock_wool": {
        "id": "rock_wool",
        "name": "岩棉保温板",
        "thickness": 0.12,
        "rho": 120.0,
        "cp": 900.0,
        "k": 0.050,
        "description": "冷面侧保温层，α≈4.6e-7 m²/s",
    },
    "calcium_silicate": {
        "id": "calcium_silicate",
        "name": "微孔硅酸钙板",
        "thickness": 0.06,
        "rho": 250.0,
        "cp": 1100.0,
        "k": 0.065,
        "description": "硬质微孔隔热板，α≈2.4e-7 m²/s",
    },
    "fireclay": {
        "id": "fireclay",
        "name": "耐火黏土砖",
        "thickness": 0.10,
        "rho": 1900.0,
        "cp": 850.0,
        "k": 1.00,
        "description": "热面侧耐火砖（高蓄热、高导热对照）",
    },
}

# Selectable two-layer stacks (hot-side layer first, cold-side layer second).
MATERIAL_PAIRS: dict[str, dict] = {
    "fiber_rock": {
        "id": "fiber_rock",
        "label": "硅酸铝纤维 80 mm + 岩棉 120 mm（默认双层板）",
        "layers": ["ceramic_fiber", "rock_wool"],
    },
    "calsi_fiber": {
        "id": "calsi_fiber",
        "label": "微孔硅酸钙 60 mm + 硅酸铝纤维 80 mm",
        "layers": ["calcium_silicate", "ceramic_fiber"],
    },
    "brick_rock": {
        "id": "brick_rock",
        "label": "耐火黏土砖 100 mm + 岩棉 100 mm",
        "layers": ["fireclay", "rock_wool"],
    },
}

# Two fixed space-time tiers: N cells per layer.
TIER_DEFS = [
    {"id": "tier16", "cells_per_layer": 16, "label": "16 格/层（粗档）"},
    {"id": "tier32", "cells_per_layer": 32, "label": "32 格/层（细档）"},
]

CFL_SAFETY = 0.9
HISTORY_TARGET = 260


def _tiers(cap16: int, cap32: int) -> list[dict]:
    return [
        {"id": "tier16", "cells_per_layer": 16, "max_steps": int(cap16)},
        {"id": "tier32", "cells_per_layer": 32, "max_steps": int(cap32)},
    ]


def pulse_config(cap16: int = 2000, cap32: int = 8000,
                 pair_id: str = "fiber_rock",
                 limit: float = 100.0,
                 room: float = ROOM_TEMP) -> dict:
    """停炉短脉冲：热面四段恒温方案（总时长 7800 s ≈ 2 h 10 min）。

    650 °C/10 min 残余高温短脉冲 → 380 °C/20 min → 120 °C/40 min
    → 25 °C/60 min 回到室温维持。默认参数下两档夹层峰温约 113.7~113.8 °C，
    均越过 100 °C 限温，首次越限约在 2496 s（细档）。
    """
    pair = MATERIAL_PAIRS[pair_id]
    materials = [dict(MATERIAL_LIBRARY[mid]) for mid in pair["layers"]]
    # Strip UI-only metadata? Keep it; the C++ parser ignores unknown keys.
    return {
        "case_type": "composite",
        "room_temp": room,
        "interlayer_limit": limit,
        "materials": materials,
        "schedule": [
            {"temp": 650.0, "duration": 600.0, "label": "停炉残余高温脉冲"},
            {"temp": 380.0, "duration": 1200.0, "label": "高温回落段"},
            {"temp": 120.0, "duration": 2400.0, "label": "缓慢降温段"},
            {"temp": 25.0, "duration": 3600.0, "label": "回到室温维持"},
        ],
        "tiers": _tiers(cap16, cap32),
        "cfl_safety": CFL_SAFETY,
        "history_target": HISTORY_TARGET,
        "material_pair": pair_id,
    }


def sine_config(cap16: int = 2000, cap32: int = 8000,
                amplitude: float = 80.0, end_time: float = 1800.0,
                room: float = ROOM_TEMP) -> dict:
    """单层正弦初温验证：T(x,0)=T0+A sin(pi x/L)，两端恒为 T0。

    解析解 T=T0+A sin(pi x/L) exp(-alpha pi^2 t/L^2)。
    默认终点 1800 s、L=0.10 m：16 格档最大误差约 0.159 °C，
    32 格档约 0.040 °C（细档约降到 1/4）。
    """
    mat = dict(MATERIAL_LIBRARY["ceramic_fiber"])
    mat["thickness"] = 0.10
    mat["name"] = "硅酸铝纤维板（单层正弦验证板 L=100 mm）"
    return {
        "case_type": "sine",
        "room_temp": room,
        "interlayer_limit": 100.0,
        "materials": [mat],
        "sine_amplitude": amplitude,
        "sine_end_time": end_time,
        "tiers": _tiers(cap16, cap32),
        "cfl_safety": CFL_SAFETY,
        "history_target": HISTORY_TARGET,
    }


# ---------------------------------------------------------------------------
# Inverse case: two missing constant hot-face stages recovered from readings.
# ---------------------------------------------------------------------------

# Hot-face stage temperatures are searched inside this fixed box, degC.
INVERSE_TEMP_MIN = 25.0
INVERSE_TEMP_MAX = 800.0
# Fixed post-shutdown observation window, seconds.
INVERSE_HORIZON = 7800.0
# Hard limits shared by the page, Flask validation and the C++ solver.
INVERSE_MAX_READINGS = 512


def _default_board() -> list[dict]:
    pair = MATERIAL_PAIRS["fiber_rock"]
    return [dict(MATERIAL_LIBRARY[mid]) for mid in pair["layers"]]


def inverse_config(
    cap16: int = 2000,
    cap32: int = 8000,
    d1: float = 600.0,
    d2: float = 1200.0,
    readings: list[dict] | None = None,
    room: float = ROOM_TEMP,
) -> dict:
    """停炉记录缺失两段热面恒温：由夹层读数反求热面峰温区间。

    热面先在 T1 恒温 d1 秒、再在 T2 恒温 d2 秒，随后回到室温直至 7800 s；
    初温与冷面均取室温，沿用默认双层板。求解器对每档做两次单位热面脉冲的
    线性叠加（u_if = g1·x1 + g2·x2），把每条读数切成 (x1,x2) 平面上的
    带状约束，裁剪 25..800 ℃ 方框得可行多边形，峰温 max(T1,T2) 的上下界
    在多边形顶点取得。读数不相容或步数耗尽时区间留空。
    """
    if readings is None:
        readings = [
            {"time": 1800.0, "temp": 73.02, "tol": 0.30},
            {"time": 3600.0, "temp": 104.87, "tol": 0.30},
        ]
    return {
        "case_type": "inverse",
        "room_temp": room,
        "materials": _default_board(),
        "material_pair": "fiber_rock",
        "inverse": {
            "stage1_duration": float(d1),
            "stage2_duration": float(d2),
            "temp_min": INVERSE_TEMP_MIN,
            "temp_max": INVERSE_TEMP_MAX,
            "horizon": INVERSE_HORIZON,
            "readings": [dict(r) for r in readings],
        },
        "tiers": _tiers(cap16, cap32),
        "cfl_safety": CFL_SAFETY,
        "history_target": HISTORY_TARGET,
    }


def inverse_stress_config() -> dict:
    """压力/一致性样例：0..7800 s 均布 512 条 25 ±0.30 ℃ 读数。

    全部读数都在室温附近，可行域把两段热面温度压到室温附近；用于 20 次
    连跑一致性与峰值 RSS（≤16 MiB）核对。
    """
    readings = [
        {"time": i * INVERSE_HORIZON / (INVERSE_MAX_READINGS - 1),
         "temp": INVERSE_TEMP_MIN, "tol": 0.30}
        for i in range(INVERSE_MAX_READINGS)
    ]
    return inverse_config(readings=readings)


def default_payload() -> dict:
    """Payload for GET /api/defaults (form bootstrap + sample catalog)."""
    return {
        "room_temp": ROOM_TEMP,
        "material_library": MATERIAL_LIBRARY,
        "material_pairs": MATERIAL_PAIRS,
        "tier_defs": TIER_DEFS,
        "samples": {
            "pulse": pulse_config(),
            "sine": sine_config(),
            "inverse": inverse_config(),
            "inverse_stress": inverse_stress_config(),
        },
        "default_sample": "inverse",
        "inverse_limits": {
            "temp_min": INVERSE_TEMP_MIN,
            "temp_max": INVERSE_TEMP_MAX,
            "horizon": INVERSE_HORIZON,
            "max_readings": INVERSE_MAX_READINGS,
            "max_total_duration": INVERSE_HORIZON,
        },
        "notes": {
            "alignment": "每个恒温段按稳定时间步长细分为整数步，换温时刻严格落在时间步边界。",
            "grid": "两档分别为每层 16 格（总节点 2N+1）与每层 32 格。",
            "cap": "步数上限为该档全程总步数预算；耗尽且仍有读数未算到时，该档峰温区间留空。",
            "inverse": "热面两段恒温 25..800 ℃；读数时刻限 0..7800 s，数量 1..512 条；峰温区间在可行多边形顶点取得。",
        },
    }
