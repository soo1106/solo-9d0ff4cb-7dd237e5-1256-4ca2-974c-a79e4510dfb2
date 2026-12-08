// ASan/UBSan test harness for the heat solver core.
// Build (see Makefile target `make test`):
//   g++ -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
//       -I src tests/test_solver.cpp src/heat.cpp -o build/heat_test_asan
#include <cmath>
#include <iostream>
#include <string>

#include "../src/heat.hpp"
#include "../src/minijson.hpp"

using namespace heat;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond, msg)                                                          \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(cond)) {                                                            \
            ++g_failures;                                                         \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":"             \
                      << __LINE__ << ")\n";                                       \
        } else {                                                                  \
            std::cout << "[ok] " << msg << '\n';                                  \
        }                                                                         \
    } while (0)

static SolveConfig pulseConfig(long long cap16, long long cap32) {
    SolveConfig c;
    c.case_type = "composite";
    c.room_temp = 25.0;
    c.interlayer_limit = 100.0;
    c.materials.push_back(Material{"硅酸铝纤维板", 0.08, 260.0, 1050.0, 0.14});
    c.materials.push_back(Material{"岩棉保温板", 0.12, 120.0, 900.0, 0.05});
    c.schedule.push_back(Stage{650.0, 600.0});
    c.schedule.push_back(Stage{380.0, 1200.0});
    c.schedule.push_back(Stage{120.0, 2400.0});
    c.schedule.push_back(Stage{25.0, 3600.0});
    c.tiers.push_back(TierConfig{"coarse16", 16, cap16});
    c.tiers.push_back(TierConfig{"fine32", 32, cap32});
    return c;
}

static SolveConfig sineConfig(long long cap16, long long cap32, double end = 1800.0) {
    SolveConfig c;
    c.case_type = "sine";
    c.room_temp = 25.0;
    c.materials.push_back(Material{"硅酸铝纤维板", 0.10, 260.0, 1050.0, 0.14});
    c.sine_amplitude = 80.0;
    c.sine_end_time = end;
    c.tiers.push_back(TierConfig{"coarse16", 16, cap16});
    c.tiers.push_back(TierConfig{"fine32", 32, cap32});
    return c;
}

