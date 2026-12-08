# 交付报告：停炉后隔热板夹层升温 Flask 试算页

日期：2026-12-08 ｜ 工作区：`/workspace` ｜ 分支：`main`（初始提交 `98315c4`，本次交付为新增未提交文件）

## 一、交付了什么

一个可直接用 Docker Compose 启动的 Flask 试算网页，后端求解器为无第三方依赖的
C++17 程序，前端为零外部 CDN 的原生 JS + Canvas 图表。

| 需求 | 落点 |
| --- | --- |
| Flask 试算页，可改热面分段恒温方案 | `app/templates/index.html` 方案表（增/删/改温度、时长、说明），`app/static/app.js` 采集与渲染 |
| 可改夹层限温 | `#interlayer-limit`，随请求下发 `interlayer_limit` |
| 每档步数上限 | `#cap16` / `#cap32`，对应两档 `tiers[*].max_steps`（全程总步数预算） |
| C++ 一维瞬态导热 | `solver/src/heat.cpp`（显式 FTCS + 界面有限体积），CLI `solver/src/main.cpp` |
| 双层板预置材料 | `app/defaults.py` 材料库 + 3 种双层组合；C++ 只接收预置物性 |
| 初温、冷面温度取室温 | 全场初温 `T0=room_temp`；冷面节点 Dirichlet=`T0`；默认 25 °C |
| 层间温度连续、热流守恒 | 两层共用界面节点（温度连续）；界面控制体为两侧半格，能量平衡式离散，测试断言闭合 |
| 换温时刻落在时间步边界 | 每段按稳定目标步长切成**整数步**，`Δt_s=D_s/n_s`；`dt·n=D` 与段末时刻均有断言 |
| 两档网格每层 16 / 32 格 | 固定两档；双层节点数 2N+1 = 33 / 65 |
| 各显示步数与算到时刻 | 档位卡片 + 分段明细表（计划/实走步数、Δt、段末时刻） |
| 耗尽步数未到末段结束标未完成 | `completed=false, stop_reason="step_cap"`，卡片黄色「未完成 · 步数耗尽」 |
| 两档都算完才对照峰温/首次越限；未越限也标明 | C++ 聚合 `comparison.both_completed`；前端对照表格 + 逐档「越限/未越限」pill；未完成时只出提示不生成对照表 |
| 停炉短脉冲样例 | 默认样例 `samples/pulse_config.json`（650→380→120→25 °C 四段，共 7800 s），首页自动运行 |
| 单层正弦初温样例 + 同终点解析误差、细档下降 | `samples/sine_config.json`；解析解 `T0+A sin(πx/L)e^{−απ²t/L²}`；页面 verdict 与误差表 |
| Docker Compose 启动 | `Dockerfile`（两阶段：g++ 编译 → python:3.12-slim + Flask）、`docker-compose.yml`（端口 8000、健康检查） |
| 交付前核对、网页自测、ASan | `scripts/verify.sh`、`scripts/web_selftest.py`（59 项）、`scripts/jsdom_smoke.js`（21 项 DOM 检查）、`scripts/asan_check.sh`（ASan/UBSan 107 项 + 4 样例） |

启动方式：

```bash
docker compose up --build      # 然后 http://localhost:8000
# 或本机：make -C solver release && pip install -r requirements.txt && python3 app/server.py
```

## 二、实现说明

### 2.1 物理模型

- 控制方程（每层内物性为常数）：`ρ_i c_{p,i} ∂T/∂t = k_i ∂²T/∂x²`，
  热扩散率 `α_i = k_i/(ρ_i c_{p,i})`。温度全程用 °C（线性方程，温差与 K 等价）。
- 热面 `x=0`：分段恒温 Dirichlet 边界，段内温度恒定，段间在方案给出的时刻切换。
- 冷面 `x=L`：恒为室温 `T0`。
- 初始场：复合板全场 `T0`；正弦验证样例为
  `T(x,0)=T0+A·sin(πx/L)`（两端恰为 `T0`，与边界一致）。
