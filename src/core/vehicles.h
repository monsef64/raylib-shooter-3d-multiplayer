// vehicles.h -- driveable vehicles: arcade car simulation shared by the
// host (authoritative), client prediction and headless tests. Pure math
// against GameMap (no rendering/network types).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "player_physics.h"

namespace rc {

struct VehicleInput {
    float throttle = 0.0f; // -1 (reverse) .. 1 (full ahead)
    float steer = 0.0f;    // -1 (left) .. 1 (right)
    bool brake = false;    // handbrake: strong decel + sharper turn
};

struct Vehicle {
    uint8_t id = 0;
    Vec3 pos;              // centre, at ground level (wheels on support)
    float yaw = 0.0f;      // same convention as PlayerBody (0 = -Z)
    float speed = 0.0f;    // signed forward speed m/s
    float vy = 0.0f;       // vertical velocity while falling
    float steerVis = 0.0f; // smoothed steering for wheel rendering
    uint32_t driverId = 0; // 0 = parked
    uint8_t colorIdx = 0;
    Vec3 renderPos;      // client-side smoothed render pose
    float renderYaw = 0.0f;
    float ramCooldown = 0.0f;
};

inline Vec3 VehicleForward(float yaw) { return {std::sin(yaw), 0.0f, -std::cos(yaw)}; }
inline Vec3 VehicleRight(float yaw) { return {std::cos(yaw), 0.0f, std::sin(yaw)}; }

// Parked-vehicle paint colours (index by VehicleSpawn::colorIdx).
inline void VehicleColor(uint8_t idx, uint8_t &r, uint8_t &g, uint8_t &b) {
    static const uint8_t palette[][3] = {
        {178, 52, 44},   // red
        {52, 96, 168},   // blue
        {66, 128, 74},   // green
        {214, 170, 52},  // taxi yellow
        {222, 224, 228}, // white
        {52, 54, 60},    // graphite
    };
    const uint8_t *c = palette[idx % 6];
    r = c[0];
    g = c[1];
    b = c[2];
}

inline constexpr float kVehicleHalf = 1.15f; // footprint half-extent for probes

// Advance one vehicle by dt. Ground following uses GroundTopAt; water edges
// act as walls (cars cannot drive into the ocean), steep faces block via
// corner probes, curbs/steps up to 0.55 m are climbed.
inline void StepVehicle(Vehicle &v, const VehicleInput &in, float dt, const GameMap &map) {
    if (dt <= 0.0f) return;
    dt = std::min(dt, 0.05f);
    v.ramCooldown = std::max(0.0f, v.ramCooldown - dt);
    const Vec3 fwd = VehicleForward(v.yaw);
    const Vec3 right = VehicleRight(v.yaw);
    const float support = GroundTopAt(map, v.pos.x, v.pos.z, kVehicleHalf, v.pos.y);
    const bool overWater = support < kWaterLevel;

    // --- Vertical: fall to support, or sink when over the ocean ----------
    if (overWater) {
        const float targetY = map.seaFloorY + 0.3f;
        v.pos.y += (targetY - v.pos.y) * std::min(1.0f, 2.0f * dt);
        v.vy = 0.0f;
        v.speed *= std::exp(-2.5f * dt); // drowned engine, heavy drag
    } else if (v.pos.y > support + 0.02f) {
        v.vy -= kGravity * dt;
        v.pos.y += v.vy * dt;
        if (v.pos.y <= support) {
            v.pos.y = support;
            v.vy = 0.0f;
        }
    } else {
        v.pos.y = support;
        v.vy = 0.0f;
    }
    const bool grounded = !overWater && v.pos.y <= support + 0.35f;

    // --- Drive forces --------------------------------------------------------
    if (grounded) {
        float accel = in.throttle * 15.0f;
        const Vec3 aheadPos = v.pos + fwd * 2.6f;
        const float ahead = GroundTopAt(map, aheadPos.x, aheadPos.z, kVehicleHalf, v.pos.y);
        if (ahead >= kWaterLevel) accel -= ((ahead - support) / 2.6f) * 9.0f; // grade resistance
        v.speed += accel * dt;
        v.speed -= v.speed * 0.55f * dt; // drag
        if (in.brake) {
            const float dec = 18.0f * dt;
            v.speed = std::abs(v.speed) <= dec ? 0.0f : v.speed - std::copysign(dec, v.speed);
        } else if (in.throttle == 0.0f) {
            const float dec = 4.0f * dt; // rolling resistance
            v.speed = std::abs(v.speed) <= dec ? 0.0f : v.speed - std::copysign(dec, v.speed);
        }
        v.speed = ClampF(v.speed, -11.0f, 34.0f);
        const float steerPower = ClampF(std::abs(v.speed) / 9.0f, 0.0f, 1.0f) *
                                 (v.speed < 0.0f ? -1.0f : 1.0f);
        v.yaw += in.steer * steerPower * (in.brake ? 2.6f : 1.75f) * dt;
    }
    v.steerVis += (in.steer - v.steerVis) * (1.0f - std::exp(-8.0f * dt));

    // --- Move (with water-edge and obstacle blocking) ------------------------
    Vec3 next = v.pos;
    next.x += fwd.x * v.speed * dt;
    next.z += fwd.z * v.speed * dt;
    const float lim = map.halfSize - 2.0f;
    next.x = ClampF(next.x, -lim, lim);
    next.z = ClampF(next.z, -lim, lim);
    const float nextSupport = GroundTopAt(map, next.x, next.z, kVehicleHalf, v.pos.y);
    bool blocked = false;
    if (nextSupport < kWaterLevel && !overWater) {
        blocked = true; // shoreline: cars stop at the water's edge
    } else if (nextSupport > v.pos.y + 0.55f && !overWater) {
        blocked = true; // too steep / wall face
    } else {
        // Corner probes against boxes taller than a curb.
        const float cornerF = 1.85f, cornerR = 0.95f;
        const Vec3 corners[4] = {
            next + fwd * cornerF + right * cornerR, next + fwd * cornerF - right * cornerR,
            next - fwd * cornerF + right * cornerR, next - fwd * cornerF - right * cornerR};
        for (const Vec3 &c : corners) {
            Aabb probe{{c.x - 0.3f, v.pos.y + 0.15f, c.z - 0.3f},
                       {c.x + 0.3f, v.pos.y + 1.3f, c.z + 0.3f}};
            if (MaxTopOverlapping(map, probe) > v.pos.y + 0.55f) {
                blocked = true;
                break;
            }
        }
    }
    if (blocked) {
        v.speed *= -0.2f; // bounce back a little
        if (std::abs(v.speed) < 0.4f) v.speed = 0.0f;
    } else {
        v.pos.x = next.x;
        v.pos.z = next.z;
    }
}

} // namespace rc
