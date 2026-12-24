// math3d.h -- tiny dependency-free 3D math used by the simulation core.
// Keeping this free of raylib types lets the map / physics / protocol code
// be unit-tested headlessly (see tests/core_tests.cpp).
#pragma once

#include <algorithm>
#include <cmath>

namespace rc {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    Vec3() = default;
    Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}

    Vec3 operator+(const Vec3 &o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3 &o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    Vec3 &operator+=(const Vec3 &o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3 &operator-=(const Vec3 &o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    Vec3 &operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
    bool operator==(const Vec3 &o) const { return x == o.x && y == o.y && z == o.z; }
};

inline Vec3 operator*(float s, const Vec3 &v) { return v * s; }
inline float Dot(const Vec3 &a, const Vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(const Vec3 &a, const Vec3 &b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float LengthSq(const Vec3 &v) { return Dot(v, v); }
inline float Length(const Vec3 &v) { return std::sqrt(LengthSq(v)); }
inline Vec3 Normalize(const Vec3 &v) {
    float len = Length(v);
    if (len < 1e-8f) return {0, 0, 0};
    return v / len;
}
inline Vec3 LerpVec(const Vec3 &a, const Vec3 &b, float t) { return a + (b - a) * t; }
inline float ClampF(float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); }
inline float LerpF(float a, float b, float t) { return a + (b - a) * t; }

inline constexpr float kPi = 3.14159265359f;
inline constexpr float kDeg2Rad = kPi / 180.0f;
inline constexpr float kRad2Deg = 180.0f / kPi;

// Wrap an angle to [-pi, pi].
inline float WrapAngle(float a) {
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

// Frame-rate independent shortest-arc interpolation between two yaw angles.
// `rate` is roughly "per second" (values ~10-15 feel snappy but smooth).
inline float AngleDamp(float a, float b, float rate, float dt) {
    float diff = WrapAngle(b - a);
    float t = 1.0f - std::exp(-rate * dt);
    return WrapAngle(a + diff * t);
}

struct Aabb {
    Vec3 min;
    Vec3 max;
};

inline bool Overlaps(const Aabb &a, const Aabb &b) {
    return a.min.x < b.max.x && a.max.x > b.min.x &&
           a.min.y < b.max.y && a.max.y > b.min.y &&
           a.min.z < b.max.z && a.max.z > b.min.z;
}

// Slab test: ray (origin, unit-ish dir) vs AABB. Returns earliest t in
// [0, maxDist], or -1.0f on miss. If the origin is inside the box, t == 0.
inline float RayAabbT(const Vec3 &origin, const Vec3 &dir, const Aabb &box, float maxDist) {
    float tmin = 0.0f;
    float tmax = maxDist;
    const float o[3] = {origin.x, origin.y, origin.z};
    const float d[3] = {dir.x, dir.y, dir.z};
    const float lo[3] = {box.min.x, box.min.y, box.min.z};
    const float hi[3] = {box.max.x, box.max.y, box.max.z};
    for (int i = 0; i < 3; i++) {
        if (std::abs(d[i]) < 1e-8f) {
            if (o[i] < lo[i] || o[i] > hi[i]) return -1.0f;
        } else {
            float inv = 1.0f / d[i];
            float t0 = (lo[i] - o[i]) * inv;
            float t1 = (hi[i] - o[i]) * inv;
            if (inv < 0.0f) std::swap(t0, t1);
            tmin = std::max(tmin, t0);
            tmax = std::min(tmax, t1);
            if (tmax < tmin) return -1.0f;
        }
    }
    return tmin;
}

// Yaw convention used across the whole game:
//   yaw = 0 faces -Z ("north"), forward = (sin(yaw), 0, -cos(yaw)) on ground.
// Pitch is positive looking up. Full 3D forward:
inline Vec3 ForwardFromYawPitch(float yaw, float pitch) {
    float cp = std::cos(pitch);
    return {std::sin(yaw) * cp, std::sin(pitch), -std::cos(yaw) * cp};
}
inline Vec3 RightFromYaw(float yaw) { return {std::cos(yaw), 0.0f, std::sin(yaw)}; }

} // namespace rc