- 双层板默认组合：热面侧硅酸铝纤维板 80 mm
  （ρ=260 kg/m³, cₚ=1050 J/(kg·K), k=0.14 W/(m·K)，α≈5.13×10⁻⁷ m²/s），
  冷面侧岩棉板 120 mm（ρ=120, cₚ=900, k=0.050，α≈4.63×10⁻⁷）。
  另提供「微孔硅酸钙 60 + 硅酸铝 80」「耐火黏土砖 100 + 岩棉 100」两个预置组合。

### 2.2 离散与步边界对齐

- 节点式网格：第 i 层 N 格、`Δx_i=L_i/N`，层间共享一个节点；双层共 `2N+1` 节点。
- 层内节点显式 FTCS：
  `T_j^{n+1}=T_j^n + r_i(T_{j-1}−2T_j+T_{j+1})`，`r_i=α_iΔt/Δx_i²`。
- 界面节点用跨两侧半格的有限体积平衡（温度连续只有一个未知量）：
  `C_if dT_if/dt = (k₁/Δx₁)(T_{N−1}−T_if) + (k₂/Δx₂)(T_{N+1}−T_if)`，
  `C_if = ½(ρ₁cₚ,₁Δx₁ + ρ₂cₚ,₂Δx₂)`，显式更新。该式逐时间步离散守恒，
  求解器输出最后一步的左右入流与界面蓄热率，测试断言二者闭合（相对误差 <1e-8）。
- 稳定限取所有约束的最小值：层内 `Δx_i²/(2α_i)`（即 r≤1/2）与界面 `C_if/G_if`
  （`G_if=k₁/Δx₁+k₂/Δx₂`），再乘安全系数 0.9 得目标步长。
- **对齐算法**：每个恒温段 `D_s` 取
  `n_s=max(1, ceil(D_s/Δt_target − ε))`，实际 `Δt_s=D_s/n_s ≤ Δt_target`。
  于是每段恰好走整数步、段末时刻严格等于累计时长，换温必在步边界；各段 Δt 可略有
  差异（页面明细表逐段列出）。
- 步数上限为该档全程总预算：每步前检查 `steps_used ≥ max_steps`；预算耗尽即停，
  记录 `completed=false/step_cap` 与当前步边界时刻，已算时段的峰温/越限统计保留。
- 正弦样例在到达 `t_end` 后逐节点计算解析解误差：最大绝对误差、L2/RMS、相对振幅，
  并在顶层给出 16/32 档收敛判定（两指标都必须细档更小）。

### 2.3 软件结构

- `solver/src/minijson.hpp`：自带 JSON 解析/序列化（含 `\uXXXX` 代理对→UTF-8），
  无外部依赖；`heat.cpp` 负责配置校验、求解、聚合与 JSON 桥；`main.cpp` 支持
  `heat_solver [config.json] [out.json]`、`-` 读 stdin、`--selftest`。
- Flask 仅做参数校验（形状/档位/上限范围/段时长）与子进程封装
  （`app/solver_runner.py`，120 s 超时、JSON 信封解析、中文错误透传）。
- 前端无构建步骤、无 CDN：`app.js` 负责样例切换、表单采集与中文校验、结果渲染；
  `LineChart` 为零依赖 Canvas（HiDPI、坐标刻度、阈值线、换温竖线、材料色带、图例）。
  图表数据来自求解器返回的抽样历程（≤约 260 点 + 段边界 + 越限点）与全节点剖面。

## 三、实测结果（本机真实运行数据）

环境：Linux 6.8（容器沙箱）、g++ 12.2.0、Python 3.11.2 + Flask 3.1.3（用户目录安装）、
Node v22.23.4（仅 jsdom 测试用）。交付容器目标为 `python:3.12-slim` + 镜像内 g++。

### 3.1 构建与静态检查

- 干净重建 `make clean && make release`：`g++ -std=c++17 -Wall -Wextra -Wpedantic -O2`
  **0 warning / 0 error**，二进制 143 KB。
- `node --check app/static/app.js`、`py_compile` 三个 Python 文件均通过；
  `docker-compose.yml` 经 PyYAML 解析结构正确。

### 3.2 停炉短脉冲默认方案（两档均完成）

方案：650 °C×600 s → 380 °C×1200 s → 120 °C×2400 s → 25 °C×3600 s，终点 7800 s；
限温 100 °C；默认上限 2000 / 8000（实际需求远小于上限）。

