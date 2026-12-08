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
        if (const minijson::Value* inv = root.find("inverse");
            inv && inv->type == minijson::Value::Object) {
            if (const minijson::Value* x = inv->find("stage1_duration"))
                cfg.inverse.stage1_duration = x->num(cfg.inverse.stage1_duration);
            if (const minijson::Value* x = inv->find("stage2_duration"))
                cfg.inverse.stage2_duration = x->num(cfg.inverse.stage2_duration);
            if (const minijson::Value* x = inv->find("temp_min"))
                cfg.inverse.temp_min = x->num(cfg.inverse.temp_min);
            if (const minijson::Value* x = inv->find("temp_max"))
                cfg.inverse.temp_max = x->num(cfg.inverse.temp_max);
            if (const minijson::Value* x = inv->find("horizon"))
                cfg.inverse.horizon = x->num(cfg.inverse.horizon);
            if (const minijson::Value* rd = inv->find("readings");
                rd && rd->type == minijson::Value::Array) {
                for (const minijson::Value& rv : rd->array) {
                    Reading r;
                    if (const minijson::Value* x = rv.find("time")) r.time_s = x->num();
                    if (const minijson::Value* x = rv.find("temp")) r.temp = x->num();
                    if (const minijson::Value* x = rv.find("tol")) r.tol = x->num();
                    cfg.inverse.readings.push_back(r);
                }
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
// Inverse engine: recover the bounds of the two missing constant hot-face
// stages from interlayer temperature readings.
//
// Linearity of the heat equation (constant properties, Dirichlet boundaries)
// gives, with excess temperature u = T - room:
//   u_if(t) = g1(t) * x1 + g2(t) * x2,   x_i = T_i - room,
// where g1/g2 are the interface responses to unit hot-face pulses applied
// only during stage 1 / stage 2 (two forward FTCS runs per tier). Every
// reading is thus a strip  low <= a*x1+b*x2 <= high  in the (x1, x2) plane;
// the box 25..800 degC clipped by all strips is the convex feasible polygon,
// and the hot-face peak max(T1, T2) attains its extrema at polygon vertices.
// ---------------------------------------------------------------------------

namespace {

// Half-plane Sutherland-Hodgman clip: keep points with a*x + b*y <= c.
std::vector<Point2> clipHalfPlane(const std::vector<Point2>& poly,
                                  double a, double b, double c) {
    std::vector<Point2> out;
    const double eps = 1e-12 * std::max(1.0, std::abs(c));
    auto inside = [&](const Point2& p) { return a * p.x + b * p.y <= c + eps; };
    for (size_t i = 0; i < poly.size(); ++i) {
        const Point2& p1 = poly[(i + poly.size() - 1) % poly.size()];
        const Point2& p2 = poly[i];
        const double f1 = a * p1.x + b * p1.y - c;
        const double f2 = a * p2.x + b * p2.y - c;
        const bool in1 = inside(p1);
        const bool in2 = inside(p2);
        if (in2) {
            if (!in1) {
                const double t = f1 / (f1 - f2);
                out.push_back({p1.x + t * (p2.x - p1.x),
                               p1.y + t * (p2.y - p1.y)});
            }
            out.push_back(p2);
        } else if (in1) {
            const double t = f1 / (f1 - f2);
            out.push_back({p1.x + t * (p2.x - p1.x),
                           p1.y + t * (p2.y - p1.y)});
        }
    }
    return out;
}

struct CoeffRun {
    std::vector<double> times;  // step-boundary times, size steps+1
    std::vector<double> vals;   // interface excess temperature at those times
    long long steps = 0;
    double time_reached = 0.0;
    bool cap_hit = false;
    double dt_stab = 0.0;
    double dt_target = 0.0;
};

// One unit-pulse coefficient simulation. stage_indicator selects which stage
// carries the unit Dirichlet value (0 -> stage 1, 1 -> stage 2); all other
// boundaries stay at zero excess. Honors the per-tier total step budget.
CoeffRun coefficientRun(const SolveConfig& cfg, const TierConfig& tc,
                        int stage_indicator) {
    CoeffRun cr;
    const InverseConfig& ic = cfg.inverse;
    const int N = tc.cells_per_layer;
    const int M = static_cast<int>(cfg.materials.size());
    std::vector<double> dx(M);
    std::vector<int> base(M);
    for (int i = 0; i < M; ++i) {
        dx[i] = cfg.materials[i].thickness / N;
        if (i > 0) base[i] = base[i - 1] + N;
    }
    const int total_nodes = M * N + 1;
    const int if_node = base[1];

    double dt_stab = std::numeric_limits<double>::infinity();
    for (int i = 0; i < M; ++i) {
        const double alpha = cfg.materials[i].alpha();
        dt_stab = std::min(dt_stab, dx[i] * dx[i] / (2.0 * alpha));
    }
    std::vector<double> if_C(M - 1, 0.0);
    for (int i = 1; i < M; ++i) {
        const Material& ml = cfg.materials[i - 1];
        const Material& mr = cfg.materials[i];
        if_C[i - 1] = 0.5 * (ml.rho * ml.cp * dx[i - 1] +
                             mr.rho * mr.cp * dx[i]);
        const double g = ml.k / dx[i - 1] + mr.k / dx[i];
        dt_stab = std::min(dt_stab, if_C[i - 1] / g);
    }
    cr.dt_stab = dt_stab;
    cr.dt_target = cfg.cfl_safety * dt_stab;

    struct Plan { double hot; double dt; long long n; };
    const double durs[3] = {ic.stage1_duration, ic.stage2_duration,
                            ic.horizon - ic.stage1_duration - ic.stage2_duration};
    std::vector<Plan> plans;
    for (int s = 0; s < 3; ++s) {
        if (!(durs[s] > 0.0)) continue;  // omit a zero-length final stage
        const long long n = std::max(
            1LL, static_cast<long long>(std::ceil(durs[s] / cr.dt_target - 1e-10)));
        plans.push_back({(s == stage_indicator ? 1.0 : 0.0), durs[s] / n, n});
    }

    std::vector<double> T(total_nodes, 0.0);
    std::vector<double> Tnew(total_nodes, 0.0);
    cr.times.push_back(0.0);
    cr.vals.push_back(T[if_node]);

    long long steps_used = 0;
    double t = 0.0;
    for (const Plan& p : plans) {
        if (steps_used >= tc.max_steps) { cr.cap_hit = true; break; }
        T[0] = p.hot;
        T[total_nodes - 1] = 0.0;
        for (long long done = 0; done < p.n; ++done) {
            if (steps_used >= tc.max_steps) { cr.cap_hit = true; break; }
            Tnew = T;
            for (int i = 0; i < M; ++i) {
                const double r =
                    cfg.materials[i].alpha() * p.dt / (dx[i] * dx[i]);
                for (int j = 1; j < N; ++j) {
                    const int g = base[i] + j;
                    Tnew[g] = T[g] + r * (T[g - 1] - 2.0 * T[g] + T[g + 1]);
                }
            }
            for (int i = 1; i < M; ++i) {
                const int g = base[i];
                const double ql = (cfg.materials[i - 1].k / dx[i - 1]) *
                                  (T[g - 1] - T[g]);
                const double qr = (cfg.materials[i].k / dx[i]) *
                                  (T[g + 1] - T[g]);
                Tnew[g] = T[g] + p.dt * (ql + qr) / if_C[i - 1];
            }
            Tnew[0] = p.hot;
            Tnew[total_nodes - 1] = 0.0;
            T.swap(Tnew);
            ++steps_used;
            t += p.dt;
            cr.times.push_back(t);
            cr.vals.push_back(T[if_node]);
        }
    }
    cr.steps = steps_used;
    cr.time_reached = t;
    return cr;
}

// Linear interpolation of the sampled step-grid response at time tr.
double interpResponse(const CoeffRun& cr, double tr) {
    const auto& ts = cr.times;
    const auto& vs = cr.vals;
    if (tr <= ts.front()) return vs.front();
    if (tr >= ts.back()) return vs.back();
    size_t lo = 0, hi = ts.size() - 1;
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if (ts[mid] <= tr) lo = mid;
        else hi = mid;
    }
    const double w = (tr - ts[lo]) / (ts[hi] - ts[lo]);
    return vs[lo] * (1.0 - w) + vs[hi] * w;
}

InverseTier runInverseTier(const SolveConfig& cfg, const TierConfig& tc) {
    InverseTier out;
    auto wall0 = std::chrono::steady_clock::now();
    out.id = tc.id;
    out.cells_per_layer = tc.cells_per_layer;
    out.total_nodes = static_cast<int>(cfg.materials.size()) * tc.cells_per_layer + 1;
    out.max_steps = tc.max_steps;
    out.status = "ok";

    const CoeffRun r1 = coefficientRun(cfg, tc, 0);
    const CoeffRun r2 = coefficientRun(cfg, tc, 1);
    out.steps_per_run = r1.steps;
    out.time_reached = std::min(r1.time_reached, r2.time_reached);
    out.dt_stab_limit = r1.dt_stab;
    out.dt_target = r1.dt_target;

    // Both coefficient runs share one step plan, so they stop together.
    if (r1.cap_hit || r2.cap_hit) {
        for (const Reading& rd : cfg.inverse.readings) {
            if (rd.time_s > out.time_reached + 1e-9) {
                out.step_capped = true;
                out.status = "step_cap";
                out.message = "步数上限 " + std::to_string(tc.max_steps) +
                              " 已耗尽，仍有读数（t=" +
                              std::to_string(rd.time_s) +
                              " s）未算到，峰温区间留空";
                out.elapsed_ms =
                    std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - wall0).count();
                return out;
            }
        }
    }

    // Feasible polygon in excess-temperature plane (x1, x2) = (T1-room, T2-room).
    const double xlo = cfg.inverse.temp_min - cfg.room_temp;
    const double xhi = cfg.inverse.temp_max - cfg.room_temp;
    std::vector<Point2> poly = {{xlo, xlo}, {xhi, xlo}, {xhi, xhi}, {xlo, xhi}};
    for (const Reading& rd : cfg.inverse.readings) {
        const double a = interpResponse(r1, rd.time_s);
        const double b = interpResponse(r2, rd.time_s);
        const double low = rd.temp - rd.tol - cfg.room_temp;
        const double high = rd.temp + rd.tol - cfg.room_temp;
        poly = clipHalfPlane(poly, a, b, high);
        if (poly.empty()) break;
        poly = clipHalfPlane(poly, -a, -b, -low);
        if (poly.empty()) break;
    }
    if (poly.empty()) {
        out.feasible = false;
        out.status = "infeasible";
        out.message = "读数互不相容：在 25..800 ℃ 范围内不存在能同时满足全部"
                      "夹层读数的两段热面温度，峰温区间留空";
        out.elapsed_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - wall0).count();
        return out;
    }

    out.feasible = true;
    double x1min = std::numeric_limits<double>::infinity();
    double x1max = -std::numeric_limits<double>::infinity();
    double x2min = std::numeric_limits<double>::infinity();
    double x2max = -std::numeric_limits<double>::infinity();
    double pkmin = std::numeric_limits<double>::infinity();
    double pkmax = -std::numeric_limits<double>::infinity();
    out.polygon.reserve(poly.size());
    for (const Point2& p : poly) {
        x1min = std::min(x1min, p.x);
        x1max = std::max(x1max, p.x);
        x2min = std::min(x2min, p.y);
        x2max = std::max(x2max, p.y);
        pkmin = std::min(pkmin, std::max(p.x, p.y));
        pkmax = std::max(pkmax, std::max(p.x, p.y));
        // Back to actual degC coordinates for the UI.
        out.polygon.push_back({p.x + cfg.room_temp, p.y + cfg.room_temp});
    }
    out.t1_lower = x1min + cfg.room_temp;
    out.t1_upper = x1max + cfg.room_temp;
    out.t2_lower = x2min + cfg.room_temp;
    out.t2_upper = x2max + cfg.room_temp;
    out.peak_lower = pkmin + cfg.room_temp;
    out.peak_upper = pkmax + cfg.room_temp;
    out.elapsed_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - wall0).count();
    return out;
}

}  // namespace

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
    } else if (cfg.case_type == "inverse") {
        if (cfg.materials.size() != 2) {
            res.error = "反求样例沿用默认双层板，materials 须恰好 2 层";
            return res;
        }
        const InverseConfig& ic = cfg.inverse;
        if (!(positiveFinite(ic.stage1_duration) &&
              positiveFinite(ic.stage2_duration))) {
            res.error = "两段热面恒温时长都必须为正数";
            return res;
        }
        if (ic.stage1_duration + ic.stage2_duration > ic.horizon + 1e-9) {
            res.error = "两段时长合计不得超过观测窗口 " +
                        std::to_string(ic.horizon) + " 秒";
            return res;
        }
        if (!(ic.horizon > 0.0)) {
            res.error = "观测窗口时长必须为正数";
            return res;
        }
        if (!(ic.temp_min >= 0.0 && ic.temp_max > ic.temp_min &&
              ic.temp_max <= 1.0e5)) {
            res.error = "热面恒温温度上下限非法（要求 0 <= min < max）";
            return res;
        }
        if (ic.readings.empty() || ic.readings.size() > 512) {
            res.error = "夹层读数数量须在 1..512 条之间";
            return res;
        }
        for (const Reading& rd : ic.readings) {
            if (!std::isfinite(rd.time_s) || rd.time_s < 0.0 ||
                rd.time_s > ic.horizon + 1e-9) {
                res.error = "读数时刻须在停炉后 0.." +
                            std::to_string(ic.horizon) + " 秒内";
                return res;
            }
            if (!std::isfinite(rd.temp)) {
                res.error = "读数温度须为有限数";
                return res;
            }
            if (!std::isfinite(rd.tol) || rd.tol < 0.0) {
                res.error = "读数允许误差须为非负数";
                return res;
            }
        }
        res.target_end_time = ic.horizon;
    } else {
        res.error = "未知 case_type: " + cfg.case_type;
        return res;
    }

    if (cfg.case_type == "inverse") {
        res.inverse_input = cfg.inverse;
        for (const TierConfig& tc : cfg.tiers) {
            if (tc.cells_per_layer < 1 || tc.cells_per_layer > 1024 ||
                tc.max_steps < 1) {
                res.error = "档位格数/步数上限非法";
                return res;
            }
            res.inverse_tiers.push_back(runInverseTier(cfg, tc));
        }
        res.ok = true;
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

    // Inverse-case payload (only present for case_type == "inverse").
    if (res.case_type == "inverse") {
        minijson::Value inv_in = minijson::JObj();
        const InverseConfig& ic = res.inverse_input;
        inv_in.object["stage1_duration"] = minijson::JNum(ic.stage1_duration);
        inv_in.object["stage2_duration"] = minijson::JNum(ic.stage2_duration);
        inv_in.object["temp_min"] = minijson::JNum(ic.temp_min);
        inv_in.object["temp_max"] = minijson::JNum(ic.temp_max);
        inv_in.object["horizon"] = minijson::JNum(ic.horizon);
        minijson::Value rdarr = minijson::JArr();
        for (const Reading& rd : ic.readings) {
            minijson::Value o = minijson::JObj();
            o.object["time"] = minijson::JNum(rd.time_s);
            o.object["temp"] = minijson::JNum(rd.temp);
            o.object["tol"] = minijson::JNum(rd.tol);
            rdarr.array.push_back(o);
        }
        inv_in.object["readings"] = rdarr;
        root.object["inverse_input"] = inv_in;

        minijson::Value itiers = minijson::JArr();
        for (const InverseTier& it : res.inverse_tiers) {
            minijson::Value o = minijson::JObj();
            o.object["id"] = minijson::JStr(it.id);
            o.object["cells_per_layer"] = minijson::JNum(it.cells_per_layer);
            o.object["total_nodes"] = minijson::JNum(it.total_nodes);
            o.object["feasible"] = minijson::JBool(it.feasible);
            o.object["step_capped"] = minijson::JBool(it.step_capped);
            o.object["status"] = minijson::JStr(it.status);
            o.object["message"] = minijson::JStr(it.message);
            o.object["steps_per_run"] = minijson::JNum(static_cast<double>(it.steps_per_run));
            o.object["max_steps"] = minijson::JNum(static_cast<double>(it.max_steps));
            o.object["time_reached"] = minijson::JNum(it.time_reached);
            o.object["dt_stab_limit"] = minijson::JNum(it.dt_stab_limit);
            o.object["dt_target"] = minijson::JNum(it.dt_target);
            auto jnum_or_null = [](double v) {
                return std::isfinite(v) ? minijson::JNum(v) : minijson::Value{};
            };
            o.object["peak_lower"] = jnum_or_null(it.peak_lower);
            o.object["peak_upper"] = jnum_or_null(it.peak_upper);
            o.object["t1_lower"] = jnum_or_null(it.t1_lower);
            o.object["t1_upper"] = jnum_or_null(it.t1_upper);
            o.object["t2_lower"] = jnum_or_null(it.t2_lower);
            o.object["t2_upper"] = jnum_or_null(it.t2_upper);
            minijson::Value poly = minijson::JArr();
            for (const Point2& p : it.polygon) {
                minijson::Value pt = minijson::JArr();
                pt.array.push_back(minijson::JNum(p.x));
                pt.array.push_back(minijson::JNum(p.y));
                poly.array.push_back(pt);
            }
            o.object["polygon"] = poly;
            o.object["elapsed_ms"] = minijson::JNum(it.elapsed_ms);
            itiers.array.push_back(o);
        }
        root.object["inverse_tiers"] = itiers;
    }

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

    // Inverse headline sample: two missing hot-face stages, two readings.
    SolveConfig inv;
    inv.case_type = "inverse";
    inv.room_temp = 25.0;
    inv.materials.push_back({"硅酸铝纤维板", 0.08, 260.0, 1050.0, 0.14});
    inv.materials.push_back({"岩棉保温板", 0.12, 120.0, 900.0, 0.05});
    inv.inverse.stage1_duration = 600.0;
    inv.inverse.stage2_duration = 1200.0;
    inv.inverse.temp_min = 25.0;
    inv.inverse.temp_max = 800.0;
    inv.inverse.horizon = 7800.0;
    inv.inverse.readings.push_back({1800.0, 73.02, 0.30});
    inv.inverse.readings.push_back({3600.0, 104.87, 0.30});
    inv.tiers.push_back({"coarse16", 16, 2000});
    inv.tiers.push_back({"fine32", 32, 8000});
    SolveResult ri = solve(inv);
    check(ri.ok, "inverse solve ok");
    check(ri.inverse_tiers.size() == 2, "inverse two tiers produced");
    for (const InverseTier& it : ri.inverse_tiers) {
        check(it.status == "ok" && it.feasible,
              it.id + " inverse feasible: peak [" +
                  std::to_string(it.peak_lower) + ", " +
                  std::to_string(it.peak_upper) + "] C, polygon " +
                  std::to_string(it.polygon.size()) + " verts");
        check(it.peak_lower >= 25.0 && it.peak_upper <= 800.0,
              it.id + " inverse peak inside the 25..800 C box");
    }
    const InverseTier& i32 = ri.inverse_tiers[1];
    const InverseTier& i16 = ri.inverse_tiers[0];
    check(std::abs(i32.peak_lower - 641.23) <= 1.0 &&
              std::abs(i32.peak_upper - 658.62) <= 1.0,
          "inverse fine tier within 1 C of reference 641.23..658.62");
    check(std::abs(i32.peak_lower - 641.23) <
                  std::abs(i16.peak_lower - 641.23) &&
              std::abs(i32.peak_upper - 658.62) <
                  std::abs(i16.peak_upper - 658.62),
          "inverse fine tier closer to reference than coarse at both ends");

    // Incompatible readings -> empty interval notice.
    SolveConfig inv_bad = inv;
    inv_bad.inverse.readings[1].temp = 200.0;
    SolveResult rib = solve(inv_bad);
    check(rib.ok, "inverse infeasible still returns envelope");
    check(rib.inverse_tiers[1].status == "infeasible" &&
              !std::isfinite(rib.inverse_tiers[1].peak_lower),
          "incompatible readings -> infeasible with empty interval");

    // Step cap with an unreached reading -> empty interval notice.
    SolveConfig inv_cap = inv;
    inv_cap.tiers[1].max_steps = 200;
    SolveResult ric = solve(inv_cap);
    check(ric.inverse_tiers[1].status == "step_cap" &&
              !std::isfinite(ric.inverse_tiers[1].peak_upper),
          "step budget exhausted with readings left -> empty interval");

    std::cout << (failures == 0 ? "SELFTEST OK\n" : "SELFTEST FAILURES: " +
                                                       std::to_string(failures) + "\n");
    return failures == 0 ? 0 : 1;
}

}  // namespace heat