int main() {
    // ---- 1. Sine analytic verification + refinement convergence ----
    {
        SolveResult r = solve(sineConfig(20000, 80000));
        CHECK(r.ok, "sine: solve envelope ok");
        CHECK(r.tiers.size() == 2, "sine: two tiers");
        const TierResult& c16 = r.tiers[0];
        const TierResult& c32 = r.tiers[1];
        CHECK(c16.completed && c32.completed, "sine: both tiers complete");
        CHECK(c16.cells_per_layer == 16 && c32.cells_per_layer == 32,
              "sine: tier resolutions 16/32");
        CHECK(c16.total_nodes == 17 && c32.total_nodes == 33,
              "sine: single layer nodes N+1");
        CHECK(c16.sine.computed && c32.sine.computed, "sine: errors computed");
        std::cout << "  sine maxAbs 16=" << c16.sine.max_abs
                  << " 32=" << c32.sine.max_abs << '\n';
        std::cout << "  sine L2     16=" << c16.sine.l2
                  << " 32=" << c32.sine.l2 << '\n';
        CHECK(c32.sine.max_abs < c16.sine.max_abs,
              "sine: fine-grid max error strictly decreases");
        CHECK(c32.sine.l2 < c16.sine.l2, "sine: fine-grid L2 error strictly decreases");
        CHECK(r.sine_convergence.passed, "sine: convergence verdict passed");
        CHECK(c16.sine.max_abs < 1.0, "sine: coarse max error is O(0.1 C)");
        CHECK(c32.sine.max_abs < 0.15, "sine: fine max error below 0.15 C");
        // Same endpoint for both tiers.
        CHECK(std::abs(c16.sine.end_time - c32.sine.end_time) < 1e-9,
              "sine: same endpoint time for both tiers");
        CHECK(std::abs(c16.time_reached - 1800.0) < 1e-6 &&
                  std::abs(c32.time_reached - 1800.0) < 1e-6,
              "sine: reached exactly t_end");
        // Analytic profile arrays present and same size.
        CHECK(c32.profile_Tan.size() == c32.profile_T.size(),
              "sine: analytic profile length matches");
    }

    // ---- 1b. Sine with tiny caps -> incomplete, no error verdict, JSON ok ----
    {
        SolveResult r = solve(sineConfig(5, 20));
        CHECK(r.ok, "sine-capped: envelope ok");
        CHECK(!r.sine_convergence.available, "sine-capped: convergence unavailable");
        CHECK(r.tiers[0].steps == 5 && !r.tiers[0].completed, "sine-capped 16: 5 steps then incomplete");
        CHECK(r.tiers[1].steps == 20 && !r.tiers[1].completed, "sine-capped 32: 20 steps then incomplete");
        CHECK(!r.tiers[0].sine.computed && !r.tiers[1].sine.computed,
              "sine-capped: analytic errors not claimed before endpoint");
        std::string json = resultToJson(r, false);
        minijson::Value root = minijson::parse(json);  // must serialize/parse cleanly
        CHECK(root.find("ok") && root.find("ok")->boolean_(false), "sine-capped: JSON round trip");
        CHECK(json.find("step_cap") != std::string::npos, "sine-capped: stop reason serialized");
    }

    // ---- 2. Composite pulse: completion, alignment, continuity/conservation ----
    {
        SolveResult r = solve(pulseConfig(2000, 8000));
        CHECK(r.ok, "pulse: solve ok");
        CHECK(r.comparison.both_completed, "pulse: comparison available");
        CHECK(r.tiers.size() == 2, "pulse: two tiers");
        double durSum = 600.0 + 1200.0 + 2400.0 + 3600.0;
        for (const TierResult& t : r.tiers) {
            CHECK(t.completed, ("pulse " + t.id + ": completed").c_str());
            CHECK(t.steps == t.planned_steps,
                  ("pulse " + t.id + ": steps == planned").c_str());
            CHECK(std::abs(t.time_reached - durSum) < 1e-6,
                  ("pulse " + t.id + ": reaches final stage end 7800 s").c_str());
            CHECK(t.total_nodes == 2 * t.cells_per_layer + 1,
                  ("pulse " + t.id + ": shared interface node count 2N+1").c_str());
            CHECK(t.interlayer.has_interface && t.interlayer.node == t.cells_per_layer,
                  ("pulse " + t.id + ": interface is the shared node N").c_str());

            // Switch times must be exact cumulative stage durations.
            bool align = t.stage_end_times.size() == 4;
            double cum = 0.0;
            double durs[4] = {600, 1200, 2400, 3600};
            for (size_t k = 0; k < 4 && align; ++k) {
                cum += durs[k];
                long long n = t.stage_steps_planned[k];
                double dt = t.stage_dt[k];
                CHECK(n >= 1, ("pulse " + t.id + ": stage has >=1 step").c_str());
                CHECK(std::abs(dt * static_cast<double>(n) - durs[k]) < 1e-9,
                      ("pulse " + t.id + ": stage dt*n == duration (switch aligned)").c_str());
                CHECK(std::abs(t.stage_end_times[k] - cum) < 1e-9,
                      ("pulse " + t.id + ": switch time on boundary").c_str());
                // Stability: actual r at the controlling layer stays <= 0.5.
                double dx1 = 0.08 / t.cells_per_layer;
                double alpha1 = 0.14 / (260.0 * 1050.0);
                double rnum = alpha1 * dt / (dx1 * dx1);
                CHECK(rnum <= 0.5 + 1e-12,
                      ("pulse " + t.id + ": FTCS r<=1/2 (r=" +
                       std::to_string(rnum) + ")").c_str());
            }
            CHECK(align, ("pulse " + t.id + ": four stage records").c_str());

            // Interface FV balance closes at the last step.
            double bal = t.interlayer.q_in_left_last + t.interlayer.q_in_right_last -
                         t.interlayer.interface_storage_rate;
            double scale = std::max(1.0, std::abs(t.interlayer.interface_storage_rate));
            CHECK(std::abs(bal) < 1e-8 * scale,
                  ("pulse " + t.id + ": interface flux/storage balance").c_str());

            // Peak rises and is captured; crossing flagged consistently.
            std::cout << "  " << t.id << " steps=" << t.steps
                      << " peak=" << t.interlayer.peak_temp << " C @ "
                      << t.interlayer.peak_time << " s exceeded="
                      << t.interlayer.exceeded << " first="
                      << t.interlayer.first_exceed_time << '\n';
            CHECK(t.interlayer.peak_temp > 25.0 + 1.0,
                  ("pulse " + t.id + ": interlayer heats above room").c_str());
            CHECK(t.interlayer.peak_time >= 0.0 &&
                      t.interlayer.peak_time <= durSum + 1e-6,
                  ("pulse " + t.id + ": peak time within horizon").c_str());
            if (t.interlayer.exceeded) {
                CHECK(t.interlayer.first_exceed_time >= 0.0 &&
                          t.interlayer.first_exceed_time <= durSum,
                      ("pulse " + t.id + ": first exceed time valid").c_str());
                CHECK(t.interlayer.first_exceed_time <= t.interlayer.peak_time + 1e-9,
                      ("pulse " + t.id + ": first exceed precedes peak").c_str());
            }
            // History and profiles populated.
            CHECK(t.hist_t.size() >= 2 && t.hist_t.size() <= 400,
                  ("pulse " + t.id + ": sampled history size sane").c_str());
            CHECK(t.profile_T.size() == static_cast<size_t>(t.total_nodes),
                  ("pulse " + t.id + ": profile length").c_str());
            // Temperature continuity: the shared interface node is one node in
            // the global profile and its value equals the reported interlayer.
            CHECK(std::abs(t.profile_T[t.interlayer.node] - t.interlayer.end_temp) < 1e-12,
                  "interface node value matches profile (temperature continuity)");
        }
        // Grid convergence of the peak: coarse vs fine should be close-ish
        // (both resolve the same physics; difference should be modest).
        double pd = std::abs(r.tiers[0].interlayer.peak_temp -
                             r.tiers[1].interlayer.peak_temp);
        std::cout << "  peak diff 16 vs 32 = " << pd << " C\n";
        CHECK(pd < 5.0, "pulse: peak temperatures agree within 5 C across grids");
    }

    // ---- 3. Step cap -> incomplete, comparison withheld ----
    {
        SolveResult r = solve(pulseConfig(37, 211));
        CHECK(r.ok, "capped: envelope ok");
        CHECK(!r.comparison.both_completed, "capped: comparison not both-complete");
        CHECK(r.tiers[0].steps == 37, "capped coarse: exactly 37 steps executed");
        CHECK(r.tiers[1].steps == 211, "capped fine: exactly 211 steps executed");
        for (const TierResult& t : r.tiers) {
            CHECK(!t.completed && t.stop_reason == "step_cap",
                  ("capped " + t.id + ": incomplete/step_cap").c_str());
            CHECK(t.steps <= t.planned_steps,
                  ("capped " + t.id + ": never exceeds planned steps").c_str());
            CHECK(t.time_reached < 7800.0,
                  ("capped " + t.id + ": stopped before final stage end").c_str());
            // The stop time must still sit on a step boundary (dt * steps in
            // the last stage accumulated exactly); check reported time equals
            // sum of executed stage contributions via stage_done records.
            double rebuilt = 0.0;
            for (size_t k = 0; k < t.stage_steps_done.size(); ++k)
                rebuilt += t.stage_steps_done[k] * t.stage_dt[k];
            CHECK(std::abs(rebuilt - t.time_reached) < 1e-6,
                  ("capped " + t.id + ": reached time is sum of step intervals").c_str());
        }
    }

    // ---- 4. Exact-cap run completes exactly at budget ----
    {
        SolveConfig c = pulseConfig(100000, 100000);
        SolveResult r = solve(c);
        long long planned_coarse = r.tiers[0].planned_steps;
        std::cout << "  coarse planned steps = " << planned_coarse << '\n';
        CHECK(planned_coarse > 0 && planned_coarse < 1000,
              "coarse planned step count in expected range");
        c.tiers[0].max_steps = planned_coarse;  // budget exactly equals need
        SolveResult r2 = solve(c);
        CHECK(r2.tiers[0].completed, "cap exactly equal to planned -> completed");
        CHECK(r2.tiers[0].steps == r2.tiers[0].planned_steps,
              "exact cap: step count equals planned");
        // One step less must be incomplete.
        c.tiers[0].max_steps = planned_coarse - 1;
        SolveResult r3 = solve(c);
        CHECK(!r3.tiers[0].completed && r3.tiers[0].stop_reason == "step_cap",
              "cap one below planned -> incomplete");
    }

    // ---- 5. JSON round trip through the bridge + parser ----
    {
        SolveConfig c = sineConfig(1000, 4000);
        std::string err;
        std::string json = resultToJson(solve(c), false);
        minijson::Value root = minijson::parse(json);
        CHECK(root.find("ok") && root.find("ok")->boolean_(false), "json: envelope ok flag");
        const minijson::Value* tiers = root.find("tiers");
        CHECK(tiers && tiers->type == minijson::Value::Array && tiers->array.size() == 2,
              "json: two tiers serialized");
        const minijson::Value* sc = root.find("sine_convergence");
        CHECK(sc && sc->find("passed") && sc->find("passed")->boolean_(false),
              "json: convergence passed serialized");

        std::string req = R"({"case_type":"composite","room_temp":25,
          "materials":[{"name":"A","thickness":0.05,"rho":200,"cp":1000,"k":0.1},
                       {"name":"B","thickness":0.05,"rho":100,"cp":900,"k":0.05}],
          "schedule":[{"temp":500,"duration":300},{"temp":25,"duration":300}],
          "interlayer_limit":80,"tiers":[{"id":"a","cells_per_layer":16,"max_steps":5000},
                                          {"id":"b","cells_per_layer":32,"max_steps":20000}]})";
        std::string perr;
        SolveConfig c2 = configFromJson(req, perr);
        CHECK(perr.empty() && c2.materials.size() == 2 && c2.schedule.size() == 2,
              "json: config parse (raw UTF-8/ASCII)");
        SolveResult r3 = solve(c2);
        CHECK(r3.ok && r3.comparison.both_completed, "json: parsed config solves");

        // \u escapes + surrogate pair (Chinese name) decoding.
        std::string esc = "{\"case_type\":\"sine\",\"room_temp\":25,"
                          "\"materials\":[{\"name\":\"\\u9694\\u70ed\\u5c42\","
                          "\"thickness\":0.1,\"rho\":260,\"cp\":1050,\"k\":0.14}],"
                          "\"sine_amplitude\":80,\"sine_end_time\":600,"
                          "\"tiers\":[{\"id\":\"x\",\"cells_per_layer\":16,\"max_steps\":9999}]}";
        std::string eerr;
        SolveConfig c3 = configFromJson(esc, eerr);
        CHECK(eerr.empty() && c3.materials[0].name == "\xe9\x9a\x94\xe7\x83\xad\xe5\xb1\x82",
              "json: \\uXXXX escapes decode to UTF-8 (\xe9\x9a\x94...)");
    }

    std::cout << "\n==== ASan test: " << g_checks << " checks, " << g_failures
              << " failures ====\n";
    return g_failures == 0 ? 0 : 1;
}