| 指标 | 16 格/层档 | 32 格/层档 |
| --- | --- | --- |
| 总节点 | 33 | 65 |
| 最严稳定限 Δt_stab (s) | 24.375（热面侧层内控制） | 6.094 |
| 安全目标 Δt (s) | 21.938 | 5.484 |
| 各段步数 `[28,55,110,165]` / `[110,219,438,657]` | 总 **358 步** | 总 **1424 步** |
| 各段实际 Δt (s) | 21.4286；21.8182×3 | 5.4545；5.4795×3 |
| 算到时刻 | **7800.0 s（= 末段结束）** | **7800.0 s** |
| 夹层峰温 | **113.826 °C** @ 3763.6 s | **113.695 °C** @ 3783.6 s |
| 首次越过 100 °C | **2498.2 s** | **2495.9 s** |
| 是否越限 | 是 | 是 |

两档峰温差仅 **0.131 °C**，越限判定一致。物理图像符合题目场景：热面在
1800 s 已降到 120 °C，但夹层靠蓄热继续升温，峰温出现在约 3770 s（≈63 min，
处于 120 °C 恒温段末期），首次越限约在 2496–2498 s（≈41.6 min）；进入 25 °C
尾段后夹层才回落。网页对照表格与 Canvas 历程图均展示上述数据。

### 3.3 单层正弦初温解析验证（同一终点 1800 s，A=80 °C，L=0.10 m）

| 档位 | 步数 | Δt (s) | 最大绝对误差 (°C) | L2 误差 (°C) | 相对振幅 |
| --- | --- | --- | --- | --- | --- |
| 16 格/层 | 53 | 33.962 | **0.15874** | **0.10889** | 0.198% |
| 32 格/层 | 211 | 8.531 | **0.03979** | **0.02771** | 0.050% |

细档相对粗档：最大误差降到 **1/3.99（降低 74.9%）**，L2 降到 **1/3.93（降低 74.6%）**，
` sine_convergence.passed=true`；页面 verdict 与误差表直接显示该结论，
jsdom 冒烟断言页面文本含 `0.1587 → 0.0398` 与「细档误差下降」。

### 3.4 步数上限 / 未完成路径

- `samples/pulse_capped_config.json`（上限 40 / 120）：16 档恰走 **40 步**停于
  861.818 s（第 1 段 28 步 + 第 2 段 12 步），32 档恰走 **120 步**停于 654.795 s
  （第 1 段 110 步 + 第 2 段 10 步）；两档均 `step_cap`，`comparison.both_completed=false`，
  网页只显示「两档未全部算完，暂不对照」提示。
- `samples/sine_capped_config.json`（上限 5 / 20）：两档未到终点，不计算解析误差、
  收敛对照标记不可用。
- 测试还验证「上限恰好等于计划步数 → 完成」「少 1 步 → 未完成」。

### 3.5 判定与材料组合抽查（Flask 测试客户端 + HTTP 自测）

- 默认方案把限温改为 **200 °C**：两档峰温 ~114 °C 均 **未越限**，对照表逐档显示
  绿色「未越限」，`exceed_consistent=true`。
- 切换预置组合 `耐火黏土砖 100 + 岩棉 100`：358→**277 / 1102 步**，夹层峰温
  约 121.0/120.8 °C（限温 150 时不越限）。
- `微孔硅酸钙 60 + 硅酸铝 80`、限温 80：夹层峰温仅 67.8 °C，两档均未越限。
- 非法输入（上限 0、未知 case_type、负时长）均返回 HTTP 400 与中文错误；
  中文错误在响应体中为可读 UTF-8。

### 3.6 自动化核对（交付前实际执行）

- `bash scripts/verify.sh` 最终结果：
  - C++ 内置自检 `SELFTEST OK`；
  - **ASan+UBSan 测试套件 `107 checks, 0 failures`**
    （`-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1`，
    `detect_leaks=1/halt_on_error=1`），覆盖正弦收敛、对齐、界面平衡、截断、
    精确上限、JSON 转义往返；
  - `scripts/asan_check.sh` 用 **ASan 版 CLI** 对 4 个样例文件逐一运行，
    退出码 0、stderr 无 `ERROR: AddressSanitizer / runtime error / DEADLYSIGNAL`；
  - `scripts/run_web_selftest.sh` 启动真实 Flask 后跑 `scripts/web_selftest.py`：
    **59 checks, 0 failures**（页面控件、静态资源、health/defaults、三个样例、
    改方案、非法请求、数值基准）。
