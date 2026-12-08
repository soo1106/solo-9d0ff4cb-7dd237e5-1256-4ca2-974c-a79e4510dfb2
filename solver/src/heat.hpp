// 1D transient heat conduction solver for the insulation interlayer trial page.
//
// Physics
// -------
// Piecewise homogeneous layers along x:  rho_i cp_i dT/dt = k_i d2T/dx2.
//   * hot face x=0            : prescribed piecewise-constant schedule T_h(t)
//                                (single-layer sine verification: T=T0)
//   * cold face x=L_total     : fixed at room temperature T0
//   * initial field           : uniform T0 (room temperature)
//   * layer interfaces        : one shared node (temperature continuity) and a
//                               finite-volume energy balance (heat-flux
//                               conservation with the interface half-cells)
//
// Numerics
// --------
// Explicit forward Euler + central differences (FTCS). Each tier uses N cells
// per layer (N=16 or N=32). A global stable dt target is derived from the
// strictest FTCS/interface stability limit with a safety factor; every schedule
// stage is then split into an integer number of equal sub-steps so that every
// temperature switch is exactly on a time-step boundary and each stage keeps
// its own stable dt. A per-tier total step cap stops the run early and marks
// the tier incomplete.
#pragma once

#include <string>
#include <vector>

namespace heat {

struct Material {
    std::string name = "material";
    double thickness = 0.1;   // m
    double rho = 1000.0;      // kg/m^3
    double cp = 1000.0;       // J/(kg K)
    double k = 0.1;            // W/(m K)

    double alpha() const { return k / (rho * cp); }  // m^2/s
};

struct Stage {
    double temp = 0.0;     // hot-face constant temperature for this stage, degC
    double duration = 0.0;  // seconds
};

struct TierConfig {
    std::string id = "tier";
    int cells_per_layer = 16;
    long long max_steps = 100000;  // total step budget for the whole run
};

struct SolveConfig {
    std::string case_type = "composite";  // "composite" | "sine"
    double room_temp = 25.0;              // degC: initial field + cold face
    std::vector<Material> materials;       // composite: 2 preset layers; sine: 1
    std::vector<Stage> schedule;            // composite hot-face segments
    double interlayer_limit = 100.0;       // degC (composite)
    std::vector<TierConfig> tiers;
    double sine_amplitude = 80.0;          // degC
    double sine_end_time = 1800.0;         // s
    double cfl_safety = 0.9;               // fraction of the explicit stability limit
    int history_target = 260;              // max sampled history points per series
};

struct InterlayerStats {
    bool has_interface = false;
    int node = -1;
    double peak_temp = 0.0;
    double peak_time = 0.0;
    bool exceeded = false;
    double first_exceed_time = -1.0;  // s, -1 = never exceeded
    double end_temp = 0.0;
    // Last-step interface finite-volume balance (W/m^2, per unit area):
    // storage rate C*dTif/dt equals q_in_left + q_in_right exactly.
    double q_in_left_last = 0.0;
    double q_in_right_last = 0.0;
    double interface_capacity = 0.0;       // J/(m^2 K)
    double interface_storage_rate = 0.0;   // W/m^2
};

struct SineError {
    bool applicable = false;
    bool computed = false;
    double end_time = 0.0;
    double max_abs = 0.0;   // degC, max nodal |T_num - T_an|
    double l2 = 0.0;        // degC, sqrt(mean over nodes of squared error)
    double rms = 0.0;       // same as l2 (kept as the descriptive RMS name)
    double rel_max = 0.0;  // max abs error / amplitude
};

struct TierResult {
    std::string id;
    int cells_per_layer = 0;
    int layer_count = 0;
    int total_nodes = 0;
    bool completed = false;
    std::string stop_reason = "finished";  // finished | step_cap | error
    std::string error;

    long long steps = 0;
    long long planned_steps = 0;
    double time_reached = 0.0;
    double target_end_time = 0.0;
    double dt_stab_limit = 0.0;  // strictest explicit stability limit, s
    double dt_target = 0.0;       // safety-scaled target step, s

    std::vector<double> stage_dt;
    std::vector<long long> stage_steps_planned;
    std::vector<long long> stage_steps_done;
    std::vector<double> stage_end_times;

    InterlayerStats interlayer;
    SineError sine;

    // Sampled trajectories (same length for t / interface / prescribed hot).
    std::vector<double> hist_t;
    std::vector<double> hist_interface;
    std::vector<double> hist_hot_setpoint;

    // Final spatial profile on the global node grid.
    std::vector<double> profile_x;    // m
    std::vector<double> profile_T;    // degC
    std::vector<double> profile_Tan;  // degC, sine analytic only (empty otherwise)
    std::vector<int> profile_layer;   // layer index owning each node

    double elapsed_ms = 0.0;
    std::vector<std::string> warnings;
};

struct SineConvergence {
    bool available = false;
    bool fine_max_lower = false;
    bool fine_l2_lower = false;
    bool passed = false;
    double coarse_max = 0.0, fine_max = 0.0;
    double coarse_l2 = 0.0, fine_l2 = 0.0;
    double max_ratio = 0.0;  // coarse/fine max error
    double l2_ratio = 0.0;
};

struct ComparisonRow {
    std::string id;
    int cells_per_layer = 0;
    bool completed = false;
    long long steps = 0;
    double time_reached = 0.0;
    double peak_temp = 0.0;
    double peak_time = 0.0;
    bool exceeded = false;
    double first_exceed_time = -1.0;
};

struct CompositeComparison {
    bool both_completed = false;
    double limit = 0.0;
    double peak_diff = 0.0;   // |fine peak - coarse peak|
    bool exceed_consistent = false;
    std::vector<ComparisonRow> rows;
};

struct SolveResult {
    bool ok = false;
    std::string error;
    std::string case_type;
    double room_temp = 25.0;
    double interlayer_limit = 0.0;
    double target_end_time = 0.0;
    std::vector<TierResult> tiers;
    SineConvergence sine_convergence;
    CompositeComparison comparison;
};

// Core entry point: never throws for expected validation problems; returns
// ok=false with an error message. Unexpected exceptions are caught by the CLI.
SolveResult solve(const SolveConfig& cfg);

// JSON bridge (minijson).
SolveConfig configFromJson(const std::string& json_text, std::string& err);
std::string resultToJson(const SolveResult& r, bool pretty = true);

// Built-in numerical self-check (used by `heat_solver --selftest`).
// Returns 0 on success; prints a report to stdout.
int runBuiltinSelfTest();

}  // namespace heat
