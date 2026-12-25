// player_physics.h -- deterministic character controller (AABB vs. map boxes).
// Pure simulation: no rendering/network types, so host + tests share it.
#pragma once

#include "map.h"

namespace rc {

inline constexpr float kPlayerHalf = 0.35f;      // xz half-extent
inline constexpr float kPlayerHeight = 1.8f;     // standing height
inline constexpr float kCrouchHeight = 1.15f;    // crouched height
inline constexpr float kEyeHeight = 1.62f;       // eye above feet, standing
inline constexpr float kCrouchEyeHeight = 1.0f;  // eye above feet, crouched
inline constexpr float kWalkSpeed = 5.4f;
inline constexpr float kSprintMul = 1.38f;
inline constexpr float kCrouchMul = 0.55f;
inline constexpr float kGravity = 22.0f;
inline constexpr float kJumpVelocity = 8.2f;
inline constexpr float kDodgeDuration = 0.38f;  // s of dodge-roll burst
inline constexpr float kDodgeSpeed = 11.5f;     // m/s at burst start (decays to 55%)
inline constexpr float kDodgeCooldown = 1.05f;  // s of cooldown after a dodge
inline constexpr float kStepHeight = 0.55f;      // auto-step up to this (stairs)
inline constexpr float kAirAccel = 10.0f;        // Half-Life sv_accelerate-style air accel
inline constexpr float kWaterLevel = -0.35f;     // swim surface (ocean maps: seaFloorY < this)

struct PlayerBody {
    Vec3 pos;                 // feet centre
    Vec3 vel;                 // m/s
    float yaw = 0.0f;         // see math3d.h convention
    float pitch = 0.0f;
    bool grounded = false;
    bool crouch = false;
    bool swimming = false; // set by StepBody while treading/swimming in ocean maps
    bool noclip = false; // console cheat: fly through the world, no collision
    float walkPhase = 0.0f;   // for leg swing animation (render layer)
    float dodgeT = 0.0f;      // seconds of dodge-roll remaining (0 = none)
    float dodgeCool = 0.0f;   // seconds until the next dodge may trigger
    Vec3 dodgeDir{0, 0, 0};   // world-space dodge direction (horizontal)

    float Height() const { return crouch ? kCrouchHeight : kPlayerHeight; }
    Vec3 Eye() const { return {pos.x, pos.y + (crouch ? kCrouchEyeHeight : kEyeHeight), pos.z}; }
};

inline Aabb PlayerAabb(const Vec3 &feet, float height) {
    return {{feet.x - kPlayerHalf, feet.y, feet.z - kPlayerHalf},
            {feet.x + kPlayerHalf, feet.y + height, feet.z + kPlayerHalf}};
}
inline Aabb PlayerAabb(const PlayerBody &b) { return PlayerAabb(b.pos, b.Height()); }

struct MoveInput {
    Vec3 wishDir;   // world-space desired horizontal move direction (xz), may be zero
    bool jump = false;
    bool crouch = false;
    bool dodge = false; // dodge-roll triggered this step (C while sprinting)
    float speedMul = 1.0f; // sprint 1.38, crouch handled internally via kCrouchMul
};

// Advance the body by dt against the map. Movement is resolved axis-by-axis
// (Y, then X, then Z) which gives clean wall sliding; horizontal penetration
// of <= kStepHeight is stepped onto (stairs / platform steps / low crates).
void StepBody(PlayerBody &body, const MoveInput &input, float dt, const GameMap &map);

// True if a player AABB at `feet` (with `height`) intersects no map box
// and does not go below the map's floor plane (seaFloorY).
bool BodyCollides(const GameMap &map, const Vec3 &feet, float height);

// Highest box top at or below refY + kStepHeight overlapping the XZ square
// [x-half, x+half] x [z-half, z+half]; falls back to the map floor plane
// (seaFloorY) when no box qualifies. Used for grounding, swimming support,
// vehicle ride height and safe spawn placement.
float GroundTopAt(const GameMap &map, float x, float z, float half, float refY);

// Highest box top among all boxes overlapping `aabb` (or -infinity if none).
float MaxTopOverlapping(const GameMap &map, const Aabb &aabb);

} // namespace rc
