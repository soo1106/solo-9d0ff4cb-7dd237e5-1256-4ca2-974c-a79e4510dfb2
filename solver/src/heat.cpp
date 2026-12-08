#include "heat.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>

#include "minijson.hpp"

namespace heat {

namespace {

constexpr double kPi = 3.14159265358979323846;

bool positiveFinite(double x) { return std::isfinite(x) && x > 0.0; }

minijson::Value numVec(const std::vector<double>& v) {
    minijson::Value a = minijson::JArr();
    a.array.reserve(v.size());
    for (double x : v) a.array.push_back(minijson::JNum(x));
    return a;
}

template <class T>
minijson::Value intVec(const std::vector<T>& v) {
    minijson::Value a = minijson::JArr();
    for (T x : v) a.array.push_back(minijson::JNum(static_cast<double>(x)));
    return a;
}

}  // namespace

// ---------------------------------------------------------------------------
// Configuration parsing
// ---------------------------------------------------------------------------

SolveConfig configFromJson(const std::string& text, std::string& err) {
    SolveConfig cfg;
    try {
        minijson::Value root = minijson::parse(text);
        if (root.type != minijson::Value::Object) {
            err = "配置根节点必须是 JSON 对象";
            return cfg;
        }
        if (const minijson::Value* v = root.find("case_type"))
            cfg.case_type = v->str("composite");
        if (const minijson::Value* v = root.find("room_temp"))
            cfg.room_temp = v->num(cfg.room_temp);
        if (const minijson::Value* v = root.find("interlayer_limit"))
            cfg.interlayer_limit = v->num(cfg.interlayer_limit);
        if (const minijson::Value* v = root.find("sine_amplitude"))
            cfg.sine_amplitude = v->num(cfg.sine_amplitude);
        if (const minijson::Value* v = root.find("sine_end_time"))
            cfg.sine_end_time = v->num(cfg.sine_end_time);
        if (const minijson::Value* v = root.find("cfl_safety"))
            cfg.cfl_safety = v->num(cfg.cfl_safety);
        if (const minijson::Value* v = root.find("history_target"))
            cfg.history_target = static_cast<int>(v->integer(cfg.history_target));

        if (const minijson::Value* m = root.find("materials"); m && m->type == minijson::Value::Array) {
            for (const minijson::Value& mv : m->array) {
                Material mat;
                if (const minijson::Value* x = mv.find("name")) mat.name = x->str("material");
                if (const minijson::Value* x = mv.find("thickness")) mat.thickness = x->num();
                if (const minijson::Value* x = mv.find("rho")) mat.rho = x->num();
                if (const minijson::Value* x = mv.find("cp")) mat.cp = x->num();
                if (const minijson::Value* x = mv.find("k")) mat.k = x->num();
                cfg.materials.push_back(mat);
            }
        }
        if (const minijson::Value* s = root.find("schedule"); s && s->type == minijson::Value::Array) {
            for (const minijson::Value& sv : s->array) {
                Stage st;
                if (const minijson::Value* x = sv.find("temp")) st.temp = x->num();
                if (const minijson::Value* x = sv.find("duration")) st.duration = x->num();
                cfg.schedule.push_back(st);
            }
        }
        if (const minijson::Value* t = root.find("tiers"); t && t->type == minijson::Value::Array) {
            for (const minijson::Value& tv : t->array) {
                TierConfig tc;
                if (const minijson::Value* x = tv.find("id")) tc.id = x->str("tier");
                if (const minijson::Value* x = tv.find("cells_per_layer"))
                    tc.cells_per_layer = static_cast<int>(x->integer(tc.cells_per_layer));
                if (const minijson::Value* x = tv.find("max_steps"))
                    tc.max_steps = x->integer(tc.max_steps);
                cfg.tiers.push_back(tc);
            }
        }
    } catch (const std::exception& e) {
        err = std::string("JSON 解析失败: ") + e.what();
    }
    return cfg;
}

// ---------------------------------------------------------------------------
// Single tier simulation
// ---------------------------------------------------------------------------

namespace {

struct Segment {
    double hot_temp;
    double duration;
};

TierResult solveTier(const SolveConfig& cfg, const TierConfig& tc) {
    TierResult r;
    r.id = tc.id;
    r.cells_per_layer = tc.cells_per_layer;
    r.layer_count = static_cast<int>(cfg.materials.size());
    auto wall0 = std::chrono::steady_clock::now();

    try {
        const int N = tc.cells_per_layer;
        const int M = static_cast<int>(cfg.materials.size());
        if (N < 1 || N > 1024) throw std::runtime_error("每层格数须在 1..1024 之间");
        if (tc.max_steps < 1) throw std::runtime_error("步数上限须 >= 1");
        if (cfg.cfl_safety <= 0.0 || cfg.cfl_safety > 1.0)
            throw std::runtime_error("cfl_safety 须在 (0,1] 内");

        // Segments to integrate.
        std::vector<Segment> segs;
        double target_end = 0.0;
        if (cfg.case_type == "sine") {
            if (M != 1) throw std::runtime_error("正弦样例为单层板，materials 须恰好 1 层");
            if (!positiveFinite(cfg.sine_end_time))
                throw std::runtime_error("正弦终点时刻须为正数");
            segs.push_back({cfg.room_temp, cfg.sine_end_time});
            target_end = cfg.sine_end_time;
        } else {
            if (M != 2) throw std::runtime_error("停炉短脉冲为双层板，materials 须恰好 2 层");
            if (cfg.schedule.empty()) throw std::runtime_error("热面分段恒温方案不能为空");
            for (const Stage& st : cfg.schedule) {
                if (!std::isfinite(st.temp)) throw std::runtime_error("分段温度须为有限数");
                if (!positiveFinite(st.duration)) throw std::runtime_error("分段时长须为正数");
                segs.push_back({st.temp, st.duration});
                target_end += st.duration;
            }
        }
        r.target_end_time = target_end;

        // Geometry: base[i] = global node index of the left boundary of layer i.
        std::vector<double> dx(M);
        std::vector<int> base(M);
        int total_nodes = M * N + 1;
        base[0] = 0;
        for (int i = 0; i < M; ++i) {
            if (!positiveFinite(cfg.materials[i].thickness) ||
                !positiveFinite(cfg.materials[i].rho) ||
                !positiveFinite(cfg.materials[i].cp) ||
                !positiveFinite(cfg.materials[i].k))
                throw std::runtime_error("预置材料的厚度/密度/比热/导热系数均须为正数");
            dx[i] = cfg.materials[i].thickness / N;
            if (i + 1 < M) base[i + 1] = base[i] + N;
        }
        r.total_nodes = total_nodes;

        std::vector<double> x(total_nodes, 0.0);
        std::vector<int> node_layer(total_nodes, 0);
        double xcur = 0.0;
        for (int i = 0; i < M; ++i) {
            for (int j = 0; j <= N; ++j) {
                int g = base[i] + j;
                x[g] = xcur + j * dx[i];
                if (!(j == N && i + 1 < M)) node_layer[g] = i;
            }
            xcur += cfg.materials[i].thickness;
        }
        r.profile_x = x;
        r.profile_layer = node_layer;

        // Stability limits (explicit FTCS + interface finite volume).
        double dt_stab = std::numeric_limits<double>::infinity();
        for (int i = 0; i < M; ++i) {
            double alpha = cfg.materials[i].alpha();
            dt_stab = std::min(dt_stab, dx[i] * dx[i] / (2.0 * alpha));
        }
        std::vector<double> if_C(M > 1 ? M - 1 : 0, 0.0);
        std::vector<double> if_G(M > 1 ? M - 1 : 0, 0.0);
        for (int i = 1; i < M; ++i) {
            const Material& ml = cfg.materials[i - 1];
            const Material& mr = cfg.materials[i];
            if_C[i - 1] = 0.5 * (ml.rho * ml.cp * dx[i - 1] + mr.rho * mr.cp * dx[i]);
            if_G[i - 1] = ml.k / dx[i - 1] + mr.k / dx[i];
            dt_stab = std::min(dt_stab, if_C[i - 1] / if_G[i - 1]);
        }
        r.dt_stab_limit = dt_stab;
        r.dt_target = cfg.cfl_safety * dt_stab;
        const double dt_target = r.dt_target;

        // Split every stage into an integer number of steps -> switches align
        // exactly with step boundaries and per-stage dt stays stable.
        struct Plan { double dt; long long n; double cum_end; };
        std::vector<Plan> plans;
        long long planned = 0;
        double cum = 0.0;
        for (const Segment& seg : segs) {
            long long n = std::max(1LL, static_cast<long long>(
                                         std::ceil(seg.duration / dt_target - 1e-10)));
            double dt = seg.duration / static_cast<double>(n);
            cum += seg.duration;
            plans.push_back({dt, n, cum});
            planned += n;
            r.stage_dt.push_back(dt);
            r.stage_steps_planned.push_back(n);
            r.stage_end_times.push_back(cum);
        }
        r.planned_steps = planned;

        // Initial field.
        std::vector<double> T(total_nodes, cfg.room_temp);
        std::vector<double> Tnew(total_nodes, cfg.room_temp);
        if (cfg.case_type == "sine") {
            const double L = cfg.materials[0].thickness;
            for (int g = 0; g < total_nodes; ++g) {
                T[g] = cfg.room_temp + cfg.sine_amplitude *
                                           std::sin(kPi * x[g] / L);
            }
            T[0] = cfg.room_temp;
            T[total_nodes - 1] = cfg.room_temp;
        } else {
            T[0] = segs[0].hot_temp;  // hot face setpoint at t = 0
        }

        const int if_node = (M >= 2) ? base[1] : -1;
        r.interlayer.has_interface = (M >= 2);
        r.interlayer.node = if_node;
        if (M >= 2) r.interlayer.end_temp = T[if_node];
        r.interlayer.peak_temp = cfg.room_temp;
        r.interlayer.peak_time = 0.0;
        r.interlayer.exceeded = false;
        r.interlayer.first_exceed_time = -1.0;

        const long long stride = std::max(1LL, planned / std::max(1, cfg.history_target));
        auto addHistory = [&](double t, double hot_setpoint) {
            double tif = (if_node >= 0) ? T[if_node]
                                        : T[total_nodes / 2];  // sine: mid node
            if (r.hist_t.empty() ||
                std::abs(t - r.hist_t.back()) > 1e-9 * std::max(1.0, std::abs(t))) {
                r.hist_t.push_back(t);
                r.hist_interface.push_back(tif);
                r.hist_hot_setpoint.push_back(hot_setpoint);
            }
        };
        addHistory(0.0, segs[0].hot_temp);

        long long steps_used = 0;
        double t = 0.0;
        bool cap_hit = false;

        for (size_t s = 0; s < segs.size(); ++s) {
            if (steps_used >= tc.max_steps) { cap_hit = true; break; }
            const double dt = plans[s].dt;
            const long long n_plan = plans[s].n;
            long long done = 0;

            // Impose the new hot-face setpoint at the stage entry boundary.
            if (cfg.case_type == "composite") T[0] = segs[s].hot_temp;
            T[total_nodes - 1] = cfg.room_temp;

            while (done < n_plan) {
                if (steps_used >= tc.max_steps) { cap_hit = true; break; }

                // --- explicit update (reads old T, writes Tnew) ---
                Tnew = T;
                for (int i = 0; i < M; ++i) {
                    const double alpha = cfg.materials[i].alpha();
                    const double ri = alpha * dt / (dx[i] * dx[i]);
                    for (int j = 1; j < N; ++j) {
                        int g = base[i] + j;
                        Tnew[g] = T[g] + ri * (T[g - 1] - 2.0 * T[g] + T[g + 1]);
                    }
                }
                for (int i = 1; i < M; ++i) {
                    int g = base[i];
                    const double kL = cfg.materials[i - 1].k;
                    const double kR = cfg.materials[i].k;
                    const double c = if_C[i - 1];
                    // Into the interface control volume from each side.
                    const double q_in_left = (kL / dx[i - 1]) * (T[g - 1] - T[g]);
                    const double q_in_right = (kR / dx[i]) * (T[g + 1] - T[g]);
                    Tnew[g] = T[g] + dt * (q_in_left + q_in_right) / c;

                    if (i == 1) {
                        // Last-step interface balance diagnostics (discrete,
                        // exactly satisfied by the FV update).
                        r.interlayer.q_in_left_last = q_in_left;
                        r.interlayer.q_in_right_last = q_in_right;
                        r.interlayer.interface_capacity = c;
                        r.interlayer.interface_storage_rate =
                            c * (Tnew[g] - T[g]) / dt;
                    }
                }
                // Dirichlet boundaries.
                Tnew[0] = (cfg.case_type == "composite") ? segs[s].hot_temp
                                                         : cfg.room_temp;
                Tnew[total_nodes - 1] = cfg.room_temp;

                T.swap(Tnew);
                ++done;
                ++steps_used;
                t += dt;
                if (done == n_plan) t = plans[s].cum_end;  // exact switch time

                // --- interlayer statistics ---
                bool crossed_now = false;
                if (if_node >= 0) {
                    double tif = T[if_node];
                    if (tif > r.interlayer.peak_temp) {
                        r.interlayer.peak_temp = tif;
                        r.interlayer.peak_time = t;
                    }
                    if (!r.interlayer.exceeded && tif > cfg.interlayer_limit) {
                        r.interlayer.exceeded = true;
                        r.interlayer.first_exceed_time = t;
                        crossed_now = true;
                    }
                }

                bool last_of_stage = (done == n_plan);
                if (steps_used % stride == 0 || last_of_stage || crossed_now) {
                    addHistory(t, segs[s].hot_temp);
                }
            }

            r.stage_steps_done.push_back(done);
            if (cap_hit) break;
        }

        r.steps = steps_used;
        r.time_reached = t;
        r.completed = !cap_hit && steps_used == planned;
        r.stop_reason = r.completed ? "finished" : "step_cap";
        if (!r.completed && cap_hit) {
            r.warnings.push_back("步数上限 " + std::to_string(tc.max_steps) +
                                 " 已耗尽，末段尚未结束");
        }
        if (if_node >= 0) r.interlayer.end_temp = T[if_node];

        // Final profile.
        r.profile_T = T;

        // Sine verification against the exact eigenmode solution.
        if (cfg.case_type == "sine" && r.completed) {
            const double L = cfg.materials[0].thickness;
            const double alpha = cfg.materials[0].alpha();
            const double decay =
                std::exp(-kPi * kPi * alpha * r.time_reached / (L * L));
            r.sine.applicable = true;
            r.sine.computed = true;
            r.sine.end_time = r.time_reached;
            r.profile_Tan.resize(total_nodes);
            double max_err = 0.0;
            double sum_sq = 0.0;
            for (int g = 0; g < total_nodes; ++g) {
                double tan = cfg.room_temp + cfg.sine_amplitude *
                                                 std::sin(kPi * x[g] / L) * decay;
                r.profile_Tan[g] = tan;
                double e = T[g] - tan;
                max_err = std::max(max_err, std::abs(e));
                sum_sq += e * e;
            }
            r.sine.max_abs = max_err;
            r.sine.l2 = std::sqrt(sum_sq / total_nodes);
            r.sine.rms = r.sine.l2;
            r.sine.rel_max = max_err / cfg.sine_amplitude;
        }

        auto wall1 = std::chrono::steady_clock::now();
        r.elapsed_ms =
            std::chrono::duration<double, std::milli>(wall1 - wall0).count();
        return r;
    } catch (const std::exception& e) {
        r.completed = false;
        r.stop_reason = "error";
        r.error = e.what();
        r.elapsed_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - wall0)
                .count();
        return r;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Top-level solve + aggregation
// ---------------------------------------------------------------------------

SolveResult solve(const SolveConfig& cfg) {
    SolveResult res;
    res.case_type = cfg.case_type;
    res.room_temp = cfg.room_temp;
    res.interlayer_limit = cfg.interlayer_limit;

    if (cfg.materials.empty()) {
        res.error = "未提供预置材料";
        return res;
    }
    for (const Material& m : cfg.materials) {
        if (!positiveFinite(m.thickness) || !positiveFinite(m.rho) ||
            !positiveFinite(m.cp) || !positiveFinite(m.k)) {
            res.error = "材料参数存在非法值（厚度/密度/比热/导热系数须为正数）";
            return res;
        }
    }
    if (cfg.tiers.empty()) {
        res.error = "未提供计算档位（16 格 / 32 格）";
        return res;
    }
    if (!(cfg.cfl_safety > 0.0 && cfg.cfl_safety <= 1.0)) {
        res.error = "cfl_safety 须在 (0,1] 内";
        return res;
    }
    if (cfg.case_type == "composite") {
        if (cfg.materials.size() != 2) {
            res.error = "双层板样例需要恰好 2 层预置材料";
            return res;
        }
        if (cfg.schedule.empty()) {
            res.error = "热面分段恒温方案为空";
            return res;
        }
        double end = 0.0;
        for (const Stage& s : cfg.schedule) {
            if (!std::isfinite(s.temp) || !positiveFinite(s.duration)) {
                res.error = "分段恒温方案存在非法温度或时长";
                return res;
            }
            end += s.duration;
        }
        res.target_end_time = end;
    } else if (cfg.case_type == "sine") {
        if (cfg.materials.size() != 1) {
            res.error = "正弦初温样例需要恰好 1 层材料";
            return res;
        }
        if (!positiveFinite(cfg.sine_end_time) || !std::isfinite(cfg.sine_amplitude)) {
            res.error = "正弦样例终点时刻/振幅非法";
            return res;
        }
        res.target_end_time = cfg.sine_end_time;
    } else {
        res.error = "未知 case_type: " + cfg.case_type;
        return res;
    }

    for (const TierConfig& tc : cfg.tiers) {
        res.tiers.push_back(solveTier(cfg, tc));
    }
    res.ok = true;

    if (cfg.case_type == "sine") {
        const TierResult* c16 = nullptr;
        const TierResult* c32 = nullptr;
        for (const TierResult& tr : res.tiers) {
            if (tr.cells_per_layer == 16) c16 = &tr;
            if (tr.cells_per_layer == 32) c32 = &tr;
        }
        if (c16 && c32 && c16->sine.computed && c32->sine.computed) {
            SineConvergence& sc = res.sine_convergence;
            sc.available = true;
            sc.coarse_max = c16->sine.max_abs;
            sc.fine_max = c32->sine.max_abs;
            sc.coarse_l2 = c16->sine.l2;
            sc.fine_l2 = c32->sine.l2;
            sc.fine_max_lower = sc.fine_max < sc.coarse_max;
            sc.fine_l2_lower = sc.fine_l2 < sc.coarse_l2;
            sc.max_ratio = sc.coarse_max / std::max(sc.fine_max, 1e-300);
            sc.l2_ratio = sc.coarse_l2 / std::max(sc.fine_l2, 1e-300);
            sc.passed = sc.fine_max_lower && sc.fine_l2_lower;
        }
    } else {
        CompositeComparison& cc = res.comparison;
        cc.limit = cfg.interlayer_limit;
        cc.both_completed = !res.tiers.empty();
        bool any_not_completed = false;
        bool first_exceed = true;
        bool exceed_value = false;
        double peak_coarse = 0.0, peak_fine = 0.0;
        bool have_peak_c = false, have_peak_f = false;
        for (const TierResult& tr : res.tiers) {
            ComparisonRow row;
            row.id = tr.id;
            row.cells_per_layer = tr.cells_per_layer;
            row.completed = tr.completed;
            row.steps = tr.steps;
            row.time_reached = tr.time_reached;
            row.peak_temp = tr.interlayer.peak_temp;
            row.peak_time = tr.interlayer.peak_time;
            row.exceeded = tr.interlayer.exceeded;
            row.first_exceed_time = tr.interlayer.first_exceed_time;
            cc.rows.push_back(row);
            if (!tr.completed) any_not_completed = true;
            if (tr.cells_per_layer == 16) { peak_coarse = tr.interlayer.peak_temp; have_peak_c = true; }
            if (tr.cells_per_layer == 32) { peak_fine = tr.interlayer.peak_temp; have_peak_f = true; }
            if (&tr == &res.tiers.front()) exceed_value = tr.interlayer.exceeded;
            else first_exceed = (tr.interlayer.exceeded == exceed_value);
        }
        cc.both_completed = !any_not_completed && res.tiers.size() == 2;
        if (have_peak_c && have_peak_f) cc.peak_diff = std::abs(peak_fine - peak_coarse);
        cc.exceed_consistent = first_exceed && res.tiers.size() == 2;
    }

    return res;
}

// ---------------------------------------------------------------------------
// JSON output
// ---------------------------------------------------------------------------

namespace {

minijson::Value interlayerToJson(const InterlayerStats& s) {
    minijson::Value o = minijson::JObj();
    o.object["has_interface"] = minijson::JBool(s.has_interface);
    o.object["node"] = minijson::JNum(s.node);
    o.object["peak_temp"] = minijson::JNum(s.peak_temp);
    o.object["peak_time"] = minijson::JNum(s.peak_time);
    o.object["exceeded"] = minijson::JBool(s.exceeded);
    o.object["first_exceed_time"] = minijson::JNum(s.first_exceed_time);
    o.object["end_temp"] = minijson::JNum(s.end_temp);
    o.object["q_in_left_last"] = minijson::JNum(s.q_in_left_last);
    o.object["q_in_right_last"] = minijson::JNum(s.q_in_right_last);
    o.object["interface_capacity"] = minijson::JNum(s.interface_capacity);
    o.object["interface_storage_rate"] = minijson::JNum(s.interface_storage_rate);
    return o;
}

minijson::Value sineToJson(const SineError& s) {
    minijson::Value o = minijson::JObj();
    o.object["applicable"] = minijson::JBool(s.applicable);
    o.object["computed"] = minijson::JBool(s.computed);
    o.object["end_time"] = minijson::JNum(s.end_time);
    o.object["max_abs"] = minijson::JNum(s.max_abs);
    o.object["l2"] = minijson::JNum(s.l2);
    o.object["rms"] = minijson::JNum(s.rms);
    o.object["rel_max"] = minijson::JNum(s.rel_max);
    return o;
}

minijson::Value tierToJson(const TierResult& r) {
    minijson::Value o = minijson::JObj();
    o.object["id"] = minijson::JStr(r.id);
    o.object["cells_per_layer"] = minijson::JNum(r.cells_per_layer);
    o.object["layer_count"] = minijson::JNum(r.layer_count);
    o.object["total_nodes"] = minijson::JNum(r.total_nodes);
    o.object["completed"] = minijson::JBool(r.completed);
    o.object["stop_reason"] = minijson::JStr(r.stop_reason);
    o.object["error"] = minijson::JStr(r.error);
    o.object["steps"] = minijson::JNum(static_cast<double>(r.steps));
    o.object["planned_steps"] = minijson::JNum(static_cast<double>(r.planned_steps));
    o.object["time_reached"] = minijson::JNum(r.time_reached);
    o.object["target_end_time"] = minijson::JNum(r.target_end_time);
    o.object["dt_stab_limit"] = minijson::JNum(r.dt_stab_limit);
    o.object["dt_target"] = minijson::JNum(r.dt_target);
    o.object["stage_dt"] = numVec(r.stage_dt);
    o.object["stage_steps_planned"] = intVec(r.stage_steps_planned);
    o.object["stage_steps_done"] = intVec(r.stage_steps_done);
    o.object["stage_end_times"] = numVec(r.stage_end_times);
    o.object["interlayer"] = interlayerToJson(r.interlayer);
    o.object["sine_error"] = sineToJson(r.sine);
    o.object["history_t"] = numVec(r.hist_t);
    o.object["history_interface"] = numVec(r.hist_interface);
    o.object["history_hot_setpoint"] = numVec(r.hist_hot_setpoint);
    o.object["profile_x"] = numVec(r.profile_x);
    o.object["profile_T"] = numVec(r.profile_T);
    o.object["profile_T_analytic"] = numVec(r.profile_Tan);
    o.object["profile_layer"] = intVec(r.profile_layer);
    o.object["elapsed_ms"] = minijson::JNum(r.elapsed_ms);
    minijson::Value w = minijson::JArr();
    for (const std::string& msg : r.warnings) w.array.push_back(minijson::JStr(msg));
    o.object["warnings"] = w;
    return o;
}

}  // namespace

std::string resultToJson(const SolveResult& res, bool pretty) {
    minijson::Value root = minijson::JObj();
    root.object["ok"] = minijson::JBool(res.ok);
    root.object["error"] = minijson::JStr(res.error);
    root.object["case_type"] = minijson::JStr(res.case_type);
    root.object["room_temp"] = minijson::JNum(res.room_temp);
    root.object["interlayer_limit"] = minijson::JNum(res.interlayer_limit);
    root.object["target_end_time"] = minijson::JNum(res.target_end_time);

    minijson::Value tiers = minijson::JArr();
    for (const TierResult& t : res.tiers) tiers.array.push_back(tierToJson(t));
    root.object["tiers"] = tiers;

    minijson::Value sc = minijson::JObj();
    sc.object["available"] = minijson::JBool(res.sine_convergence.available);
    sc.object["fine_max_lower"] = minijson::JBool(res.sine_convergence.fine_max_lower);
    sc.object["fine_l2_lower"] = minijson::JBool(res.sine_convergence.fine_l2_lower);
    sc.object["passed"] = minijson::JBool(res.sine_convergence.passed);
    sc.object["coarse_max"] = minijson::JNum(res.sine_convergence.coarse_max);
    sc.object["fine_max"] = minijson::JNum(res.sine_convergence.fine_max);
    sc.object["coarse_l2"] = minijson::JNum(res.sine_convergence.coarse_l2);
    sc.object["fine_l2"] = minijson::JNum(res.sine_convergence.fine_l2);
    sc.object["max_ratio"] = minijson::JNum(res.sine_convergence.max_ratio);
    sc.object["l2_ratio"] = minijson::JNum(res.sine_convergence.l2_ratio);
    root.object["sine_convergence"] = sc;

    minijson::Value cc = minijson::JObj();
    cc.object["both_completed"] = minijson::JBool(res.comparison.both_completed);
    cc.object["limit"] = minijson::JNum(res.comparison.limit);
    cc.object["peak_diff"] = minijson::JNum(res.comparison.peak_diff);
    cc.object["exceed_consistent"] = minijson::JBool(res.comparison.exceed_consistent);
    minijson::Value rows = minijson::JArr();
    for (const ComparisonRow& row : res.comparison.rows) {
        minijson::Value o = minijson::JObj();
        o.object["id"] = minijson::JStr(row.id);
        o.object["cells_per_layer"] = minijson::JNum(row.cells_per_layer);
        o.object["completed"] = minijson::JBool(row.completed);
        o.object["steps"] = minijson::JNum(static_cast<double>(row.steps));
        o.object["time_reached"] = minijson::JNum(row.time_reached);
        o.object["peak_temp"] = minijson::JNum(row.peak_temp);
        o.object["peak_time"] = minijson::JNum(row.peak_time);
        o.object["exceeded"] = minijson::JBool(row.exceeded);
        o.object["first_exceed_time"] = minijson::JNum(row.first_exceed_time);
        rows.array.push_back(o);
    }
    cc.object["rows"] = rows;
    root.object["comparison"] = cc;

    return minijson::stringify(root, pretty);
}

// ---------------------------------------------------------------------------
// Built-in self test
// ---------------------------------------------------------------------------

int runBuiltinSelfTest() {
    int failures = 0;
    auto check = [&](bool cond, const std::string& msg) {
        std::cout << (cond ? "[PASS] " : "[FAIL] ") << msg << '\n';
        if (!cond) ++failures;
    };

    // Sine verification case.
    SolveConfig sine;
    sine.case_type = "sine";
    sine.room_temp = 25.0;
    sine.materials.push_back({"硅酸铝纤维板", 0.10, 260.0, 1050.0, 0.14});
    sine.sine_amplitude = 80.0;
    sine.sine_end_time = 1800.0;
    sine.tiers.push_back({"coarse16", 16, 20000});
    sine.tiers.push_back({"fine32", 32, 80000});
    SolveResult rs = solve(sine);
    check(rs.ok, "sine solve ok");
    check(rs.sine_convergence.available, "sine convergence available");
    check(rs.sine_convergence.passed,
          "fine-grid sine error lower (max " +
              std::to_string(rs.sine_convergence.coarse_max) + " -> " +
              std::to_string(rs.sine_convergence.fine_max) +
              ", l2 " + std::to_string(rs.sine_convergence.coarse_l2) + " -> " +
              std::to_string(rs.sine_convergence.fine_l2) + ")");
    if (!rs.tiers.empty()) {
        const TierResult& c = rs.tiers[0];
        check(c.completed && c.steps == c.planned_steps, "sine coarse reaches endpoint");
        check(c.sine.computed && c.sine.max_abs < 1.0, "sine coarse max error < 1 C");
        // Interface balance fields are populated only for composite.
    }

    // Composite pulse case with default-like schedule.
    SolveConfig pulse;
    pulse.case_type = "composite";
    pulse.room_temp = 25.0;
    pulse.interlayer_limit = 100.0;
    pulse.materials.push_back({"硅酸铝纤维板", 0.08, 260.0, 1050.0, 0.14});
    pulse.materials.push_back({"岩棉保温板", 0.12, 120.0, 900.0, 0.05});
    pulse.schedule.push_back({650.0, 600.0});
    pulse.schedule.push_back({380.0, 1200.0});
    pulse.schedule.push_back({120.0, 2400.0});
    pulse.schedule.push_back({25.0, 3600.0});
    pulse.tiers.push_back({"coarse16", 16, 2000});
    pulse.tiers.push_back({"fine32", 32, 8000});
    SolveResult rp = solve(pulse);
    check(rp.ok, "pulse solve ok");
    check(rp.comparison.both_completed, "both pulse tiers completed");
    for (const TierResult& t : rp.tiers) {
        check(t.completed, t.id + " completed at " + std::to_string(t.time_reached) +
                               " s, steps=" + std::to_string(t.steps) +
                               " planned=" + std::to_string(t.planned_steps));
        check(std::abs(t.time_reached - 7800.0) < 1e-6,
              t.id + " time reaches schedule end 7800 s");
        check(t.interlayer.peak_temp > 25.0,
              t.id + " interlayer peak rises above room: " +
                  std::to_string(t.interlayer.peak_temp) + " C at " +
                  std::to_string(t.interlayer.peak_time) + " s");
        double bal = t.interlayer.q_in_left_last + t.interlayer.q_in_right_last -
                     t.interlayer.interface_storage_rate;
        double scale = std::max(1.0, std::abs(t.interlayer.interface_storage_rate));
        check(std::abs(bal) < 1e-9 * scale, t.id + " interface FV balance closes");
    }

    // Step cap -> incomplete.
    SolveConfig capped = pulse;
    capped.tiers[0].max_steps = 40;
    capped.tiers[1].max_steps = 120;
    SolveResult rc = solve(capped);
    check(rc.ok, "capped solve returns envelope ok");
    check(!rc.comparison.both_completed, "comparison withheld when a tier is incomplete");
    for (const TierResult& t : rc.tiers) {
        check(!t.completed && t.stop_reason == "step_cap",
              t.id + " marked incomplete after cap (steps=" +
                  std::to_string(t.steps) + ", t=" + std::to_string(t.time_reached) + ")");
        check(t.time_reached < 7800.0, t.id + " stopped before final stage end");
    }

    std::cout << (failures == 0 ? "SELFTEST OK\n" : "SELFTEST FAILURES: " +
                                                       std::to_string(failures) + "\n");
    return failures == 0 ? 0 : 1;
}

}  // namespace heat
