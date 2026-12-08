/* 停炉后隔热板夹层升温试算页 —— 纯原生 JS，无外部依赖。 */
"use strict";

const $ = (id) => document.getElementById(id);

const COLORS = {
  coarse: "#0284c7",
  fine: "#7c3aed",
  limit: "#d97706",
  analytic: "#16a34a",
  hot: "#94a3b8",
  grid: "#e2e8f0",
  axisText: "#94a3b8",
  switch: "#cbd5e1",
};

let DEFAULTS = null;
let currentSample = "pulse";
let lastConfig = null;
let lastResult = null;
const chartRegistry = new Map();

/* ---------------- formatting ---------------- */

function fmt(x, digits = 2) {
  if (x === null || x === undefined || !Number.isFinite(x)) return "–";
  const a = Math.abs(x);
  if (a !== 0 && (a < 1e-3 || a >= 1e6)) return x.toExponential(2);
  return x.toFixed(digits);
}

function fmtErr(x) {
  if (!Number.isFinite(x)) return "–";
  if (x < 1e-4) return x.toExponential(2);
  return x.toFixed(4);
}

function fmtSeconds(s) {
  if (!Number.isFinite(s)) return "–";
  if (Math.abs(s) >= 120) return `${fmt(s, 1)} s（${(s / 60).toFixed(1)} min）`;
  return `${fmt(s, 1)} s`;
}

