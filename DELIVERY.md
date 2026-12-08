# 交付报告：停炉缺失两段热面温度的峰温区间反求

日期：2026-12-08 ｜ 工作区：`/workspace` ｜ 分支：`main`（在初始平台归档上改造，文件仍为未提交状态）

## 一、交付了什么

把原「停炉短脉冲正问题试算页」扩展为**热面峰温反求**为主、正问题与解析
验证为辅的三标签网页。后端求解器仍是零第三方依赖的 C++17 程序，前端为
零 CDN 的原生 JS + Canvas，沿用 Docker Compose 启动。

| 需求 | 落点 |
| --- | --- |
| 检修员填两段时长（合计 ≤ 7800 s） | `index.html` `#inv-d1/#inv-d2`，`app.js` 实时合计与尾段时长；Flask 与 C++ 双重校验 |
| 1～512 条夹层读数（时刻 0～7800 s、温度、允许误差） | `#reading-rows` 可增删表格；`InverseConfig.readings`，上限 512 两端强校验 |
| 沿用默认双层板，初温/冷面取室温 | 反求固定 `fiber_rock`（硅酸铝纤维 80 mm + 岩棉 120 mm）；全场初温 T₀、冷面 Dirichlet=T₀ |
| 热面两段各恒温 25～800 ℃，之后回室温 | 三段方案 T₁×d₁ → T₂×d₂ → T₀×(7800−d₁−d₂)；搜索方框 25～800 ℃ |
| C++ 求同时满足全部读数的热面峰温上下界 | `heat.cpp` 线性叠加系数正算 + Sutherland–Hodgman 半平面裁剪，`runInverseTier` |
| 读数不相容 → 提示并留空区间 | `status="infeasible"`，峰温字段 JSON `null`，中文 `message` |
| 耗尽步数仍有读数未算到 → 提示并留空 | `status="step_cap"`，按读数时刻与算到时刻比较，中文 `message` |
| 600/1200 s 样例（1800 s 73.02±0.30、3600 s 104.87±0.30） | `samples/inverse_config.json`，首页默认自动运行 |
| 网页粗细两档对照，细档对 641.23～658.62 两端误差更小且 ≤1 ℃ | 对照表 + 参考区间误差横幅；实测细档误差 0.394/0.491 ℃，粗档 1.645/2.013 ℃ |
| Release 按样例时长、512 条均布 25±0.30 读数连跑 20 次一致、峰值 RSS ≤16 MiB | `scripts/stress_20x.sh`：20 次规范化哈希全同，峰值 RSS ≈ 4.9 MiB |
| Docker Compose | `Dockerfile`/`docker-compose.yml` 不变（仅依赖 solver 源码与 app/） |
| 核对改动、网页自测、ASan | `verify.sh` 四段全过；网页 75 项、jsdom 30 项、ASan 77 项断言 + 8 样例 CLI |

启动方式不变：

```bash
docker compose up --build      # http://localhost:8000
# 本机：make -C solver release && pip install -r requirements.txt && python3 app/server.py
```

## 二、实现说明

### 2.1 物理模型与正算内核

- 控制方程（每层常物性）：`ρᵢcₚ ∂T/∂t = kᵢ ∂²T/∂x²`，热扩散率 α=k/(ρcₚ)。
- 热面 x=0 为分段恒温 Dirichlet；冷面 x=L 恒为室温 T₀；全场初温 T₀=25 ℃。
- 默认双层板：热面侧硅酸铝纤维板 80 mm（ρ=260, cₚ=1050, k=0.14），
  冷面侧岩棉板 120 mm（ρ=120, cₚ=900, k=0.050）。
- 层间共用一个节点（温度连续），界面控制体取两侧半格做有限体积能量平衡
  （热流守恒），与正问题同一套离散。
- 显式 FTCS，稳定限取层内 `Δx²/(2α)`（r≤1/2）与界面 `C/G` 的最小值乘
  安全系数 0.9；每个恒温段切成整数步，`Δt_s=D_s/n_s`，换温严格落在步边界。
