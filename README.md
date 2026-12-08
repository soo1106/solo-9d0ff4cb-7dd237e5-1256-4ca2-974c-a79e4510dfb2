# 停炉隔热板热面峰温反求 · 一维瞬态导热试算页

停炉记录缺失了两段热面温度。本项目让检修员在网页上填入两段恒温时长与
1～512 条夹层温度读数，由 **C++17** 一维瞬态导热求解器反求同时满足全部
读数的热面峰温（两段温度的较大者）上下界，并保留正问题试算与解析解验证。

- 热面两段各恒温 **25～800 ℃**，时长合计至多 **7800 s**；之后热面回到室温，
  观测窗口固定为停炉后 **0～7800 s**；
- 夹层读数逐条注明 **时刻（0～7800 s）、温度、允许误差（±tol）**，数量 1～512 条；
- 沿用默认双层板（硅酸铝纤维 80 mm + 岩棉 120 mm），**初温与冷面均取室温**；
- 利用导热方程的线性，每档做两次「单位热面脉冲」正算，把每条读数变成
  (T₁,T₂) 平面上的带状约束，裁剪 25～800 ℃ 方框得凸可行多边形，
  **热面峰温 max(T₁,T₂) 的上下界在多边形顶点取得**；
- **读数互不相容**或**步数耗尽仍有读数未算到**时，分别给出中文提示并把
  峰温区间留空；
- 固定粗细两档网格：每层 16 格（33 节点）与每层 32 格（65 节点），网页
  对照两档峰温区间；
- 另附「停炉短脉冲」正问题（夹层历程/越限/剖面）与「单层正弦初温」解析解
  误差验证两个样例。

## 反求原理

控制方程 ρᵢcₚ,ᵢ ∂T/∂t = kᵢ ∂²T/∂x² 在常物性、Dirichlet 边界下是线性的。
令过余温度 x = T − T₀，则任意热面方案的夹层响应可线性叠加：

```
u_if(t) = g1(t)·x1 + g2(t)·x2,   x1 = T1 − T0, x2 = T2 − T0
```

- `g1(t)`：仅第 1 段热面加单位过余温度时的夹层响应（一次 FTCS 正算）；
- `g2(t)`：仅第 2 段加热时的响应（再一次正算）。

每条读数 `T(t) ∈ [temp−tol, temp+tol]` 成为一条带状半平面约束
`low ≤ g1·x1 + g2·x2 ≤ high`。从 25～800 ℃ 方框出发，用
Sutherland–Hodgman 半平面裁剪求所有约束的交集（凸多边形）。线性规划极值在
顶点取得，故峰温 `max(T1,T2)` 的上下界只需遍历多边形顶点。

## 快速启动（Docker Compose，推荐）

```bash
docker compose up --build
# 浏览器打开 http://localhost:8000
```

镜像两阶段构建：先在 `python:3.12-slim` + g++ 中编译 `solver/`，再装 Flask
并拷贝 `app/` 与求解器二进制；容器内 `HEAT_SOLVER_BIN` 指向该二进制，
端口 8000，带 `/api/health` 健康检查。宿主机端口可用
`HOST_PORT=18000 docker compose up --build` 改写。

## 本机直接运行（无 Docker 时）

```bash
make -C solver release                       # 编译 C++ 求解器（g++ / make）
python3 -m pip install -r requirements.txt   # Flask 3.1.3
python3 app/server.py                         # http://127.0.0.1:8000
```

求解器路径默认 `<仓库>/solver/build/heat_solver`，也可用环境变量
`HEAT_SOLVER_BIN` 指定。

## 目录结构