function escapeHtml(s) {
  return String(s == null ? "" : s)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;")
    .replace(/'/g, "&#39;");
}

function num(value) {
  const n = Number(value);
  return Number.isFinite(n) ? n : NaN;
}

function clone(o) {
  return JSON.parse(JSON.stringify(o));
}

/* ---------------- tiny canvas line chart ---------------- */

class LineChart {
  constructor(canvas) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
    this.spec = null;
  }

  setSpec(spec) {
    this.spec = spec;
    this.draw();
  }

  niceTicks(min, max, count) {
    if (!Number.isFinite(min) || !Number.isFinite(max) || min === max) {
      min -= 1; max += 1;
    }
    const span = max - min;
    const step0 = span / count;
    const mag = Math.pow(10, Math.floor(Math.log10(step0)));
    const norm = step0 / mag;
    let step;
    if (norm < 1.5) step = 1 * mag;
    else if (norm < 3) step = 2 * mag;
    else if (norm < 7) step = 5 * mag;
    else step = 10 * mag;
    const start = Math.ceil(min / step) * step;
    const ticks = [];
    for (let v = start; v <= max + step * 1e-6; v += step) {
      ticks.push(Number(v.toFixed(10)));
    }
    return { ticks, step };
  }

  draw() {
    const spec = this.spec;
    if (!spec) return;
    const canvas = this.canvas;
    const dpr = window.devicePixelRatio || 1;
    const w = canvas.clientWidth || 600;
    const h = canvas.clientHeight || 320;
    canvas.width = Math.round(w * dpr);
    canvas.height = Math.round(h * dpr);
    const ctx = this.ctx;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);

    const m = { l: 62, r: 20, t: 16, b: 42 };
    const pw = w - m.l - m.r;
    const ph = h - m.t - m.b;

    // Domains.
    let xmin = Infinity, xmax = -Infinity, ymin = Infinity, ymax = -Infinity;
    const consider = (x, y) => {
      if (Number.isFinite(x)) { xmin = Math.min(xmin, x); xmax = Math.max(xmax, x); }
      if (Number.isFinite(y)) { ymin = Math.min(ymin, y); ymax = Math.max(ymax, y); }
    };
    for (const s of spec.series || []) for (const [x, y] of s.points) consider(x, y);
    for (const hl of spec.hLines || []) consider(0, hl.y); // y only
    for (const vl of spec.vLines || []) consider(vl.x, 0);
    if (spec.xDomain) { xmin = spec.xDomain[0]; xmax = spec.xDomain[1]; }
    if (spec.yDomain) { ymin = spec.yDomain[0]; ymax = spec.yDomain[1]; }
    if (!Number.isFinite(xmin)) { xmin = 0; xmax = 1; }
    if (!Number.isFinite(ymin)) { ymin = 0; ymax = 1; }
    if (xmax - xmin < 1e-12) { xmin -= 1; xmax += 1; }
    if (ymax - ymin < 1e-12) { ymin -= 1; ymax += 1; }
    if (!spec.yDomain) {
      const pad = (ymax - ymin) * 0.10;
      ymin -= pad; ymax += pad;
    }

    const X = (x) => m.l + ((x - xmin) / (xmax - xmin)) * pw;
    const Y = (y) => m.t + (1 - (y - ymin) / (ymax - ymin)) * ph;

    // Grid + ticks.
    const yTicks = this.niceTicks(ymin, ymax, 5);
    const xTicks = this.niceTicks(xmin, xmax, 6);
    ctx.font = "11px -apple-system, Segoe UI, Microsoft YaHei, sans-serif";
    ctx.lineWidth = 1;
    ctx.strokeStyle = COLORS.grid;
    ctx.fillStyle = COLORS.axisText;
    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    for (const tv of yTicks.ticks) {
      const y = Y(tv);
      ctx.beginPath(); ctx.moveTo(m.l, y); ctx.lineTo(w - m.r, y); ctx.stroke();
      ctx.fillText((spec.yFmt || ((v) => fmt(v, 1)))(tv), m.l - 8, y);
    }
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    for (const tv of xTicks.ticks) {
      const x = X(tv);
      ctx.beginPath(); ctx.moveTo(x, m.t); ctx.lineTo(x, h - m.b); ctx.stroke();
      ctx.fillText((spec.xFmt || ((v) => fmt(v, 0)))(tv), x, h - m.b + 8);
    }

    // Axis titles.
    ctx.fillStyle = "#64748b";
    ctx.font = "12px -apple-system, Segoe UI, Microsoft YaHei, sans-serif";
    if (spec.xLabel) {
      ctx.textAlign = "center"; ctx.textBaseline = "bottom";
      ctx.fillText(spec.xLabel, m.l + pw / 2, h - 2);
    }
    if (spec.yLabel) {
      ctx.save();
      ctx.translate(14, m.t + ph / 2);
      ctx.rotate(-Math.PI / 2);
      ctx.textAlign = "center"; ctx.textBaseline = "top";
      ctx.fillText(spec.yLabel, 0, 0);
      ctx.restore();
    }

    ctx.save();
    ctx.beginPath();
    ctx.rect(m.l, m.t, pw, ph);
    ctx.clip();

    // Material bands (profile chart).
    for (const band of spec.bands || []) {
      const x0 = X(band.x0), x1 = X(band.x1);
      ctx.fillStyle = band.color || "rgba(29,78,216,0.05)";
      ctx.fillRect(x0, m.t, Math.max(1, x1 - x0), ph);
    }

    // Vertical marker lines.
    for (const vl of spec.vLines || []) {
      const x = X(vl.x);
      ctx.strokeStyle = vl.color || COLORS.switch;
      ctx.lineWidth = 1.2;
      ctx.setLineDash(vl.dash || [5, 4]);
      ctx.beginPath(); ctx.moveTo(x, m.t); ctx.lineTo(x, h - m.b); ctx.stroke();
      ctx.setLineDash([]);
    }

    // Horizontal threshold lines.
    for (const hl of spec.hLines || []) {
      const y = Y(hl.y);
      ctx.strokeStyle = hl.color || COLORS.limit;
      ctx.lineWidth = 1.6;
      ctx.setLineDash(hl.dash || [7, 5]);
      ctx.beginPath(); ctx.moveTo(m.l, y); ctx.lineTo(w - m.r, y); ctx.stroke();
      ctx.setLineDash([]);
    }

    // Series.
    for (const s of spec.series || []) {
      if (!s.points || s.points.length === 0) continue;
      ctx.strokeStyle = s.color;
      ctx.lineWidth = s.width || 2;
      ctx.setLineDash(s.dash || []);
      ctx.lineJoin = "round";
      ctx.lineCap = "round";
      ctx.beginPath();
      s.points.forEach(([x, y], i) => {
        const px = X(x), py = Y(y);
        if (i === 0) ctx.moveTo(px, py); else ctx.lineTo(px, py);
      });
      ctx.stroke();
      ctx.setLineDash([]);
    }
    ctx.restore();

    // Labels for hLines / vLines (unclipped, with halo).
    ctx.font = "11px -apple-system, Segoe UI, Microsoft YaHei, sans-serif";
    for (const hl of spec.hLines || []) {
      const y = Y(hl.y);
      if (hl.label) {
        ctx.textAlign = "right"; ctx.textBaseline = "bottom";
        ctx.lineWidth = 3; ctx.strokeStyle = "rgba(255,255,255,0.9)";
        ctx.strokeText(hl.label, w - m.r - 4, y - 2);
        ctx.fillStyle = hl.color || COLORS.limit;
        ctx.fillText(hl.label, w - m.r - 4, y - 2);
      }
    }
    for (const vl of spec.vLines || []) {
      if (!vl.label) continue;
      const x = Math.min(Math.max(X(vl.x), m.l + 30), w - m.r - 30);
      ctx.textAlign = "center"; ctx.textBaseline = "top";
      ctx.lineWidth = 3; ctx.strokeStyle = "rgba(255,255,255,0.9)";
      ctx.strokeText(vl.label, x, m.t + 3);
      ctx.fillStyle = vl.color || "#64748b";
      ctx.fillText(vl.label, x, m.t + 3);
    }
    for (const band of spec.bands || []) {
      if (!band.label) continue;
      const xc = (X(band.x0) + X(band.x1)) / 2;
      ctx.textAlign = "center"; ctx.textBaseline = "top";
      ctx.font = "11px -apple-system, Segoe UI, Microsoft YaHei, sans-serif";
      ctx.lineWidth = 3; ctx.strokeStyle = "rgba(255,255,255,0.9)";
      ctx.strokeText(band.label, xc, m.t + 4);
      ctx.fillStyle = band.textColor || "#334155";
      ctx.fillText(band.label, xc, m.t + 4);
    }
  }
}