- 两档网格：每层 16 格（双层 33 节点）与每层 32 格（65 节点）。

### 2.2 反问题的线性化（关键思路）

常物性 + Dirichlet 边界使方程线性。令过余温度 `x = T − T₀`，把热面方案
写成两个「单位脉冲」的线性组合：

```
u_if(t) = g1(t)·x1 + g2(t)·x2,   x1 = T1−T0, x2 = T2−T0
```

- `g1(t)`：只在第 1 段把热面过余温度置 1、其余段置 0 的夹层响应；
- `g2(t)`：只在第 2 段置 1 的响应。

每档用**两次独立的 FTCS 正算**得到 g1、g2（步长计划与真实方案完全一致，
保证离散层面严格线性）。读数时刻不在步边界上时，对步网格响应做**线性
插值**取系数。每条读数 `T∈[temp−tol, temp+tol]` 因而成为 (x₁,x₂) 平面上的
一条带状约束 `low ≤ g1·x1 + g2·x2 ≤ high`（两个半平面）。

### 2.3 可行多边形与峰温极值

- 初始可行域为 25～800 ℃ 方框（过余坐标 0～775 的矩形）。
- 依次用每条读数的两个半平面做 Sutherland–Hodgman 裁剪；多边形一旦为空即
  判定**读数不相容**，立即停止并留空区间。
- 凸多边形上线性函数的极值在顶点取得。遍历顶点求：
  - 各段温度范围 `min/max(x₁)`、`min/max(x₂)`；
  - 热面峰温 `max(T₁,T₂)` 的下界 `min_v max(x₁,x₂)` 与上界
    `max_v max(x₁,x₂)`，再加回室温换算成 ℃。
- 顶点坐标同时以实际 ℃ 输出到 `polygon` 字段，供前端绘制可行域。

### 2.4 两种「留空」路径

- **不相容（infeasible）**：裁剪后多边形为空。`feasible=false`、
  `peak_*=null`、`polygon=[]`，附中文说明。
- **步数耗尽（step_cap）**：系数正算受该档 `max_steps` 预算限制提前停止；
  若存在读数时刻 > 实际算到时刻，则该档无法对全部读数施加约束，
  `step_capped=true`、区间留空并说明是哪条读数未算到。预算足够时正常求区间。

### 2.5 软件结构

- `solver/src/heat.hpp`：新增 `Reading`、`InverseConfig`、`Point2`、
  `InverseTier`，`SolveConfig` 增 `inverse` 字段、`SolveResult` 增
  `inverse_tiers/inverse_input`；`case_type` 增 `"inverse"`。
- `solver/src/heat.cpp`：新增 `coefficientRun`（单位脉冲正算，复用 FTCS 与
  界面有限体积）、`interpResponse`（线性插值）、`clipHalfPlane`（半平面
  裁剪）、`runInverseTier`（组装+裁剪+极值）；`solve()` 增 inverse 校验与
  分支；JSON 桥支持反求输入/输出（留空序列化为 `null`）。
- `app/defaults.py`：`inverse_config()`、`inverse_stress_config()` 与
  `inverse_limits` 单一事实源；默认落地样例改为 inverse。
- `app/server.py`：inverse 请求形状/范围中文校验（时长、读数条数、时刻、
  误差、温度框），其余透传 C++。
- 前端：第三个标签页 + 读数表 + 时长合计；新增可行多边形 Canvas 图（搜索
  方框、两档多边形、T₁=T₂ 对角线）与峰温区间/参考误差对照表；正问题与
  正弦标签的渲染逻辑保留。
- 样例：新增 `inverse_config / inverse_stress_config /
  inverse_infeasible_config / inverse_capped_config` 四个 JSON。

## 三、实测结果（本机真实运行数据）

环境：Linux 6.8、g++ 12.2.0（`-std=c++17 -Wall -Wextra -Wpedantic -O2`，
干净重建 **0 warning**）、Python 3.11.2 + Flask 3.1.3（用户目录安装）、
Node v22.23.4 + jsdom 24（仅前端冒烟用）。Release 二进制 182 KB。

