/* jsdom smoke test for the Flask trial page frontend.
 *
 * Boots the Flask app on a spare port, loads the real / page with jsdom
 * (executing /static/app.js), stubs the 2D canvas with a no-op proxy, and
 * drives the UI: auto pulse run -> comparison -> sine tab convergence ->
 * tight cap -> incomplete rendering -> add-stage.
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
      HOME: "/tmp/pyhome", // user-site Flask in this sandbox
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
        // jsdom has no fetch of its own in this setup; bridge to Node's fetch
        // but resolve the app's relative URLs against the page origin.
        window.fetch = (input, init) => {
          const url = typeof input === "string"
            ? new window.URL(input, window.location.href).href
            : input;
          return globalThis.fetch(url, init);
        };
        window.addEventListener("error", (e) =>
          jsErrors.push("window.error: " + (e.error && e.error.stack ? e.error.stack : e.message)));
        // jsdom has no 2D canvas implementation; the chart code only issues
        // drawing calls, so a absorbing proxy is enough for DOM logic tests.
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

    // ---- initial auto-run (pulse) ----
    await waitFor(() => doc.querySelectorAll("#tier-cards .tier-card").length === 2, 40000, "two tier cards");
    check(doc.querySelectorAll("#tier-cards .tier-card").length === 2, "auto-run renders two tier cards");
    const pills = [...doc.querySelectorAll("#tier-cards .status-pill")].map((p) => p.textContent.trim());
    check(pills.every((t) => t === "已完成"), `both tier pills 已完成 (got ${JSON.stringify(pills)})`);
    check(doc.getElementById("api-error").hidden === true, "no API error banner");
    check(doc.querySelectorAll("#comparison-body table.data-table tbody tr").length === 2,
      "comparison table has two tier rows");
    const cmpText = doc.getElementById("comparison-body").textContent;
    check(cmpText.includes("越限") && cmpText.includes("首次"), "comparison marks exceedance + first time");
    check(cmpText.includes("113.8"), "comparison shows peak ~113.8 C");
    check(doc.getElementById("legend-history").children.length === 4, "history legend has 4 items");
    check(doc.getElementById("legend-profile").children.length === 3, "profile legend has 3 items");
    check(doc.querySelectorAll("#schedule-rows tr").length === 4, "pulse schedule has 4 editable rows");
    check(doc.getElementById("schedule-total").textContent === "7800", "schedule total computes 7800 s");

    // ---- tighten the coarse cap and submit the form (jsdom does not fire
    //      submit on button.click(); requestSubmit dispatches the same event
    //      a real browser fires when the primary submit button is activated) ----
    const cap16 = doc.getElementById("cap16");
    cap16.value = "10";
    cap16.dispatchEvent(new dom.window.Event("input", { bubbles: true }));
    const form = doc.getElementById("trial-form");
    // jsdom does not activate submit on button.click(); requestSubmit dispatches
    // the same cancelable submit event a real browser fires on button activation.
    if (typeof form.requestSubmit === "function") form.requestSubmit();
    else form.dispatchEvent(new dom.window.Event("submit", { bubbles: true, cancelable: true }));
    await waitFor(() => doc.querySelector("#comparison-body .compare-notice"), 40000, "incomplete comparison notice");
    const incompletePills = [...doc.querySelectorAll("#tier-cards .status-pill")]
      .filter((p) => p.classList.contains("incomplete")).length;
    check(incompletePills === 1, "only the 16-grid tier is incomplete with cap=10");
    const notice = doc.getElementById("comparison-body").textContent;
    check(notice.includes("两档未全部算完"), "comparison withheld notice shown");
    const firstCard = doc.querySelector("#tier-cards .tier-card");
    check(firstCard.textContent.includes("未完成"), "first tier card marks 未完成");
    check(doc.querySelectorAll("#tier-cards .tier-card")[0].textContent.includes("10"),
      "coarse card reports the 10 executed steps");

    // ---- add a schedule stage ----
    const rowsBefore = doc.querySelectorAll("#schedule-rows tr").length;
    doc.getElementById("add-stage").click();
    check(doc.querySelectorAll("#schedule-rows tr").length === rowsBefore + 1, "add-stage adds one editable row");

    // ---- switch to sine sample ----
    doc.querySelector('.sample-tab[data-sample="sine"]').click();
    await waitFor(() => {
      const b = doc.querySelector("#sine-verdict .verdict-banner");
      return b && b.classList.contains("pass");
    }, 40000, "sine convergence pass banner");
    const verdict = doc.getElementById("sine-verdict").textContent;
    check(verdict.includes("细档误差下降"), "sine verdict states fine-grid error decreased");
    check(verdict.includes("0.1587") && verdict.includes("0.0398"),
      `sine verdict shows reference errors (${verdict.replace(/\s+/g, " ").slice(0, 120)}...)`);
    check(doc.querySelectorAll("#sine-table table tbody tr").length === 2, "sine error table has two rows");
    const sineRowText = doc.getElementById("sine-table").textContent;
    check(sineRowText.includes("1800") && sineRowText.includes("53") && sineRowText.includes("211"),
      "sine table shows endpoint and step counts 53/211");
    check(doc.getElementById("legend-sine").children.length === 3, "sine legend has 3 series");

    // ---- any JS errors? ----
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
      console.error("[diag-dom] comparison-body head:", d.getElementById("comparison-body")?.textContent?.slice(0, 300));
    }
    console.error("---- server log tail ----\n" + getLog().slice(-3000));
  } finally {
    srv.kill("SIGTERM");
    await sleep(300);
    process.exit(failures ? 1 : 0);
  }
}

main();
