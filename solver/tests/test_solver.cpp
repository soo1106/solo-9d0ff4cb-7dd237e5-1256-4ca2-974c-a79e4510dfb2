// ASan/UBSan test harness for the heat solver core (inverse-focused).
// Build (see Makefile target `make test`):
//   g++ -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
//       -I src tests/test_solver.cpp src/heat.cpp -o build/heat_test_asan
#include <cmath>
#include <iostream>
#include <limits>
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

static void pushDefaultBoard(SolveConfig& c) {
    c.materials.push_back(Material{"硅酸铝纤维板", 0.08, 260.0, 1050.0, 0.14});
    c.materials.push_back(Material{"岩棉保温板", 0.12, 120.0, 900.0, 0.05});
}

static SolveConfig inverseConfig(long long cap16, long long cap32) {
    SolveConfig c;
    c.case_type = "inverse";
    c.room_temp = 25.0;
    pushDefaultBoard(c);
    c.inverse.stage1_duration = 600.0;
    c.inverse.stage2_duration = 1200.0;
    c.inverse.temp_min = 25.0;
    c.inverse.temp_max = 800.0;
    c.inverse.horizon = 7800.0;
    c.inverse.readings.push_back(Reading{1800.0, 73.02, 0.30});
    c.inverse.readings.push_back(Reading{3600.0, 104.87, 0.30});
    c.tiers.push_back(TierConfig{"coarse16", 16, cap16});
    c.tiers.push_back(TierConfig{"fine32", 32, cap32});
    return c;
}

static SolveConfig sineConfig(long long cap16, long long cap32) {
    SolveConfig c;
    c.case_type = "sine";
    c.room_temp = 25.0;
    c.materials.push_back(Material{"硅酸铝纤维板", 0.10, 260.0, 1050.0, 0.14});
    c.sine_amplitude = 80.0;
    c.sine_end_time = 1800.0;
    c.tiers.push_back(TierConfig{"coarse16", 16, cap16});
    c.tiers.push_back(TierConfig{"fine32", 32, cap32});
    return c;
}