### 3.1 标准反求样例（600/1200 s，两条读数）

| 档位 | 每次系数正算步数 | 峰温区间 (°C) | T₁ 范围 (°C) | T₂ 范围 (°C) | 对参考两端误差 (°C) |
| --- | --- | --- | --- | --- | --- |
| 16 格/层（粗） | 357 | **639.58 ~ 656.61** | 639.58 ~ 656.61 | 373.04 ~ 385.37 | 1.645 / 2.013 |
| 32 格/层（细） | 1424 | **640.84 ~ 658.13** | 640.84 ~ 658.13 | 373.56 ~ 386.05 | **0.394 / 0.491** |

- 参考区间 **641.23 ~ 658.62 ℃** 对应网格加密 N→∞ 的收敛值（独立原型用
  N=16/32/64/128 验证：区间随 N 单调趋于 641.22/658.59）。本页固定 16/32
  两档，**细档两端误差均小于粗档，且都不超过 1 ℃**，满足判定要求。
- 本样例 T₁（约 640～658 ℃）恒高于 T₂（约 374～386 ℃），峰温由第 1 段
  决定；求解器同时给出两段各自范围，网页与 JSON 均可核对。
- 单档求解墙钟：16 档约 0.11 ms、32 档约 0.46 ms（每次含两次系数正算）。

### 3.2 留空路径

- 不相容（把 3600 s 读数改为 200±0.30 ℃）：两档均 `infeasible`，
  `peak_lower/peak_upper` 序列化为 `null`，`polygon=[]`，返回中文提示。
- 步数耗尽（细档 `max_steps=200`）：细档恰走 200 步、停于 1800 s 之前，
  因 1800 s 读数未算到而 `step_cap`、区间留空；粗档不受影响仍出区间。
- 边界用例：d₁+d₂=7800（尾段为 0）正常；读数落在 t=0 / t=7800 正常；
  t=0 处零容差非室温读数必然不相容（初始夹层=室温），均符合物理。

### 3.3 512 条读数压力样例（20 次连跑 + 内存）

样例：600/1200 s 两段，0～7800 s 均布 512 条 `25±0.30 ℃` 读数。

- 细档可行区间 `[25.0000, 29.6587] ℃`，可行多边形 67 个顶点；单档墙钟
  约 1.7 ms。
- `scripts/stress_20x.sh` 连跑 **20 次**：剔除墙钟字段 `elapsed_ms` 后做
  规范化 SHA-256，**20 个哈希完全相同（distinct_hashes=1）**，结果确定性一致。
- 通过轮询 `/proc/<pid>/status` 的 `VmHWM` 测每次进程峰值常驻内存：
  20 次中**最大约 5036 KiB（≈4.9 MiB），远低于 16 MiB 上限**。
- 20 次进程总墙钟约 0.24 s（含每次进程启动）。

### 3.4 自动化核对（交付前实际执行）

- `make -C solver clean && release`：**0 warning / 0 error**；
  `heat_solver --selftest`：**32 项 PASS，SELFTEST OK**（含反求可行性、
  参考区间 1 ℃ 判定、细档优于粗档、不相容与步数耗尽留空）。
- `make test`（ASan+UBSan，`-fsanitize=address,undefined`）：
  **77 checks, 0 failures**，覆盖反求区间/多边形/顶点范围、不相容、步数
  耗尽、512 读数确定性、6 类非法输入、JSON `\u` 转义往返，以及正弦收敛与
  正问题界面守恒回归。
- `scripts/asan_check.sh`：ASan 版 CLI 对 **8 个样例**逐一运行，退出码 0、
  stderr 无 `AddressSanitizer/runtime error/DEADLYSIGNAL`（沙箱偶发的
  ASan 信号风暴按既有重试机制处理，重试即干净）。
- `scripts/run_web_selftest.sh` 起真实 Flask 跑 `web_selftest.py`：
  **75 checks, 0 failures**（页面控件、静态资源、health/defaults、反求区间
  与参考误差、512 压力、两条留空路径、8 类 400 校验、正问题/正弦回归）。
