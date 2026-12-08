/* jsdom smoke test for the Flask trial page frontend.
 *
 * Boots the Flask app on a spare port, loads the real / page with jsdom
 * (executing /static/app.js), stubs the 2D canvas with a no-op proxy, and
 * drives the UI: auto inverse run -> peak interval + polygon -> add/remove
 * reading -> validation -> pulse forward -> cap incomplete -> sine verdict.
 *
 * Run:  NODE_PATH=/tmp/jsdom-smoke/node_modules node scripts/jsdom_smoke.js
 */
"use strict";

const path = require("path");
const { spawn } = require("child_process");

let JSDOM, VirtualConsole;
try {
  ({ JSDOM, VirtualConsole } = require("jsdom"));
} catch (e) {
  console.error("jsdom not resolvable; set NODE_PATH to the jsdom install:", e.message);
  process.exit(2);
}

const ROOT = path.resolve(__dirname, "..");
const PORT = 8123;
const BASE = `http://127.0.0.1:${PORT}`;

let checks = 0;
let failures = 0;
function check(cond, msg) {
  checks += 1;
  console.log((cond ? "[PASS] " : "[FAIL] ") + msg);
  if (!cond) failures += 1;
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function waitFor(fn, timeoutMs, label) {
  const t0 = Date.now();
  let lastErr = null;
  while (Date.now() - t0 < timeoutMs) {
    try {
      if (fn()) return true;
    } catch (e) {
      lastErr = e;
    }
    await sleep(150);
  }
  throw new Error(`timeout waiting for ${label}${lastErr ? ": " + lastErr.message : ""}`);
}

async function waitHealth() {
  const t0 = Date.now();
  while (Date.now() - t0 < 40000) {
    try {
      const r = await fetch(`${BASE}/api/health`);
      if (r.ok) return;
    } catch (_) { /* server still starting */ }
    await sleep(300);
  }
  throw new Error("Flask server did not become healthy");
}

function startServer() {
  const srv = spawn("python3", [path.join(ROOT, "app", "server.py")], {
    cwd: ROOT,
    env: {
      ...process.env,
      PYTHONUSERBASE: "/tmp/pyuser", // user-site Flask in this sandbox
      HEAT_SOLVER_BIN: path.join(ROOT, "solver", "build", "heat_solver"),
      PORT: String(PORT),
    },
    stdio: ["ignore", "pipe", "pipe"],
  });
  let log = "";
  srv.stdout.on("data", (d) => { log += d.toString(); });
  srv.stderr.on("data", (d) => { log += d.toString(); });
  srv.on("exit", (code) => { if (code !== 0 && code !== null) console.error("server exited", code, log.slice(-2000)); });
  return { srv, getLog: () => log };
}

async function main() {
  const { srv, getLog } = startServer();
  let dom = null;
  try {
    await waitHealth();
    console.log("[info] Flask healthy at", BASE);

    const jsErrors = [];
    const vc = new VirtualConsole();
    vc.on("jsdomError", (e) => jsErrors.push("jsdomError: " + (e.stack || e.message)));
    vc.on("error", (...a) => jsErrors.push("console.error: " + a.map(String).join(" ")));

    dom = await JSDOM.fromURL(`${BASE}/`, {
      runScripts: "dangerously",
      resources: "usable",
      virtualConsole: vc,
      beforeParse(window) {
        window.fetch = (input, init) => {
          const url = typeof input === "string"
            ? new window.URL(input, window.location.href).href
            : input;
          return globalThis.fetch(url, init);
        };
        window.addEventListener("error", (e) =>
          jsErrors.push("window.error: " + (e.error && e.error.stack ? e.error.stack : e.message)));
        // Absorbing 2D-canvas proxy: the chart logic only issues draw calls.
        window.HTMLCanvasElement.prototype.getContext = function (type) {
          if (type !== "2d") return null;
          const noop = () => undefined;
          return new Proxy({}, {
            get(_t, prop) {
              if (prop === "measureText") return () => ({ width: 10 });
              return noop;
            },
            set() { return true; },
          });
        };
      },
    });
    const doc = dom.window.document;

    // ---- initial auto-run (inverse headline sample) ----
    await waitFor(() => doc.querySelectorAll("#tier-cards .tier-card").length === 2, 40000, "two inverse tier cards");
    check(doc.querySelectorAll("#tier-cards .tier-card").length === 2, "auto inverse run renders two tier cards");
    check(doc.getElementById("inverse-results").hidden === false, "inverse result panel visible");
    check(doc.getElementById("composite-results").style.display === "none", "composite panel hidden on inverse");
    const pills = [...doc.querySelectorAll("#tier-cards .status-pill")].map((p) => p.textContent.trim());
    check(pills.every((t) => t.includes("可行")), `both inverse pills feasible (got ${JSON.stringify(pills)})`);
    check(doc.getElementById("api-error").hidden === true, "no API error banner");

    // Peak interval table + reference comparison.
    const summaryText = doc.getElementById("inverse-summary-body").textContent;
    check(summaryText.includes("641.23") && summaryText.includes("658.62"),
      "summary shows reference interval 641.23..658.62");
    check(summaryText.includes("640.84") && summaryText.includes("658.13"),
      `summary shows fine interval ~640.84..658.13 (${summaryText.replace(/\s+/g, " ").slice(0, 160)}...)`);
    check(summaryText.includes("均不超过 1 ℃") || summaryText.includes("小于"),
      "summary states fine errors within 1 C and smaller than coarse");
    check(doc.querySelectorAll("#inverse-summary-body table.data-table tbody tr").length === 2,
      "inverse summary table has two tier rows");
    check(doc.querySelectorAll("#legend-polygon .legend-item").length === 4,
      "polygon legend has 4 items (box, coarse, fine, diagonal)");
    check(doc.querySelectorAll("#inverse-readings-body table tbody tr").length === 2,
      "readings table echoes the two input readings");
    check(doc.querySelectorAll("#reading-rows tr").length === 2, "reading form has two editable rows");
    check(doc.getElementById("reading-count").textContent === "2", "reading counter shows 2");

    // Duration summary computes the tail.
    check(doc.getElementById("inv-duration-total").textContent === "1800", "two-stage total shows 1800 s");
    check(doc.getElementById("inv-tail-duration").textContent === "6000", "room-temp tail shows 6000 s");

    // ---- add then remove a reading row ----
    const before = doc.querySelectorAll("#reading-rows tr").length;
    doc.getElementById("add-reading").click();
    check(doc.querySelectorAll("#reading-rows tr").length === before + 1, "add-reading adds one row");
    check(doc.getElementById("reading-count").textContent === String(before + 1), "counter increments");
    doc.querySelector("#reading-rows tr:last-child .btn-del").click();
    check(doc.querySelectorAll("#reading-rows tr").length === before, "delete-reading removes the row");

    // ---- validation: durations over 7800 s -> form error, no request success ----
    doc.getElementById("inv-d1").value = "5000";
    doc.getElementById("inv-d2").value = "4000";
    doc.getElementById("inv-d1").dispatchEvent(new dom.window.Event("input", { bubbles: true }));
    check(doc.getElementById("inv-duration-total").style.color === "var(--bad)",
      "over-budget total duration turns red");
    const form = doc.getElementById("trial-form");
    if (typeof form.requestSubmit === "function") form.requestSubmit();
    else form.dispatchEvent(new dom.window.Event("submit", { bubbles: true, cancelable: true }));
    await waitFor(() => doc.getElementById("form-error").hidden === false, 5000, "form error banner");
    check(doc.getElementById("form-error").textContent.includes("7800"),
      `over-budget durations blocked with Chinese error (${doc.getElementById("form-error").textContent})`);
    // Restore valid durations.
    doc.getElementById("inv-d1").value = "600";
    doc.getElementById("inv-d2").value = "1200";
    doc.getElementById("inv-d1").dispatchEvent(new dom.window.Event("input", { bubbles: true }));

    // ---- switch to pulse (forward composite) ----
    doc.querySelector('.sample-tab[data-sample="pulse"]').click();
    await waitFor(() => doc.querySelectorAll("#comparison-body table.data-table tbody tr").length === 2,
      40000, "pulse comparison rows");
    check(doc.getElementById("inverse-results").hidden === true, "inverse panel hidden on pulse");
    const cmpText = doc.getElementById("comparison-body").textContent;
    check(cmpText.includes("越限") && cmpText.includes("113.8"), "pulse comparison marks exceedance + peak 113.8");
    check(doc.querySelectorAll("#schedule-rows tr").length === 4, "pulse schedule has 4 rows");

    // Tighten coarse cap -> incomplete notice.
    const cap16 = doc.getElementById("cap16");
    cap16.value = "10";
    cap16.dispatchEvent(new dom.window.Event("input", { bubbles: true }));
    if (typeof form.requestSubmit === "function") form.requestSubmit();
    else form.dispatchEvent(new dom.window.Event("submit", { bubbles: true, cancelable: true }));
    await waitFor(() => doc.querySelector("#comparison-body .compare-notice"), 40000, "incomplete notice");
    const incompletePills = [...doc.querySelectorAll("#tier-cards .status-pill")]
      .filter((p) => p.classList.contains("incomplete")).length;
    check(incompletePills === 1, "only the 16-grid tier is incomplete with cap=10");
    check(doc.getElementById("comparison-body").textContent.includes("两档未全部算完"),
      "comparison withheld notice shown");

    // ---- switch to sine sample ----
    doc.querySelector('.sample-tab[data-sample="sine"]').click();
    await waitFor(() => {
      const b = doc.querySelector("#sine-verdict .verdict-banner");
      return b && b.classList.contains("pass");
    }, 40000, "sine convergence pass banner");
    const verdict = doc.getElementById("sine-verdict").textContent;
    check(verdict.includes("细档误差下降"), "sine verdict states fine error decreased");
    check(verdict.includes("0.1587") && verdict.includes("0.0398"),
      "sine verdict shows reference errors");
    check(doc.querySelectorAll("#sine-table table tbody tr").length === 2, "sine table has two rows");

    // ---- back to inverse: still renders correctly ----
    doc.querySelector('.sample-tab[data-sample="inverse"]').click();
    await waitFor(() => doc.querySelectorAll("#inverse-summary-body table.data-table tbody tr").length === 2,
      40000, "return to inverse renders again");
    check(doc.getElementById("inverse-summary-body").textContent.includes("641.23"),
      "inverse reference interval present after tab round-trip");

    await sleep(500);
    check(jsErrors.length === 0, `no uncaught JS errors (${jsErrors.length})`);
    if (jsErrors.length) console.log(jsErrors.join("\n"));

    dom.window.close();
  } catch (e) {
    failures += 1;
    console.error("[FATAL]", e.stack || e.message);
    if (dom) {
      const d = dom.window.document;
      console.error("[diag-dom] form-error:", d.getElementById("form-error")?.textContent);
      console.error("[diag-dom] api-error:", d.getElementById("api-error")?.textContent?.slice(0, 500));
      console.error("[diag-dom] pills:", [...d.querySelectorAll("#tier-cards .status-pill")].map((p) => p.textContent.trim()));
      console.error("[diag-dom] inverse-body head:", d.getElementById("inverse-summary-body")?.textContent?.slice(0, 300));
    }
    console.error("---- server log tail ----\n" + getLog().slice(-3000));
  } finally {
    srv.kill("SIGTERM");
    await sleep(300);
    process.exit(failures ? 1 : 0);
  }
}

main();