int main() {
    // =====================================================================
    // 1. Inverse headline sample: 600/1200 s, two interlayer readings.
    // =====================================================================
    {
        SolveResult r = solve(inverseConfig(2000, 8000));
        CHECK(r.ok, "inverse: envelope ok");
        CHECK(r.case_type == "inverse", "inverse: case type round-trips");
        CHECK(r.inverse_tiers.size() == 2, "inverse: two tiers produced");
        CHECK(r.tiers.empty(), "inverse: forward tier array left empty");
        const InverseTier& c16 = r.inverse_tiers[0];
        const InverseTier& c32 = r.inverse_tiers[1];
        CHECK(c16.cells_per_layer == 16 && c32.cells_per_layer == 32,
              "inverse: tier resolutions 16/32");
        CHECK(c16.status == "ok" && c32.status == "ok",
              "inverse: both tiers status ok");
        CHECK(c16.feasible && c32.feasible, "inverse: feasible polygon found");
        CHECK(!c16.step_capped && !c32.step_capped, "inverse: no step cap");
        std::cout << "  coarse peak [" << c16.peak_lower << ", "
                  << c16.peak_upper << "]\n";
        std::cout << "  fine   peak [" << c32.peak_lower << ", "
                  << c32.peak_upper << "]\n";

        // Reference interval 641.23..658.62 is the fine-grid converged limit.
        const double refLo = 641.23, refHi = 658.62;
        const double e16lo = std::abs(c16.peak_lower - refLo);
        const double e16hi = std::abs(c16.peak_upper - refHi);
        const double e32lo = std::abs(c32.peak_lower - refLo);
        const double e32hi = std::abs(c32.peak_upper - refHi);
        std::cout << "  endpoint errors coarse=(" << e16lo << ", " << e16hi
                  << ") fine=(" << e32lo << ", " << e32hi << ")\n";
        CHECK(e32lo <= 1.0 && e32hi <= 1.0,
              "inverse fine tier within 1 C of reference 641.23..658.62");
        CHECK(e32lo < e16lo && e32hi < e16hi,
              "inverse: fine tier beats coarse at BOTH interval ends");
        CHECK(c16.peak_lower >= 25.0 && c16.peak_upper <= 800.0,
              "inverse: interval inside the 25..800 C stage box");
        CHECK(c16.peak_lower <= c16.peak_upper &&
                  c32.peak_lower <= c32.peak_upper,
              "inverse: interval orientation lower <= upper");

        // Stage-2 temperature is the lower peak; peak bounds follow stage 1.
        CHECK(c16.t2_upper < c16.t1_lower,
              "inverse: stage 2 is the cooler stage (peak set by stage 1)");
        CHECK(std::abs(c16.peak_lower - c16.t1_lower) < 1e-9 &&
                  std::abs(c16.peak_upper - c16.t1_upper) < 1e-9,
              "inverse: peak equals the stage-1 extrema when T1 dominates");

        // Feasible polygon is convex, closed, inside the box, non-degenerate.
        for (const InverseTier& t : r.inverse_tiers) {
            CHECK(t.polygon.size() >= 3, "inverse: polygon has >=3 vertices");
            for (const Point2& p : t.polygon) {
                CHECK(p.x >= 25.0 - 1e-7 && p.x <= 800.0 + 1e-7 &&
                              p.y >= 25.0 - 1e-7 && p.y <= 800.0 + 1e-7,
                      "inverse: polygon vertex inside temperature box");
            }
            CHECK(t.steps_per_run > 0 && t.steps_per_run <= t.max_steps,
                  "inverse: coefficient runs respect step budget");
            CHECK(t.elapsed_ms >= 0.0, "inverse: timing recorded");
        }
        // Fine grid uses more (smaller) steps than coarse.
        CHECK(c32.steps_per_run > c16.steps_per_run,
              "inverse: fine grid needs more steps than coarse");
    }

    // =====================================================================
    // 2. Incompatible readings -> empty interval + Chinese notice, both tiers.
    // =====================================================================
    {
        SolveConfig c = inverseConfig(2000, 8000);
        c.inverse.readings[1].temp = 200.0;  // impossible with the 73-ish one
        SolveResult r = solve(c);
        CHECK(r.ok, "inverse-infeasible: envelope still ok");
        for (const InverseTier& t : r.inverse_tiers) {
            CHECK(!t.feasible && t.status == "infeasible",
                  "inverse-infeasible: marked infeasible");
            CHECK(!std::isfinite(t.peak_lower) && !std::isfinite(t.peak_upper),
                  "inverse-infeasible: interval left empty (NaN -> JSON null)");
            CHECK(t.polygon.empty(), "inverse-infeasible: no polygon emitted");
            CHECK(!t.message.empty(), "inverse-infeasible: Chinese notice present");
        }
        std::string json = resultToJson(r, false);
        minijson::Value root = minijson::parse(json);
        const minijson::Value* tiers = root.find("inverse_tiers");
        CHECK(tiers && tiers->array.size() == 2,
              "inverse-infeasible: JSON round trip keeps two tiers");
        const minijson::Value& t0 = tiers->array[0];
        const minijson::Value* plo = t0.find("peak_lower");
        CHECK(plo && plo->isNull(),
              "inverse-infeasible: empty interval serializes as null");
        CHECK(json.find("infeasible") != std::string::npos,
              "inverse-infeasible: status serialized");
    }

    // =====================================================================
    // 3. Step budget exhausted with a reading still unreached -> empty.
    // =====================================================================
    {
        SolveConfig c = inverseConfig(2000, 200);  // fine tier capped at 200
        SolveResult r = solve(c);
        CHECK(r.ok, "inverse-cap: envelope ok");
        const InverseTier& c16 = r.inverse_tiers[0];
        const InverseTier& c32 = r.inverse_tiers[1];
        CHECK(c16.status == "ok" && c16.feasible,
              "inverse-cap: coarse tier unaffected");
        CHECK(c32.status == "step_cap" && c32.step_capped && !c32.feasible,
              "inverse-cap: fine tier reports step cap");
        CHECK(!std::isfinite(c32.peak_lower) && !std::isfinite(c32.peak_upper),
              "inverse-cap: interval left empty");
        CHECK(c32.steps_per_run == 200,
              "inverse-cap: exactly the budgeted steps ran");
        CHECK(c32.time_reached < 1800.0,
              "inverse-cap: stopped before the first reading time");
        CHECK(!c32.message.empty(), "inverse-cap: Chinese notice present");

        // Budget large enough to reach all readings -> completes.
        SolveConfig c2 = inverseConfig(2000, 8000);
        SolveResult r2 = solve(c2);
        CHECK(r2.inverse_tiers[1].status == "ok",
              "inverse-cap: full budget restores the interval");
        CHECK(r2.inverse_tiers[1].time_reached >= 7800.0 - 1e-6,
              "inverse-cap: full run reaches the 7800 s horizon");
    }

    // =====================================================================
    // 4. Stress-shape workload: 512 uniform 25 +/- 0.30 readings, 0..7800 s.
    // =====================================================================
    {
        SolveConfig c = inverseConfig(2000, 8000);
        c.inverse.readings.clear();
        for (int i = 0; i < 512; ++i)
            c.inverse.readings.push_back(
                Reading{i * 7800.0 / 511.0, 25.0, 0.30});
        SolveResult first = solve(c);
        CHECK(first.ok && first.inverse_tiers[1].status == "ok",
              "inverse-512: 512 readings solve successfully");
        const InverseTier& f = first.inverse_tiers[1];
        // Room-temperature readings force both stages to stay near room.
        CHECK(f.peak_lower == 25.0,
              "inverse-512: lower peak bound is room temperature 25 C");
        CHECK(f.peak_upper >= 25.0 && f.peak_upper < 60.0,
              "inverse-512: upper peak stays small under 25 +/- 0.30 readings");
        CHECK(f.polygon.size() >= 3, "inverse-512: polygon still well formed");
        // Determinism: 5 repeated in-process solves give identical intervals.
        for (int k = 0; k < 5; ++k) {
            SolveResult r = solve(c);
            const InverseTier& t = r.inverse_tiers[1];
            CHECK(t.status == "ok" &&
                          std::abs(t.peak_lower - f.peak_lower) < 1e-12 &&
                          std::abs(t.peak_upper - f.peak_upper) < 1e-12 &&
                          t.steps_per_run == f.steps_per_run,
                  "inverse-512: repeated solve identical (deterministic)");
        }
    }

    // =====================================================================
    // 5. Validation failures return ok=false with Chinese errors.
    // =====================================================================
    {
        SolveConfig c = inverseConfig(2000, 8000);
        c.inverse.readings.clear();  // no readings
        CHECK(!solve(c).ok, "inverse-validate: empty readings rejected");

        SolveConfig c2 = inverseConfig(2000, 8000);
        c2.inverse.readings.push_back(Reading{7801.0, 30.0, 0.1});
        CHECK(!solve(c2).ok, "inverse-validate: reading past 7800 s rejected");

        SolveConfig c3 = inverseConfig(2000, 8000);
        c3.inverse.readings[0].tol = -0.1;
        CHECK(!solve(c3).ok, "inverse-validate: negative tolerance rejected");

        SolveConfig c4 = inverseConfig(2000, 8000);
        c4.inverse.stage1_duration = 4000.0;
        c4.inverse.stage2_duration = 4000.0;
        CHECK(!solve(c4).ok, "inverse-validate: durations over 7800 s rejected");

        SolveConfig c5 = inverseConfig(2000, 8000);
        c5.tiers[1].cells_per_layer = 0;
        CHECK(!solve(c5).ok, "inverse-validate: bad grid rejected");

        SolveConfig c6 = inverseConfig(2000, 8000);
        c6.inverse.readings.resize(513, Reading{100.0, 30.0, 0.1});
        CHECK(!solve(c6).ok, "inverse-validate: >512 readings rejected");
    }

    // =====================================================================
    // 6. Inverse JSON config parsing (raw + \u-escaped Chinese material name).
    // =====================================================================
    {
        std::string req = R"({"case_type":"inverse","room_temp":25,
          "materials":[{"name":"A","thickness":0.08,"rho":260,"cp":1050,"k":0.14},
                       {"name":"B","thickness":0.12,"rho":120,"cp":900,"k":0.05}],
          "inverse":{"stage1_duration":600,"stage2_duration":1200,
                     "temp_min":25,"temp_max":800,"horizon":7800,
                     "readings":[{"time":1800,"temp":73.02,"tol":0.3},
                                 {"time":3600,"temp":104.87,"tol":0.3}]},
          "tiers":[{"id":"a","cells_per_layer":16,"max_steps":2000},
                   {"id":"b","cells_per_layer":32,"max_steps":8000}]})";
        std::string err;
        SolveConfig parsed = configFromJson(req, err);
        CHECK(err.empty() && parsed.case_type == "inverse" &&
                      parsed.inverse.readings.size() == 2 &&
                      parsed.inverse.stage1_duration == 600.0,
              "inverse-json: request parses with readings");
        SolveResult r = solve(parsed);
        CHECK(r.ok && r.inverse_tiers[1].status == "ok",
              "inverse-json: parsed request solves");

        std::string esc = "{\"case_type\":\"inverse\",\"room_temp\":25,"
                          "\"materials\":[{\"name\":\"\\u9694\\u70ed\\u5c42\","
                          "\"thickness\":0.08,\"rho\":260,\"cp\":1050,\"k\":0.14},"
                          "{\"name\":\"B\",\"thickness\":0.12,\"rho\":120,\"cp\":900,\"k\":0.05}],"
                          "\"inverse\":{\"stage1_duration\":600,\"stage2_duration\":1200,"
                          "\"readings\":[{\"time\":1800,\"temp\":73.02,\"tol\":0.3},"
                          "{\"time\":3600,\"temp\":104.87,\"tol\":0.3}]},"
                          "\"tiers\":[{\"id\":\"x\",\"cells_per_layer\":16,\"max_steps\":9999},"
                          "{\"id\":\"y\",\"cells_per_layer\":32,\"max_steps\":9999}]}";
        SolveConfig c3 = configFromJson(esc, err);
        CHECK(err.empty() &&
                      c3.materials[0].name == "\xe9\x9a\x94\xe7\x83\xad\xe5\xb1\x82",
              "inverse-json: \\uXXXX escapes decode to UTF-8");
    }

    // =====================================================================
    // 7. Regression: the forward FTCS engine still passes its sine checks.
    // =====================================================================
    {
        SolveResult r = solve(sineConfig(20000, 80000));
        CHECK(r.ok, "sine: solve envelope ok");
        CHECK(r.sine_convergence.available && r.sine_convergence.passed,
              "sine: fine-grid convergence still passes");
        CHECK(r.tiers[0].sine.max_abs < 1.0 && r.tiers[1].sine.max_abs < 0.15,
              "sine: error magnitudes unchanged");
        CHECK(std::abs(r.tiers[0].time_reached - 1800.0) < 1e-6,
              "sine: reaches endpoint exactly");
    }

    // =====================================================================
    // 8. Regression: forward composite engine + interface FV balance.
    // =====================================================================
    {
        SolveConfig p;
        p.case_type = "composite";
        p.room_temp = 25.0;
        p.interlayer_limit = 100.0;
        pushDefaultBoard(p);
        p.schedule.push_back(Stage{650.0, 600.0});
        p.schedule.push_back(Stage{380.0, 1200.0});
        p.schedule.push_back(Stage{120.0, 2400.0});
        p.schedule.push_back(Stage{25.0, 3600.0});
        p.tiers.push_back(TierConfig{"coarse16", 16, 2000});
        p.tiers.push_back(TierConfig{"fine32", 32, 8000});
        SolveResult r = solve(p);
        CHECK(r.ok && r.comparison.both_completed,
              "pulse: forward composite path still works");
        for (const TierResult& t : r.tiers) {
            CHECK(t.completed && std::abs(t.time_reached - 7800.0) < 1e-6,
                  "pulse: reaches 7800 s");
            double bal = t.interlayer.q_in_left_last +
                         t.interlayer.q_in_right_last -
                         t.interlayer.interface_storage_rate;
            double scale =
                std::max(1.0, std::abs(t.interlayer.interface_storage_rate));
            CHECK(std::abs(bal) < 1e-8 * scale,
                  "pulse: interface FV balance still closes");
        }
    }

    std::cout << "\n==== ASan test: " << g_checks << " checks, " << g_failures
              << " failures ====\n";
    return g_failures == 0 ? 0 : 1;
}
