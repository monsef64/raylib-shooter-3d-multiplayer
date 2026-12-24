// bot_vision.h -- field-of-view test for bot "eyes".
// A bot only sees a target inside its vision cone (half-angle around its
// facing direction); very close targets are also sensed (peripheral/
// proximity sense) so a player sneaking point-blank behind a bot still
// gets noticed -- but someone behind a bot at range is invisible to it.
#pragma once

#include <cmath>

#include "math3d.h"

namespace rc {

// Returns the cosine of the half-angle for a full FOV cone in degrees.
inline float CosHalfFov(float fovDegrees) {
    return std::cos(fovDegrees * 0.5f * 3.14159265f / 180.0f);
}

// True when `targetPos` lies within `halfAngleRad` of the facing direction
// defined by `yaw` (yaw 0 = -Z, forward = {sin(yaw), 0, -cos(yaw)}), or
// when the target is within `proximityRadius` (horizontal distance).
inline bool InFieldOfView(const Vec3 &botPos, float yaw, const Vec3 &targetPos,
                          float halfAngleRad, float proximityRadius) {
    Vec3 to{targetPos.x - botPos.x, 0.0f, targetPos.z - botPos.z};
    float distSq = LengthSq(to);
    float proxSq = proximityRadius * proximityRadius;
    if (distSq <= proxSq) return true;
    if (distSq < 1e-8f) return true;
    float dist = std::sqrt(distSq);
    Vec3 fwd{std::sin(yaw), 0.0f, -std::cos(yaw)};
    float dot = (to.x * fwd.x + to.z * fwd.z) / dist;
    return dot >= std::cos(halfAngleRad);
}

} // namespace rc