function chartFor(id) {
  if (!chartRegistry.has(id)) chartRegistry.set(id, new LineChart($(id)));
  return chartRegistry.get(id);
}

let resizeTimer = null;
window.addEventListener("resize", () => {
  clearTimeout(resizeTimer);
  resizeTimer = setTimeout(() => {
    for (const c of chartRegistry.values()) c.draw();
  }, 150);
});

function legendHtml(items) {
  return items.map((it) => {
    const dashClass = it.dash ? " dash" : "";
    const style = `color:${it.color}`;
    return `<span class="legend-item"><span class="legend-swatch${dashClass}" style="background:${it.color};${it.dash ? "background:repeating-linear-gradient(90deg," + it.color + " 0 6px,transparent 6px 11px)" : ""}"></span>${escapeHtml(it.name)}</span>`;
  }).join("");
}

/* ---------------- form population ---------------- */

function populateMaterialSelect() {
  const sel = $("material-pair");
  sel.innerHTML = "";
  for (const [id, pair] of Object.entries(DEFAULTS.material_pairs)) {
    const opt = document.createElement("option");
    opt.value = id;
    opt.textContent = pair.label;
    sel.appendChild(opt);
  }
}

function materialRowHtml(m, tag, tagClass) {
  const alpha = m.k / (m.rho * m.cp);
  return `<div class="material-row">
    <div><span class="m-layer-tag ${tagClass}">${tag}</span><span class="m-name">${escapeHtml(m.name)}</span></div>
    <div class="m-props">L=${(m.thickness * 1000).toFixed(0)} mm　ρ=${m.rho} kg/m³　cₚ=${m.cp} J/(kg·K)　k=${m.k} W/(m·K)　α=${alpha.toExponential(2)} m²/s</div>
    ${m.description ? `<div class="m-desc">${escapeHtml(m.description)}</div>` : ""}
  </div>`;
}

function renderPairMaterials(pairId) {
  const pair = DEFAULTS.material_pairs[pairId];
  const host = $("material-table");
  host.innerHTML = pair.layers
    .map((mid, i) => materialRowHtml(DEFAULTS.material_library[mid], i === 0 ? "热面侧" : "冷面侧", i === 0 ? "hot" : "cold"))
    .join("");
}

function renderSineMaterial(m) {
  $("sine-material").innerHTML = materialRowHtml(m, "单层", "cold");
}

function reindexSchedule() {
  document.querySelectorAll("#schedule-rows tr").forEach((tr, i) => {
    tr.querySelector(".col-idx").textContent = String(i + 1);
  });
}

function updateScheduleTotal() {
  let total = 0;
  document.querySelectorAll("#schedule-rows tr").forEach((tr) => {
    const d = num(tr.querySelector(".in-dur").value);
    if (Number.isFinite(d) && d > 0) total += d;
  });
  $("schedule-total").textContent = fmt(total, 0);
  $("schedule-total-min").textContent = fmt(total / 60, 1);
}

function addScheduleRow(st) {
  const tb = $("schedule-rows");
  const tr = document.createElement("tr");
  const temp = st && Number.isFinite(st.temp) ? st.temp : 300;
  const dur = st && Number.isFinite(st.duration) ? st.duration : 600;
  const label = st && st.label ? st.label : "";
  tr.innerHTML = `
    <td class="col-idx"></td>
    <td><input type="number" class="in-temp" step="any" value="${temp}" aria-label="热面温度"></td>
    <td><input type="number" class="in-dur" step="any" min="0" value="${dur}" aria-label="恒温时长秒"></td>
    <td><input type="text" class="stage-label-input in-label" maxlength="40" value="${escapeHtml(label)}" placeholder="段说明（可选）" aria-label="段说明"></td>
    <td class="col-del"><button type="button" class="btn-del" title="删除该恒温段" aria-label="删除该段">×</button></td>`;
  tr.querySelector(".btn-del").addEventListener("click", () => {
    if (tb.querySelectorAll("tr").length <= 1) {
      showFormError("分段恒温方案至少保留一段");
      return;
    }
    tr.remove();
    reindexSchedule();
    updateScheduleTotal();
  });
  tr.querySelectorAll("input").forEach((inp) => inp.addEventListener("input", updateScheduleTotal));
  tb.appendChild(tr);
  reindexSchedule();
  updateScheduleTotal();
}