```
app/
  server.py          Flask 路由：/、/api/defaults、/api/solve、/api/health
  defaults.py        材料库、双层组合、反求/正问题/正弦样例（单一事实源）
  solver_runner.py   子进程调用 C++ 求解器（JSON over stdin/stdout）
  templates/index.html  三标签试算页（反求 / 短脉冲 / 正弦）
  static/app.js      表单、API、可行多边形 Canvas 图、区间对照
  static/styles.css
solver/
  src/heat.hpp       配置/结果结构（含 Reading/InverseConfig/InverseTier）
  src/heat.cpp       FTCS + 界面有限体积 + 线性叠加反求 + 半平面裁剪 + JSON 桥
  src/minijson.hpp   无依赖 JSON 解析/序列化
  src/main.cpp       CLI：heat_solver [config.json] [out.json] | --selftest
  tests/test_solver.cpp  ASan/UBSan 断言测试
  Makefile           release / asan / test / clean
samples/             导出的样例请求 JSON（含 4 个 inverse 样例）
scripts/
  export_samples.py  由 app/defaults.py 重新生成 samples/*.json
  asan_check.sh      ASan+UBSan 测试与全部样例 CLI 核对
  stress_20x.sh      压力样例 20 次连跑一致性 + 峰值 RSS（≤16 MiB）
  web_selftest.py    对运行中的网页做 HTTP/API 自测
  run_web_selftest.sh  启动 Flask 并运行 web_selftest.py
  jsdom_smoke.js     可选：jsdom 真实执行前端的 UI 冒烟
  verify.sh          一键全量核对
DELIVERY.md          实现说明、实测结果与余项（交付报告）
```

## HTTP API

### `GET /api/defaults`

返回室温、材料库/组合、两档定义、反求约束（7800 s、512 条、25～800 ℃）
与全部样例配置；默认落地样例为 `inverse`。

### `POST /api/solve`

反求请求体（即 `samples/inverse_config.json`）：

```json
{
  "case_type": "inverse",
  "room_temp": 25.0,
  "materials": [
    {"name": "硅酸铝纤维板", "thickness": 0.08, "rho": 260, "cp": 1050, "k": 0.14},
    {"name": "岩棉保温板",   "thickness": 0.12, "rho": 120, "cp": 900,  "k": 0.05}
  ],
  "inverse": {
    "stage1_duration": 600.0,
    "stage2_duration": 1200.0,
    "temp_min": 25.0,
    "temp_max": 800.0,
    "horizon": 7800.0,
    "readings": [
      {"time": 1800.0, "temp": 73.02,  "tol": 0.30},
      {"time": 3600.0, "temp": 104.87, "tol": 0.30}
    ]
  },
  "tiers": [
    {"id": "tier16", "cells_per_layer": 16, "max_steps": 2000},
    {"id": "tier32", "cells_per_layer": 32, "max_steps": 8000}
  ],
  "cfl_safety": 0.9
}
```

响应 `{"ok": true, "inverse_tiers": [...]}`，每档含：

- `status`：`ok` / `infeasible`（读数不相容）/ `step_cap`（步数耗尽）；
- `feasible`、`step_capped`、中文 `message`；
- `peak_lower` / `peak_upper`：热面峰温上下界（°C），留空时为 JSON `null`；
- `t1_lower..t2_upper`：两段各自的温度范围；
- `polygon`：(T₁,T₂) 平面上的可行多边形顶点（供网页绘图）；
- `steps_per_run`、`time_reached`、`dt_target`、`elapsed_ms`。

正问题 `case_type="composite"` 与正弦 `case_type="sine"` 的接口保持不变。
校验失败统一返回 HTTP 400 与中文错误。

### C++ CLI

```bash
solver/build/heat_solver --selftest                  # 内置数值自检
solver/build/heat_solver samples/inverse_config.json # 结果 JSON 打到 stdout
solver/build/heat_solver - < config.json             # 从 stdin 读
```

## 标准样例与参考结果

600、1200 s 两段，读数为 1800 s `73.02±0.30 ℃` 与 3600 s `104.87±0.30 ℃`：

| 档位 | 热面峰温区间 (°C) | 对参考区间两端误差 (°C) |
| --- | --- | --- |
| 16 格/层（粗档） | 639.58 ~ 656.61 | 1.645 / 2.013 |
| 32 格/层（细档） | 640.84 ~ 658.13 | **0.394 / 0.491** |

参考区间 **641.23 ~ 658.62 ℃** 是网格加密（N→∞）的收敛值；细档两端误差
均小于粗档且都不超过 1 ℃。

## 验证

```bash
bash scripts/verify.sh          # 自检 + ASan/UBSan + 网页自测 + 20 次压力/RSS
make -C solver test             # ASan+UBSan 断言套件
bash scripts/stress_20x.sh      # 512 读数压力样例 20 次连跑 + 峰值 RSS
```

实测数据与结论见 [DELIVERY.md](DELIVERY.md)。