- `scripts/jsdom_smoke.js`（jsdom 24 真实加载页面执行 app.js，Canvas 吸收
  桩）：**30 项 UI 断言全过、0 个未捕获 JS 错误**，覆盖首屏自动反求、
  多边形/区间渲染、读数增删、时长超限拦截、标签切换、正问题 cap=10 截断、
  正弦 verdict、标签往返。该冒烟抓到并修复了一个真实缺陷：重写
  `renderResult` 时漏掉了正问题/正弦分支对档位卡片容器 `#tier-cards` 的
  填充（反求分支正常），已补齐并经回归确认。

## 四、复现实验的命令

```bash
cd /workspace
make -C solver release                 # 编译
solver/build/heat_solver --selftest    # C++ 内置自检
make -C solver test                    # ASan/UBSan 断言套件
bash scripts/asan_check.sh             # ASan 测试 + 8 样例 CLI
bash scripts/run_web_selftest.sh       # 起 Flask + 75 项网页自测
bash scripts/stress_20x.sh             # 20 次压力一致性 + 峰值 RSS
bash scripts/verify.sh                 # 一键全量（上述四段）
# 可选前端 DOM 冒烟：
#   NODE_PATH=<jsdom目录>/node_modules node scripts/jsdom_smoke.js
docker compose up --build              # 标准容器启动方式
```

## 五、余项与诚实声明

1. **Docker Compose 未在本沙箱实际启动**：环境无 `docker`/`podman`、无
   `/var/run/docker.sock`，当前 uid=1001 无 sudo。已交付完整
   `Dockerfile`/`docker-compose.yml`（路径与 `HEAT_SOLVER_BIN` 一致、含
   健康检查），并在本机用同版本 g++ 12 编译同一源码、Python 3.11 + Flask
   3.1.3 运行同一 `app/server.py` 完成 HTTP/API 与 jsdom 自测。有 Docker 的
   机器上 `docker compose up --build` 即可复现。
2. **参考区间取网格收敛值而非任一固定档输出**：641.23～658.62 ℃ 是 N→∞
   的极限（独立高精度原型 N=128 得 641.21/658.59）。题目固定 16/32 两档，
   细档（N=32）两端误差 0.394/0.491 ℃，已满足「细档误差更小且 ≤1 ℃」；
   若工程上需要更贴近收敛值，可加密网格，但会增加步数与耗时。
3. **读数时刻采用步网格线性插值**：换温严格对齐步边界，但读数时刻一般不
   落在步边界，插值会引入 O(Δt²) 级离散差异，这是细档与粗档结果略有差别
   的来源之一；不同约定（取最近步）经原型对比差异小于 0.2 ℃，不影响结论。
4. **求解器为试算级模型**：物性温度无关；热面为给定温度曲线（未耦合炉内
   对流/辐射），冷面恒室温（无外表面对流），层间理想接触无接触热阻；时间
   格式为一阶显式 Euler。反求给出的是**在该离散模型与给定误差带下的可行
   峰温范围**，不构成工程认证；误差带越宽可行域越大。
5. **沙箱环境约束**：根分区容量极小，ASan 失败重试会产生大体积临时日志，
   已让 `asan_check.sh`/`verify.sh` 把 `TMPDIR` 与临时产物指向工作区盘
   `.tmpbuild/`（已加入 `.gitignore`）；Flask 经 get-pip 装在可写的
   `PYTHONUSERBASE=/tmp/pyuser`，jsdom 装在 `.npmjsdom/`（同样忽略），
   均不进入交付物。
6. **前端未做真实浏览器像素级目检**（环境无 Chromium）；jsdom 执行了全部
   渲染/交互逻辑、Canvas 调用在吸收桩中无异常，图表外观仍建议在浏览器目检。
7. 本次按要求完成核对、网页自测与 ASan，**未执行 git commit**（用户未明确
   要求提交）；全部改动位于工作区，可按需提交。
8. 可选增强（未做）：读数时刻/误差的批量 CSV 导入、可行域导出、第三档网格
   （64 格）、非等误差带权重、物性随温度变化、gunicorn 部署。