function renderScheduleRows(schedule) {
  const tb = $("schedule-rows");
  tb.innerHTML = "";
  (schedule || []).forEach((s) => addScheduleRow(s));
  updateScheduleTotal();
}

/* ---------------- sample switching / config collection ---------------- */

function hideErrors() {
  $("form-error").hidden = true;
  $("api-error").hidden = true;
}

function showFormError(msg) {
  const box = $("form-error");
  box.textContent = msg;
  box.hidden = false;
}

function showApiError(msg) {
  const box = $("api-error");
  box.textContent = "试算失败：" + msg;
  box.hidden = false;
}

function loadSample(name, autorun = true) {
  if (!DEFAULTS || !DEFAULTS.samples[name]) return;
  currentSample = name;
  document.querySelectorAll(".sample-tab").forEach((b) => {
    const on = b.dataset.sample === name;
    b.classList.toggle("active", on);
    b.setAttribute("aria-selected", on ? "true" : "false");
  });

  const cfg = clone(DEFAULTS.samples[name]);
  $("room-temp").value = cfg.room_temp;
  $("cap16").value = cfg.tiers[0].max_steps;
  $("cap32").value = cfg.tiers[1].max_steps;
  hideErrors();

  if (name === "pulse") {
    $("composite-fields").hidden = false;
    $("sine-fields").hidden = true;
    $("schedule-fieldset").hidden = false;
    $("limit-field").style.display = "";
    $("interlayer-limit").value = cfg.interlayer_limit;
    $("material-pair").value = cfg.material_pair || "fiber_rock";
    renderPairMaterials($("material-pair").value);
    renderScheduleRows(cfg.schedule);
    $("composite-results").style.display = "";
    $("sine-results").hidden = true;
  } else {
    $("composite-fields").hidden = true;
    $("sine-fields").hidden = false;
    $("schedule-fieldset").hidden = true;
    $("limit-field").style.display = "none";
    $("sine-amplitude").value = cfg.sine_amplitude;
    $("sine-end-time").value = cfg.sine_end_time;
    renderSineMaterial(cfg.materials[0]);
    $("composite-results").style.display = "none";
    $("sine-results").hidden = false;
  }

  $("placeholder").style.display = "";
  $("result-summary").hidden = true;
  $("tier-cards").innerHTML = "";
  if (autorun) runSolve();
}

function collectConfig() {
  const room = num($("room-temp").value);
  if (!Number.isFinite(room)) throw new Error("室温须为数值");
  const cap16 = Number($("cap16").value);
  const cap32 = Number($("cap32").value);
  if (!Number.isInteger(cap16) || cap16 < 1) throw new Error("16 格档步数上限须为不小于 1 的整数");
  if (!Number.isInteger(cap32) || cap32 < 1) throw new Error("32 格档步数上限须为不小于 1 的整数");

  const base = {
    room_temp: room,
    tiers: [
      { id: "tier16", cells_per_layer: 16, max_steps: cap16 },
      { id: "tier32", cells_per_layer: 32, max_steps: cap32 },
    ],
    cfl_safety: 0.9,
    history_target: 260,
  };

  if (currentSample === "pulse") {
    const pairId = $("material-pair").value;
    const pair = DEFAULTS.material_pairs[pairId];
    const materials = pair.layers.map((mid) => clone(DEFAULTS.material_library[mid]));
    const schedule = [];
    document.querySelectorAll("#schedule-rows tr").forEach((tr) => {
      schedule.push({
        temp: num(tr.querySelector(".in-temp").value),
        duration: num(tr.querySelector(".in-dur").value),
        label: tr.querySelector(".in-label").value || "",
      });
    });
    if (schedule.length === 0) throw new Error("热面分段恒温方案至少需要一段");
    for (const s of schedule) {
      if (!Number.isFinite(s.temp)) throw new Error("恒温段存在非法温度");
      if (!Number.isFinite(s.duration) || s.duration <= 0) throw new Error("每段恒温时长必须为正数");
    }
    const limit = num($("interlayer-limit").value);
    if (!Number.isFinite(limit)) throw new Error("夹层限温须为数值");
    return { ...base, case_type: "composite", interlayer_limit: limit, materials, schedule, material_pair: pairId };
  }

  const amplitude = num($("sine-amplitude").value);
  const endTime = num($("sine-end-time").value);
  if (!Number.isFinite(amplitude) || amplitude < 0) throw new Error("正弦振幅须为非负数值");
  if (!Number.isFinite(endTime) || endTime <= 0) throw new Error("正弦终点时刻须为正数");
  const mat = clone(DEFAULTS.samples.sine.materials[0]);
  return {
    ...base,
    case_type: "sine",
    interlayer_limit: 100,
    materials: [mat],
    sine_amplitude: amplitude,
    sine_end_time: endTime,
  };
}

