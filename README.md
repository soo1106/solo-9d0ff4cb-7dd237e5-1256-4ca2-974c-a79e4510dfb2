# 停炉后隔热板夹层升温 · 一维瞬态导热 Flask 试算页

停炉后隔热板夹层可能因蓄热继续升温。本项目提供一个可交互的试算网页：

- 热面 **分段恒温方案** 可在表格中增删改（温度 / 时长 / 说明）；
- 可改 **夹层限温** 与两档网格各自的 **步数上限**；
- 核心求解器为 **C++17**，一维瞬态导热显式 FTCS，双层板使用预置材料；
- 初温场与冷面温度均取室温；层间 **温度连续（共用节点）+ 有限体积热流守恒**；
- 每个恒温段按稳定步长细分为整数步，**换温时刻严格落在时间步边界**；
- 固定两档时空网格：**每层 16 格**（双层 33 节点）与 **每层 32 格**（65 节点），
  各显示实际步数与算到的时刻；步数耗尽仍未到末段结束即标 **未完成**；
- 两档都算完才对照 **夹层峰温 / 首次越限时刻**，未越限的档位同样标明；
- 内置两个样例：**停炉短脉冲（双层板）** 与 **单层正弦初温解析解验证**
  （后者列出两档在同一终点对解析解的误差，细档误差须下降）。

## 快速启动（Docker Compose，推荐）

```bash
docker compose up --build
# 浏览器打开 http://localhost:8000
```

- 镜像两阶段构建：先在 `python:3.12-slim` + g++ 中编译 `solver/`，再装 Flask 并拷贝
  `app/` 与求解器二进制；
- 容器内 `HEAT_SOLVER_BIN=/app/solver/build/heat_solver`，端口 `8000`，带
  `/api/health` 健康检查；
- 宿主机端口可用 `HOST_PORT=18000 docker compose up --build` 改写。

## 本机直接运行（无 Docker 时）

```bash
# 1) 编译 C++ 求解器（需要 g++ / make）
make -C solver release

# 2) 安装 Flask（Python 3.11+）
python3 -m pip install -r requirements.txt   # 或：python3 -m pip install --user Flask==3.1.3

# 3) 启动网页
python3 app/server.py                         # http://127.0.0.1:8000
```

求解器路径默认 `<仓库>/solver/build/heat_solver`，也可用环境变量
`HEAT_SOLVER_BIN` 指定。

## 目录结构

```
Dockerfile / docker-compose.yml / requirements.txt   容器化与依赖
app/
  server.py          Flask 路由：/、/api/defaults、/api/solve、/api/health
  defaults.py        预置材料库、材料组合、两个样例的默认配置（单一事实源）
  solver_runner.py   子进程调用 C++ 求解器（JSON over stdin/stdout）
  templates/index.html  试算页结构
  static/app.js      表单、API、结果渲染、零依赖 Canvas 图表
  static/styles.css
solver/
  src/heat.hpp       配置/结果结构与求解入口
  src/heat.cpp       FTCS + 界面有限体积 + 步边界对齐 + 正弦解析验证 + JSON 桥
  src/minijson.hpp   无依赖 JSON 解析/序列化（支持 \u 与 UTF-8）
  src/main.cpp       CLI：heat_solver [config.json] [out.json] | --selftest
  tests/test_solver.cpp  ASan/UBSan 断言测试（107 项）
  Makefile           release / asan / test / run-samples / clean
samples/             导出的样例请求 JSON（pulse / sine / 两个截断档）
scripts/
  export_samples.py  由 app/defaults.py 重新生成 samples/*.json
  asan_check.sh      ASan+UBSan 测试与样例核对
  web_selftest.py    对运行中的网页做 59 项 HTTP/API 自测
  run_web_selftest.sh 启动 Flask 并运行 web_selftest.py
  jsdom_smoke.js     可选：jsdom 真实执行前端的 24 项 UI 冒烟
  verify.sh          一键全量核对（上述三项）
DELIVERY.md          实现说明、实测结果与余项（交付报告）
```

## HTTP API

### `GET /api/defaults`
返回室温、预置材料库、材料组合、两档定义与两个完整样例配置。

### `POST /api/solve`
请求体即求解配置，例如 `samples/pulse_config.json`：

```json
{
  "case_type": "composite",
  "room_temp": 25.0,
  "interlayer_limit": 100.0,
  "materials": [
    {"name": "硅酸铝纤维板", "thickness": 0.08, "rho": 260, "cp": 1050, "k": 0.14},
    {"name": "岩棉保温板",   "thickness": 0.12, "rho": 120, "cp": 900,  "k": 0.05}
  ],
  "schedule": [
    {"temp": 650, "duration": 600},
    {"temp": 380, "duration": 1200},
    {"temp": 120, "duration": 2400},
    {"temp": 25,  "duration": 3600}
  ],
  "tiers": [
    {"id": "tier16", "cells_per_layer": 16, "max_steps": 2000},
    {"id": "tier32", "cells_per_layer": 32, "max_steps": 8000}
  ],
  "cfl_safety": 0.9,
  "history_target": 260
}
```

响应为 `{"ok": true, "tiers": [...], "comparison": {...}, "sine_convergence": {...}}`；
每个档位含步数、计划步数、算到时刻、逐段 Δt/步数/段末时刻、夹层峰温/首次越限、
历史曲线、末态剖面（正弦另含解析剖面与误差）。校验失败返回 HTTP 400 与中文错误。

正弦样例把 `case_type` 改为 `"sine"`、`materials` 只给一层（L=0.10 m），
并使用 `sine_amplitude=80`、`sine_end_time=1800`；初值
`T(x,0)=T₀+A·sin(πx/L)`，两端恒为 T₀，解析解
`T=T₀+A·sin(πx/L)·exp(−απ²t/L²)`。

### C++ CLI

```bash
solver/build/heat_solver --selftest                 # 内置数值自检
solver/build/heat_solver samples/pulse_config.json   # 结果 JSON 打到 stdout
solver/build/heat_solver - < config.json            # 从 stdin 读
```

## 验证

```bash
bash scripts/verify.sh          # release 自检 + ASan/UBSan + 网页 59 项自测
```

- `make -C solver test`：ASan+UBSan 编译并运行 107 项断言（解析收敛、步边界对齐、
  界面守恒、步数上限、JSON 往返等）；
- `bash scripts/asan_check.sh`：ASan 版 CLI 对 4 个样例逐一核对；
- `bash scripts/run_web_selftest.sh`：启动 Flask 并执行 `scripts/web_selftest.py`。

实测数据与结论见 [DELIVERY.md](DELIVERY.md)。