- 额外用 **jsdom 24** 真实加载 `/` 并执行 `app.js`（Canvas 用吸收型桩），
  `scripts/jsdom_smoke.js`：**21 项 UI 断言全部通过、0 个未捕获 JS 错误**，
  覆盖首屏自动试算、对照渲染、cap=10 截断交互、加段、正弦 tab 切换与 verdict。
  该冒烟还抓到并修复了一个真实浏览器缺陷：数字输入同时设置 `min` 与不相容 `step`
  （如时长 `min=1 step=10` 而默认 600、上限 `min=1 step=100` 而默认 2000）会使
  `form.requestSubmit()`/浏览器提交被约束校验拦截；已改为 `step="any"`（上限用
  `step="1"`）并在 JS 中严格校验整数上限。

## 四、复现实验的命令

```bash
cd /workspace
bash scripts/verify.sh                 # 全量：构建+自检+ASan+网页自测
bash scripts/asan_check.sh             # 仅 ASan/UBSan
bash scripts/run_web_selftest.sh      # 仅起 Flask + 59 项 HTTP 自测
# 可选前端 DOM 冒烟（需先在可写目录 npm i jsdom）：
#   NODE_PATH=<jsdom安装目录>/node_modules node scripts/jsdom_smoke.js
docker compose up --build              # 交付的标准启动方式（需本机有 Docker）
```

## 五、余项与诚实声明

1. **Docker Compose 未在本沙箱实际启动**：环境中没有 `docker`/`podman` 二进制、
   无 `/var/run/docker.sock`，当前用户 uid=1001 且无 sudo，无法安装/运行容器运行时。
   已交付完整 `Dockerfile` 与 `docker-compose.yml`（YAML 解析通过、路径与
   `HEAT_SOLVER_BIN` 一致、含健康检查），并在本机用等价路径完成全部验证
   （g++ 12 编译同一源码、Python 3.11 + Flask 3.1.3 运行同一 `app/server.py`、
   HTTP/API 与 jsdom 自测）。在有 Docker 的机器上 `docker compose up --build`
   即可复现网页；镜像内基础环境为 python:3.12-slim + apt g++（同为 GCC 12 系）。
2. **求解器是试算级模型**：物性为温度无关常数；热面为给定温度曲线（未建炉内对流/
   辐射耦合），冷面为固定室温（未建外表面对流）；层间为理想接触（共用节点、无接触
   热阻）；时间格式为一阶显式 Euler，步长受稳定性限制且各段 Δt 略有差异。
   16/32 两档主要用于演示网格对照与收敛趋势，不构成工程设计认证。
3. **前端未做真实浏览器截图/像素级视觉核对**（环境无 Chromium）；jsdom 执行了全部
   渲染/交互逻辑且 Canvas 绘图调用在桩上下文中无异常，但图表外观需在浏览器中目检。
4. **ASan 环境偶发噪音**：本沙箱在工具超时转后台/管道等特定调度下，ASan 二进制曾
   出现无堆栈、无 sanitizer 报告的 `DEADLYSIGNAL` 重复风暴（同一输入重跑即干净，
   release 二进制与进程内 ASan 测试套件始终通过）；`asan_check.sh` 对 CLI 样例
   带最多 3 次重试以区分这类环境抖动与真实缺陷。所有确定性 ASan 证据以
   `heat_test_asan` 的 107 项断言为准。
5. Flask 使用内置开发服务器（试算页足够）；若要长期部署，建议改用 gunicorn
   （`gunicorn -w 2 -b 0.0.0.0:8000 app.server:app`，需把 gunicorn 加入
   `requirements.txt` 与镜像 CMD）。
6. 本次按要求完成核对与自测，但**未执行 git commit**（用户未明确要求提交）；
   全部交付物位于工作区，`git status` 显示为新增未跟踪文件，可按需提交。
7. 可选增强（未做）：物性随温度变化、导出 CSV/PNG、第三档网格（64 格）、
   多材料层自由组合、并行化求解。