async function runSolve(ev) {
  if (ev && ev.preventDefault) ev.preventDefault();
  let cfg;
  try {
    cfg = collectConfig();
  } catch (err) {
    showFormError(err.message);
    return;
  }
  hideErrors();
  lastConfig = cfg;

  const btn = $("run-btn");
  btn.disabled = true;
  btn.textContent = "试算中…";
  $("loading-bar").hidden = false;
  try {
    const resp = await fetch("/api/solve", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(cfg),
    });
    const data = await resp.json().catch(() => null);
    if (!resp.ok || !data || !data.ok) {
      throw new Error((data && data.error) || `HTTP ${resp.status}`);
    }
    lastResult = data;
    renderResult(cfg, data);
  } catch (err) {
    showApiError(err.message || String(err));
  } finally {
    btn.disabled = false;
    btn.textContent = "开始试算";
    $("loading-bar").hidden = true;
  }
}

/* ---------------- rendering ---------------- */

function renderResult(cfg, r) {
  $("placeholder").style.display = "none";
  $("result-summary").hidden = false;
  $("sum-case").textContent = r.case_type === "sine" ? "单层正弦初温验证" : "停炉短脉冲 · 双层板";
  $("sum-end").textContent = fmtSeconds(r.target_end_time);
  const elapsed = r.tiers.reduce((a, t) => a + (t.elapsed_ms || 0), 0);
  $("sum-elapsed").textContent = `${fmt(elapsed, 1)} ms（两档合计）`;
  const doneCount = r.tiers.filter((t) => t.completed).length;
  const statusEl = $("sum-status");
  statusEl.textContent = `${doneCount}/2 档完成`;
  statusEl.style.color = doneCount === 2 ? "var(--ok)" : "var(--warn)";

  $("tier-cards").innerHTML = r.tiers.map((t) => tierCardHtml(t, cfg, r)).join("");

  if (cfg.case_type === "composite") {
    renderHistoryChart(cfg, r);
    renderProfileChart(cfg, r);
    renderComparison(r);
  } else {
    renderSine(cfg, r);
  }
}

