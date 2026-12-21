// Built-in kernels, registered through the same API game packages use.
// Each step is one multiply and one separate add; build flags forbid
// contraction into FMA, so the section 10 parity traces stay bit-exact.
#include "native.hpp"
#include <cmath>
#include <utility>

namespace {
using namespace sim;

inline void advance(float &p, float v, float dt) { p = p + v * dt; }
inline void advance(Vec2 &p, const Vec2 &v, float dt) { advance(p.x, v.x, dt); advance(p.y, v.y, dt); }
inline void advance(Vec3 &p, const Vec3 &v, float dt) {
    advance(p.x, v.x, dt); advance(p.y, v.y, dt); advance(p.z, v.z, dt);
}

// Symplectic Euler for a unit spring about the origin: velocity first.
inline void spring(float &p, float &v, float dt) { v = v - p * dt; p = p + v * dt; }
inline void spring(Vec2 &p, Vec2 &v, float dt) { spring(p.x, v.x, dt); spring(p.y, v.y, dt); }
inline void spring(Vec3 &p, Vec3 &v, float dt) {
    spring(p.x, v.x, dt); spring(p.y, v.y, dt); spring(p.z, v.z, dt);
}

inline void scale(float &v, float k) { v = v * k; }
inline void scale(Vec2 &v, float k) { scale(v.x, k); scale(v.y, k); }
inline void scale(Vec3 &v, float k) { scale(v.x, k); scale(v.y, k); scale(v.z, k); }

// Terms: position (written), velocity (read).
template<class T> void move(Rows<Write<T>, Read<T>> rows, float dt, Params) {
    auto p = rows.template col<0>();
    auto v = rows.template col<1>();
    for (size_t i = 0; i < rows.size(); ++i) advance(p[i], v[i], dt);
}

// Terms: position, velocity (both written).
template<class T> void orbit(Rows<Write<T>, Write<T>> rows, float dt, Params) {
    auto p = rows.template col<0>();
    auto v = rows.template col<1>();
    for (size_t i = 0; i < rows.size(); ++i) spring(p[i], v[i], dt);
}

// Terms: velocity (written). Params: [rate per second]. Linear damping, clamped at zero.
template<class T> void damp(Rows<Write<T>> rows, float dt, Params params) {
    float keep = 1.0f - params[0] * dt;
    if (!(keep > 0.0f)) keep = 0.0f;
    auto v = rows.template col<0>();
    for (size_t i = 0; i < rows.size(); ++i) scale(v[i], keep);
}

// Terms: target (written), source (read). Copies source into target, for example
// to keep last tick's position for interpolated drawing.
template<class T> void copy(Rows<Write<T>, Read<T>> rows, float, Params) {
    auto dst = rows.template col<0>();
    auto src = rows.template col<1>();
    for (size_t i = 0; i < rows.size(); ++i) dst[i] = src[i];
}

inline void load(float *out, Vec2 v) { out[0] = v.x; out[1] = v.y; out[2] = 0.0f; }
inline void load(float *out, Vec3 v) { out[0] = v.x; out[1] = v.y; out[2] = v.z; }
inline void push(Vec2 &v, const float *d, float k) { v.x = v.x + d[0] * k; v.y = v.y + d[1] * k; }
inline void push(Vec3 &v, const float *d, float k) { v.x = v.x + d[0] * k; v.y = v.y + d[1] * k; v.z = v.z + d[2] * k; }

// Terms: velocity (written), position (read). Grids: one over the same entities'
// positions. Params: [radius, strength]. Pushes each entity away from neighbours
// closer than radius; each neighbour adds strength * (1 - d / radius) along the
// separating direction, per second. Coincident neighbours add nothing.
template<class T> void separate(Rows<Write<T>, Read<T>> rows, float dt, Params params, Grids grids) {
    const float radius = params[0], k = params[1] * dt;
    if (!(radius > 0)) return;
    const float inv_radius = 1.0f / radius;
    auto v = rows.template col<0>();
    auto p = rows.template col<1>();
    const Id *ids = rows.ids();
    const Grid &grid = grids[0];
    for (size_t i = 0; i < rows.size(); ++i) {
        float self[3], sum[3] = {0, 0, 0};
        load(self, p[i]);
        grid.near(p[i], radius, [&](const Neighbor &n) {
            if (n.id == ids[i] || !(n.d2 > 0)) return;
            // (1 - d / radius) / d, with one division.
            const float w = 1.0f / std::sqrt(n.d2) - inv_radius;
            sum[0] = sum[0] + (self[0] - n.p.x) * w;
            sum[1] = sum[1] + (self[1] - n.p.y) * w;
            sum[2] = sum[2] + (self[2] - n.p.z) * w;
        });
        push(v[i], sum, k);
    }
}

// Reflects one axis off the walls at lo and hi and turns the velocity inward.
// A reflection that would overshoot the far wall stops at the wall crossed.
inline void bounce_axis(float &p, float &v, float lo, float hi) {
    if (p < lo) {
        p = lo + (lo - p);
        if (p > hi) p = lo;
        if (v < 0) v = -v;
    } else if (p > hi) {
        p = hi - (p - hi);
        if (p < lo) p = hi;
        if (v > 0) v = -v;
    }
}
inline void bounce_all(Vec2 &p, Vec2 &v, Vec2 lo, Vec2 hi) {
    bounce_axis(p.x, v.x, lo.x, hi.x);
    bounce_axis(p.y, v.y, lo.y, hi.y);
}
inline void bounce_all(Vec3 &p, Vec3 &v, Vec3 lo, Vec3 hi) {
    bounce_axis(p.x, v.x, lo.x, hi.x);
    bounce_axis(p.y, v.y, lo.y, hi.y);
    bounce_axis(p.z, v.z, lo.z, hi.z);
}

// Terms: position, velocity (both written). Resources: low corner, high corner.
// Keeps positions inside the box by reflecting off its walls.
template<class T> void bounce(Rows<Write<T>, Write<T>> rows, float, Params, Res<Read<T>, Read<T>> box) {
    auto p = rows.template col<0>();
    auto v = rows.template col<1>();
    const T lo = box.template get<0>(), hi = box.template get<1>();
    for (size_t i = 0; i < rows.size(); ++i) bounce_all(p[i], v[i], lo, hi);
}

// Terms: lifetime in seconds (written). Counts down and destroys the entity
// at the end of the step in which it reaches zero.
void expire(Rows<Write<float>> rows, float dt, Params, Commands<> cmd) {
    auto life = rows.col<0>();
    const Id *ids = rows.ids();
    for (size_t i = 0; i < rows.size(); ++i) {
        life[i] = life[i] - dt;
        if (life[i] <= 0) cmd.destroy(ids[i]);
    }
}

inline float length2(Vec2 v) { return v.x * v.x + v.y * v.y; }
inline float length2(Vec3 v) { return v.x * v.x + v.y * v.y + v.z * v.z; }
inline Vec2 scaled(Vec2 v, float k) { return {v.x * k, v.y * k}; }
inline Vec3 scaled(Vec3 v, float k) { return {v.x * k, v.y * k, v.z * k}; }

// Terms: cooldown in seconds (written), position, velocity (read).
// Params: [interval, speed]. Commands: Spawn(position, velocity) of a
// projectile prefab. Fires along the entity's velocity every interval
// seconds; an entity at rest holds its fire and stays ready.
template<class T> void fire(Rows<Write<float>, Read<T>, Read<T>> rows, float dt, Params params,
                            Commands<Spawn<T, T>> cmd) {
    const float interval = params[0], speed = params[1];
    if (!(interval > 0)) return;
    auto cooldown = rows.template col<0>();
    auto p = rows.template col<1>();
    auto v = rows.template col<2>();
    for (size_t i = 0; i < rows.size(); ++i) {
        float c = cooldown[i] - dt;
        if (c <= 0) {
            const float l2 = length2(v[i]);
            if (l2 > 0) {
                cmd.template spawn<0>(p[i], scaled(v[i], speed / std::sqrt(l2)));
                c = c + interval;
                if (c < 0) c = 0; // At most one shot per step.
            } else {
                c = 0;
            }
        }
        cooldown[i] = c;
    }
}

// Terms: position, damage, team (read). Grids: one over the targets, keyed by
// team. Params: [radius]. Commands: Field(health), Event(position).
// Each projectile hits the nearest target of another team within radius: it
// subtracts damage from the target's health, emits a hit at the projectile's
// position and is destroyed. Ties go to the lower id.
template<class T> void hit(Rows<Read<T>, Read<float>, Read<int32_t>> rows, float, Params params, Grids grids,
                           Commands<Field<float>, Event<T>> cmd) {
    const float radius = params[0];
    if (!(radius > 0)) return;
    auto p = rows.template col<0>();
    auto damage = rows.template col<1>();
    auto team = rows.template col<2>();
    const Id *ids = rows.ids();
    const Grid &targets = grids[0];
    for (size_t i = 0; i < rows.size(); ++i) {
        Neighbor best{};
        targets.near(p[i], radius, [&](const Neighbor &n) {
            if (n.key == team[i] || n.id == ids[i]) return;
            if (!best.id || nearer(n, best)) best = n;
        });
        if (!best.id) continue;
        cmd.template add<0>(best.id, -damage[i]);
        cmd.template emit<1>(p[i]);
        cmd.destroy(ids[i]);
    }
}

// Commands for N target classes: one Field<float> per class, then Event<T>.
template<class T, int N, class... Acc> struct per_class {
    using type = typename per_class<T, N - 1, Field<float>, Acc...>::type;
};
template<class T, class... Acc> struct per_class<T, 0, Acc...> { using type = Commands<Acc..., Event<T>>; };
template<class Cmd, size_t... J> void add_to(const Cmd &cmd, int slot, Id id, float delta, std::index_sequence<J...>) {
    ((slot == int(J) ? cmd.template add<J>(id, delta) : void()), ...);
}

// One candidate target across classes: the grid it was found in and its score.
struct Candidate {
    Id id = 0;
    int grid = 0;
    float score = 0;
    // Lower score, then lower token, then the earlier grid; a token in two
    // grids with the same score resolves to the first of them.
    bool beats(const Candidate &o) const {
        return !o.id || score < o.score || (score == o.score && (id < o.id || (id == o.id && grid < o.grid)));
    }
};

// Terms: position, damage, team (read). Grids: N, one per target class, each
// keyed by team. Params: [policy, radius per grid]. Commands: one Field(health)
// per grid, then Event(position).
// Each projectile hits at most one target in all N grids together: the one
// with the lowest score of another team within that grid's radius. Policy 0
// scores the squared center distance, so classes compete on distance alone;
// policy 1 scores squared distance over squared radius, so the target the
// projectile is deepest inside wins. Ties go to the lower token. The winner's
// field for its grid loses damage, the projectile emits its position and is
// destroyed. Grids with a radius that is not positive and finite are skipped.
template<class T, int N> void impact(Rows<Read<T>, Read<float>, Read<int32_t>> rows, float, Params params,
                                     Grids grids, typename per_class<T, N>::type cmd) {
    const bool relative = params[0] == 1.0f;
    float radius[N], inv2[N];
    bool used[N];
    for (int g = 0; g < N; ++g) {
        radius[g] = params[size_t(1 + g)];
        used[g] = radius[g] > 0 && is_finite(radius[g]);
        inv2[g] = 1.0f / (radius[g] * radius[g]);
    }
    auto p = rows.template col<0>();
    auto damage = rows.template col<1>();
    auto team = rows.template col<2>();
    const Id *ids = rows.ids();
    for (size_t i = 0; i < rows.size(); ++i) {
        Candidate best;
        for (int g = 0; g < N; ++g) {
            if (!used[g]) continue;
            grids[g].near(p[i], radius[g], [&](const Neighbor &n) {
                if (n.key == team[i] || n.id == ids[i]) return;
                const Candidate c{n.id, g, relative ? n.d2 * inv2[g] : n.d2};
                if (c.beats(best)) best = c;
            });
        }
        if (!best.id) continue;
        add_to(cmd, best.grid, best.id, -damage[i], std::make_index_sequence<N>{});
        cmd.template emit<N>(p[i]);
        cmd.destroy(ids[i]);
    }
}

inline float dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec2 minus(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec3 minus(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec2 along(Vec2 p, Vec2 v, float t) { return {p.x + v.x * t, p.y + v.y * t}; }
inline Vec3 along(Vec3 p, Vec3 v, float t) { return {p.x + v.x * t, p.y + v.y * t, p.z + v.z * t}; }
inline Vec2 as(Vec2, const Vec3 &q) { return {q.x, q.y}; }
inline Vec3 as(Vec3, const Vec3 &q) { return q; }

// Earliest time in [0, span] at which a point at d (relative to a sphere's
// center) moving at w is within radius, or -1 if it never is. Starting inside
// counts as time 0. Exact tangency counts as contact.
template<class T> float contact(T d, T w, float radius, float span) {
    const float c = dot(d, d) - radius * radius;
    if (c <= 0) return 0.0f;
    const float a = dot(w, w), b = dot(d, w);
    if (!(a > 0) || b >= 0) return -1.0f; // At rest relative to it, or moving apart.
    const float disc = b * b - a * c;
    if (disc < 0) return -1.0f;
    const float t = (-b - std::sqrt(disc)) / a;
    return t >= 0 && t <= span ? t : -1.0f;
}

// Terms: position, velocity, damage, team (read). Grids: N, one per target
// class, each keyed by team. Params: [max target speed, radius per grid].
// Lookup: the targets' velocity (a target without it counts as at rest).
// Commands: one Field(health) per grid, then Event(position).
// Continuous version of impact: over this step's interval [0, dt] the
// projectile moves p + v t and each target q + u t from its grid position.
// It hits the target with the earliest contact (initial overlap is time 0),
// ties to the lower token, then the earlier grid; it emits its position at
// contact and is destroyed at the end of the step. Grids must hold positions
// from the start of the interval (rebuilt before movement), and max target
// speed must bound every target's speed, or a fast target can be missed.
template<class T, int N> void sweep(Rows<Read<T>, Read<T>, Read<float>, Read<int32_t>> rows, float dt,
                                    Params params, Grids grids, Lookup<Read<T>> velocity,
                                    typename per_class<T, N>::type cmd) {
    const float vmax = params[0];
    if (!(vmax >= 0) || !(dt >= 0)) return;
    auto p = rows.template col<0>();
    auto v = rows.template col<1>();
    auto damage = rows.template col<2>();
    auto team = rows.template col<3>();
    const Id *ids = rows.ids();
    for (size_t i = 0; i < rows.size(); ++i) {
        const T mid = along(p[i], v[i], 0.5f * dt);
        const float half = 0.5f * dt * std::sqrt(dot(v[i], v[i]));
        Candidate best;
        for (int g = 0; g < N; ++g) {
            const float radius = params[size_t(1 + g)];
            if (!(radius > 0) || !is_finite(radius)) continue;
            grids[g].near(mid, radius + half + vmax * dt, [&](const Neighbor &n) {
                if (n.key == team[i] || n.id == ids[i]) return;
                T u{};
                velocity.template get<0>(n.id, u);
                const T q = as(T{}, n.p);
                const float t = contact(minus(p[i], q), minus(v[i], u), radius, dt);
                if (t < 0) return;
                const Candidate c{n.id, g, t};
                if (c.beats(best)) best = c;
            });
        }
        if (!best.id) continue;
        add_to(cmd, best.grid, best.id, -damage[i], std::make_index_sequence<N>{});
        cmd.template emit<N>(along(p[i], v[i], best.score));
        cmd.destroy(ids[i]);
    }
}

// Terms: reference token (read), value (written), validity (written).
// Lookup: the value column. Copies each referenced entity's value, with
// validity 1; a stale token or a target without the column gives 0 and a
// zero value.
template<class T> void gather(Rows<Read<int64_t>, Write<T>, Write<int32_t>> rows, float, Params,
                              Lookup<Read<T>> source) {
    auto ref = rows.template col<0>();
    auto out = rows.template col<1>();
    auto valid = rows.template col<2>();
    for (size_t i = 0; i < rows.size(); ++i) {
        T value{};
        const bool ok = source.template get<0>(ref[i], value);
        out[i] = value;
        valid[i] = ok;
    }
}

// Terms: health, position (read). Commands: Event(position). Destroys each
// entity whose health is at or below zero and emits its position.
template<class T> void die(Rows<Read<float>, Read<T>> rows, float, Params, Commands<Event<T>> cmd) {
    auto health = rows.template col<0>();
    auto p = rows.template col<1>();
    const Id *ids = rows.ids();
    for (size_t i = 0; i < rows.size(); ++i)
        if (health[i] <= 0) {
            cmd.template emit<0>(p[i]);
            cmd.destroy(ids[i]);
        }
}

// Terms: health, position, velocity (read). Commands: Event(token, position,
// velocity). As die, with the values captured before the entity is destroyed:
// the token is stale by the time the event is read.
template<class T> void die_full(Rows<Read<float>, Read<T>, Read<T>> rows, float, Params,
                                Commands<Event<int64_t, T, T>> cmd) {
    auto health = rows.template col<0>();
    auto p = rows.template col<1>();
    auto v = rows.template col<2>();
    const Id *ids = rows.ids();
    for (size_t i = 0; i < rows.size(); ++i)
        if (health[i] <= 0) {
            cmd.template emit<0>(ids[i], p[i], v[i]);
            cmd.destroy(ids[i]);
        }
}

const Registrar builtins[] = {
    {"move_f32", move<float>},
    {"move_vec2", move<Vec2>},
    {"move_vec3", move<Vec3>},
    {"orbit_f32", orbit<float>},
    {"orbit_vec2", orbit<Vec2>},
    {"orbit_vec3", orbit<Vec3>},
    {"damp_f32", damp<float>, 1},
    {"damp_vec2", damp<Vec2>, 1},
    {"damp_vec3", damp<Vec3>, 1},
    {"copy_f32", copy<float>},
    {"copy_vec2", copy<Vec2>},
    {"copy_vec3", copy<Vec3>},
    {"separate_vec2", separate<Vec2>, 2, 1},
    {"separate_vec3", separate<Vec3>, 2, 1},
    {"bounce_vec2", bounce<Vec2>},
    {"bounce_vec3", bounce<Vec3>},
    {"expire", expire},
    {"fire_vec2", fire<Vec2>, 2},
    {"fire_vec3", fire<Vec3>, 2},
    {"hit_vec2", hit<Vec2>, 1, 1},
    {"hit_vec3", hit<Vec3>, 1, 1},
    {"die_vec2", die<Vec2>},
    {"die_vec3", die<Vec3>},
    {"die_full_vec2", die_full<Vec2>},
    {"die_full_vec3", die_full<Vec3>},
    {"impact1_vec2", impact<Vec2, 1>, 2, 1},
    {"impact2_vec2", impact<Vec2, 2>, 3, 2},
    {"impact3_vec2", impact<Vec2, 3>, 4, 3},
    {"impact4_vec2", impact<Vec2, 4>, 5, 4},
    {"impact1_vec3", impact<Vec3, 1>, 2, 1},
    {"impact2_vec3", impact<Vec3, 2>, 3, 2},
    {"impact3_vec3", impact<Vec3, 3>, 4, 3},
    {"impact4_vec3", impact<Vec3, 4>, 5, 4},
    {"sweep1_vec2", sweep<Vec2, 1>, 2, 1},
    {"sweep2_vec2", sweep<Vec2, 2>, 3, 2},
    {"sweep3_vec2", sweep<Vec2, 3>, 4, 3},
    {"sweep4_vec2", sweep<Vec2, 4>, 5, 4},
    {"sweep1_vec3", sweep<Vec3, 1>, 2, 1},
    {"sweep2_vec3", sweep<Vec3, 2>, 3, 2},
    {"sweep3_vec3", sweep<Vec3, 3>, 4, 3},
    {"sweep4_vec3", sweep<Vec3, 4>, 5, 4},
    {"gather_i32", gather<int32_t>},
    {"gather_i64", gather<int64_t>},
    {"gather_f32", gather<float>},
    {"gather_vec2", gather<Vec2>},
    {"gather_vec3", gather<Vec3>},
};
} // namespace
