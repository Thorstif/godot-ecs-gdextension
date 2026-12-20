// Built-in kernels, registered through the same API game packages use.
// Each step is one multiply and one separate add; build flags forbid
// contraction into FMA, so the section 10 parity traces stay bit-exact.
#include "native.hpp"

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
};
} // namespace