function tierCardHtml(t, cfg, r) {
  let pillClass = "done";
  let pillText = "已完成";
  if (!t.completed) {
    if (t.stop_reason === "error") { pillClass = "error"; pillText = "求解错误"; }
    else { pillClass = "incomplete"; pillText = "未完成 · 步数耗尽"; }
  }
  const dotClass = t.cells_per_layer === 16 ? "c16" : "c32";

  const metrics = [
    `<div class="metric"><div class="m-k">空间网格</div><div class="m-v">每层 ${t.cells_per_layer} 格<span class="unit">${t.total_nodes} 节点</span></div></div>`,
    `<div class="metric"><div class="m-k">实际步数</div><div class="m-v">${t.steps.toLocaleString("zh-CN")}<span class="unit">计划 ${t.planned_steps.toLocaleString("zh-CN")}</span></div></div>`,
    `<div class="metric"><div class="m-k">算到时刻</div><div class="m-v">${fmt(t.time_reached, 1)}<span class="unit">s</span></div></div>`,
    `<div class="metric"><div class="m-k">目标终点</div><div class="m-v">${fmt(t.target_end_time, 1)}<span class="unit">s</span></div></div>`,
  ];

  let cross = "";
  if (cfg.case_type === "composite") {
    const il = t.interlayer || {};
    metrics.push(
      `<div class="metric"><div class="m-k">夹层峰温</div><div class="m-v">${fmt(il.peak_temp, 2)}<span class="unit">°C @ ${fmt(il.peak_time, 0)} s</span></div></div>`,
      `<div class="metric"><div class="m-k">段内 Δt 范围</div><div class="m-v">${fmt(Math.min(...t.stage_dt), 3)}–${fmt(Math.max(...t.stage_dt), 3)}<span class="unit">s</span></div></div>`
    );
    if (!t.completed) {
      cross = `<div class="cross-line pending">⏳ 该档未完成：已算时段内夹层峰温 ${fmt(il.peak_temp, 2)} °C；停止于 ${fmt(t.time_reached, 1)} s</div>`;
    } else if (il.exceeded) {
      cross = `<div class="cross-line yes">⚠ 越限：首次越过 ${fmt(r.interlayer_limit, 0)} °C @ ${fmt(il.first_exceed_time, 1)} s；峰温 ${fmt(il.peak_temp, 2)} °C @ ${fmt(il.peak_time, 1)} s</div>`;
    } else {
      cross = `<div class="cross-line no">✓ 未越限：夹层峰温 ${fmt(il.peak_temp, 2)} °C ≤ 限温 ${fmt(r.interlayer_limit, 0)} °C</div>`;
    }
  } else if (t.sine_error && t.sine_error.computed) {
    metrics.push(
      `<div class="metric"><div class="m-k">终点最大绝对误差</div><div class="m-v">${fmtErr(t.sine_error.max_abs)}<span class="unit">°C</span></div></div>`,
      `<div class="metric"><div class="m-k">L2 / RMS 误差</div><div class="m-v">${fmtErr(t.sine_error.l2)}<span class="unit">°C</span></div></div>`
    );
    cross = `<div class="cross-line ${t.completed ? "no" : "pending"}">${t.completed ? "✓ 已到同一终点，误差见下方对照" : "⏳ 未到终点，不计解析误差"}</div>`;
  }

  const stageRows = (t.stage_end_times || []).map((end, k) => {
    const doneArr = t.stage_steps_done || [];
    const done = Number.isInteger(doneArr[k]) ? doneArr[k] : null;
    return `<tr><td>第 ${k + 1} 段</td><td>${fmt(t.stage_dt[k], 4)}</td><td>${t.stage_steps_planned[k]}</td><td>${done === null ? "—" : done}</td><td>${fmt(end, 1)}</td></tr>`;
  }).join("");

  const warnings = (t.warnings || []).map((w) => `<div class="tier-warning">${escapeHtml(w)}</div>`).join("");
  const errorBox = t.error ? `<div class="tier-warning">求解错误：${escapeHtml(t.error)}</div>` : "";

  return `<article class="card tier-card">
    <div class="tier-head">
      <div class="tier-title"><span class="tier-dot ${dotClass}"></span>${t.cells_per_layer} 格/层档
        <small style="color:var(--ink-3);font-weight:500">节点 ${t.total_nodes} · ${fmt(t.elapsed_ms, 1)} ms</small></div>
      <span class="status-pill ${pillClass}">${pillText}</span>
    </div>
    <div class="tier-metrics">${metrics.join("")}</div>
    ${cross}
    ${warnings}${errorBox}
    <details class="tier-details">
      <summary>分段步长 / 步数 / 换温边界明细</summary>
      <table class="stage-mini-table">
        <thead><tr><th>恒温段</th><th>Δt (s)</th><th>计划步数</th><th>实走步数</th><th>段末时刻 (s)</th></tr></thead>
        <tbody>${stageRows}</tbody>
      </table>
    </details>
  </article>`;
}

function renderHistoryChart(cfg, r) {
  const [c16, c32] = r.tiers;
  const toPoints = (t) => (t.history_t || []).map((tt, i) => [tt, t.history_interface[i]]);
  const vLines = [];
  let cum = 0;
  cfg.schedule.slice(0, -1).forEach((s, i) => {
    cum += s.duration;
    const next = cfg.schedule[i + 1];
    vLines.push({ x: cum, label: `${next ? next.temp : ""}°C`, color: COLORS.switch, dash: [4, 4] });
  });
  const spec = {
    xLabel: "时间 t (s)",
    yLabel: "夹层温度 (°C)",
    xDomain: [0, r.target_end_time],
    series: [
      { name: `16 格档夹层`, color: COLORS.coarse, points: toPoints(c16), width: 2 },
      { name: `32 格档夹层`, color: COLORS.fine, points: toPoints(c32), width: 2 },
    ],
    hLines: [{ y: r.interlayer_limit, color: COLORS.limit, label: `夹层限温 ${fmt(r.interlayer_limit, 0)} °C` }],
    vLines,
    xFmt: (v) => fmt(v, 0),
    yFmt: (v) => fmt(v, 0),
  };
  chartFor("chart-history").setSpec(spec);
  $("legend-history").innerHTML = legendHtml([
    { name: "16 格/层 · 夹层温度", color: COLORS.coarse },
    { name: "32 格/层 · 夹层温度", color: COLORS.fine },
    { name: "夹层限温", color: COLORS.limit, dash: true },
    { name: "换温时刻（标注新段温度）", color: COLORS.switch, dash: true },
  ]);
}

function renderProfileChart(cfg, r) {
  const [c16, c32] = r.tiers;
  const mm = (arr) => arr.map((x) => x * 1000);
  const bands = [];
  let x0 = 0;
  const bandColors = ["rgba(2,132,199,0.07)", "rgba(124,58,237,0.07)"];
  cfg.materials.forEach((m, i) => {
    bands.push({ x0: x0 * 1000, x1: (x0 + m.thickness) * 1000, color: bandColors[i % 2], label: `${m.name.slice(0, 6)} ${(m.thickness * 1000).toFixed(0)}mm` });
    x0 += m.thickness;
  });
  const interfaceX = cfg.materials[0].thickness * 1000;
  const spec = {
    xLabel: "距热面位置 x (mm)",
    yLabel: "温度 T (°C)",
    series: [
      { name: "16 格档末态剖面", color: COLORS.coarse, points: c16.profile_x.map((x, i) => [x * 1000, c16.profile_T[i]]), width: 2 },
      { name: "32 格档末态剖面", color: COLORS.fine, points: c32.profile_x.map((x, i) => [x * 1000, c32.profile_T[i]]), width: 2 },
    ],
    bands,
    vLines: [{ x: interfaceX, label: "层间界面", color: "#64748b", dash: [6, 4] }],
    hLines: [{ y: r.room_temp, color: COLORS.hot, dash: [3, 5], label: `室温 ${fmt(r.room_temp, 0)} °C` }],
    xFmt: (v) => fmt(v, 0),
    yFmt: (v) => fmt(v, 0),
  };
  chartFor("chart-profile").setSpec(spec);
  $("legend-profile").innerHTML = legendHtml([
    { name: "16 格/层剖面", color: COLORS.coarse },
    { name: "32 格/层剖面", color: COLORS.fine },
    { name: "层间界面 / 室温", color: "#64748b", dash: true },
  ]);
}

function renderComparison(r) {
  const host = $("comparison-body");
  const cc = r.comparison;
  if (!cc.both_completed) {
    const incomplete = r.tiers
      .filter((t) => !t.completed)
      .map((t) => `${t.cells_per_layer} 格档（已算 ${t.steps} 步，停于 ${fmt(t.time_reached, 1)} s）`)
      .join("；");
    $("comparison-rule").textContent = "存在未完成档位，对照暂不生成";
    host.innerHTML = `<div class="compare-notice">两档未全部算完，按约定不进行夹层峰温与首次越限对照。未完成：${escapeHtml(incomplete)}。请调大对应步数上限或缩短方案后重新试算。</div>`;
    return;
  }
  $("comparison-rule").textContent = "两档均已算到末段结束";
  const rows = cc.rows
    .map((row) => {
      const exceedCell = row.exceeded
        ? `<span class="pill exceed">越限</span><div style="font-size:11px;margin-top:3px">首次 ${fmt(row.first_exceed_time, 1)} s</div>`
        : `<span class="pill safe">未越限</span><div style="font-size:11px;margin-top:3px">峰温即峰值</div>`;
      return `<tr>
        <td class="tier-name-cell"><span class="tier-dot ${row.cells_per_layer === 16 ? "c16" : "c32"}"></span> ${row.cells_per_layer} 格/层</td>
        <td>${row.steps.toLocaleString("zh-CN")}</td>
        <td>${fmt(row.time_reached, 1)}</td>
        <td>${fmt(row.peak_temp, 2)}</td>
        <td>${fmt(row.peak_time, 1)}</td>
        <td>${fmt(cc.limit, 0)}</td>
        <td>${exceedCell}</td>
      </tr>`;
    })
    .join("");
  const allSafe = cc.rows.every((x) => !x.exceeded);
  const verdictText = allSafe
    ? "两档均未越限（已逐档标明），夹层峰温均低于限温。"
    : `两档越限判定${cc.exceed_consistent ? "一致" : "不一致"}；峰温差 ${fmt(cc.peak_diff, 3)} °C。`;
  host.innerHTML = `
    <table class="data-table">
      <thead><tr><th>档位</th><th>步数</th><th>算到时刻 (s)</th><th>夹层峰温 (°C)</th><th>峰现时刻 (s)</th><th>限温 (°C)</th><th>越限状态 / 首次时刻</th></tr></thead>
      <tbody>${rows}</tbody>
    </table>
    <div class="compare-verdict ${cc.exceed_consistent ? "ok" : "info"}">${escapeHtml(verdictText)}</div>`;
}

function renderSine(cfg, r) {
  const [c16, c32] = r.tiers;
  const sc = r.sine_convergence;
  $("sine-chart-end").textContent = fmt(r.target_end_time, 0);

  const verdict = $("sine-verdict");
  if (!sc.available) {
    verdict.innerHTML = `<div class="verdict-banner pending">两档未都到达同一终点（或有档位未完成），暂不能给出解析解误差收敛对照。</div>`;
  } else {
    const pctMax = (1 - sc.fine_max / sc.coarse_max) * 100;
    const pctL2 = (1 - sc.fine_l2 / sc.coarse_l2) * 100;
    verdict.innerHTML = `<div class="verdict-banner ${sc.passed ? "pass" : "fail"}">
      ${sc.passed ? "✓ 细档误差下降（收敛验证通过）" : "✗ 细档误差未下降，请检查"}：
      最大绝对误差 <span class="error-arrow">${fmtErr(sc.coarse_max)} → ${fmtErr(sc.fine_max)} °C</span>（降低 ${pctMax.toFixed(1)}%，粗/细=${sc.max_ratio.toFixed(2)}×）；
      L2 误差 <span class="error-arrow">${fmtErr(sc.coarse_l2)} → ${fmtErr(sc.fine_l2)} °C</span>（降低 ${pctL2.toFixed(1)}%，粗/细=${sc.l2_ratio.toFixed(2)}×）。
    </div>`;
  }

  const rowHtml = (t, label) => {
    const e = t.sine_error || {};
    return `<tr>
      <td class="tier-name-cell"><span class="tier-dot ${t.cells_per_layer === 16 ? "c16" : "c32"}"></span> ${label}</td>
      <td>${t.cells_per_layer} 格/层 · ${t.total_nodes} 节点</td>
      <td>${t.steps.toLocaleString("zh-CN")}</td>
      <td>${fmt(Math.min(...t.stage_dt), 4)}</td>
      <td>${fmt(e.end_time || t.time_reached, 1)}</td>
      <td>${e.computed ? fmtErr(e.max_abs) : "未算出"}</td>
      <td>${e.computed ? fmtErr(e.l2) : "未算出"}</td>
      <td>${e.computed ? (e.rel_max * 100).toFixed(2) + "%" : "–"}</td>
    </tr>`;
  };
  $("sine-table").innerHTML = `<table class="data-table">
    <thead><tr><th>档位</th><th>网格</th><th>步数</th><th>Δt (s)</th><th>同一终点 (s)</th><th>最大误差 (°C)</th><th>L2 误差 (°C)</th><th>相对振幅</th></tr></thead>
    <tbody>${rowHtml(c16, "粗档 16")}${rowHtml(c32, "细档 32")}</tbody>
  </table>`;

  const ana = c32.profile_T_analytic || [];
  chartFor("chart-sine").setSpec({
    xLabel: "距端面位置 x (mm)",
    yLabel: "温度 T (°C)",
    series: [
      { name: "16 格数值解", color: COLORS.coarse, points: c16.profile_x.map((x, i) => [x * 1000, c16.profile_T[i]]), width: 2 },
      { name: "32 格数值解", color: COLORS.fine, points: c32.profile_x.map((x, i) => [x * 1000, c32.profile_T[i]]), width: 2 },
      { name: "解析解（同一终点）", color: COLORS.analytic, points: ana.map((t, i) => [c32.profile_x[i] * 1000, t]), width: 2.2, dash: [7, 4] },
    ],
    xFmt: (v) => fmt(v, 0),
    yFmt: (v) => fmt(v, 1),
  });
  $("legend-sine").innerHTML = legendHtml([
    { name: "16 格数值解", color: COLORS.coarse },
    { name: "32 格数值解", color: COLORS.fine },
    { name: "解析解 T₀+A·sin(πx/L)·exp(−απ²t/L²)", color: COLORS.analytic, dash: true },
  ]);
}

/* ---------------- boot ---------------- */

async function boot() {
  document.querySelectorAll(".sample-tab").forEach((b) => {
    b.addEventListener("click", () => loadSample(b.dataset.sample));
  });
  $("trial-form").addEventListener("submit", runSolve);
  $("reset-btn").addEventListener("click", () => loadSample(currentSample));
  $("add-stage").addEventListener("click", () => addScheduleRow({ temp: 300, duration: 600, label: "" }));
  $("material-pair").addEventListener("change", (e) => renderPairMaterials(e.target.value));
  $("trial-form").addEventListener("input", (e) => {
    if (e.target && e.target.matches("input")) $("form-error").hidden = true;
  });

  try {
    const resp = await fetch("/api/defaults");
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    DEFAULTS = await resp.json();
    populateMaterialSelect();
    loadSample("pulse");
  } catch (err) {
    showApiError("加载默认配置失败：" + err.message);
  }
}

// The script is at the end of <body> in real pages, but readyState handling
// also makes the boot robust in script-loaders that execute after DCL.
if (document.readyState === "loading") {
  window.addEventListener("DOMContentLoaded", boot);
} else {
  boot();
}
