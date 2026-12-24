#include "player_physics.h"

#include <algorithm>
#include <cmath>

namespace rc {
namespace {

bool CollidesAny(const GameMap &map, const Aabb &a) {
    for (const MapBox &box : map.boxes) {
        if (Overlaps(a, box.bounds)) return true;
    }
    return false;
}

// Try to step up onto a box whose top is at most kStepHeight above the feet.
// `feet` is the would-be position after the horizontal move. If stepping up
// is free (no overlap at the raised position), feet.y is raised and we
// report success so the caller keeps the horizontal move.
bool TryStepUp(const GameMap &map, PlayerBody &body, Vec3 &feet, float height) {
    Aabb moved = PlayerAabb(feet, height);
    for (const MapBox &box : map.boxes) {
        if (!Overlaps(moved, box.bounds)) continue;
        float top = box.bounds.max.y;
        float rise = top - body.pos.y;
        if (rise <= 0.01f || rise > kStepHeight) continue;
        Vec3 raised = feet;
        raised.y = top;
        if (!CollidesAny(map, PlayerAabb(raised, height))) {
            feet = raised;
            return true;
        }
    }
    return false;
}

} // namespace

bool BodyCollides(const GameMap &map, const Vec3 &feet, float height) {
    if (feet.y < 0.0f) return true;
    return CollidesAny(map, PlayerAabb(feet, height));
}

void StepBody(PlayerBody &body, const MoveInput &input, float dt, const GameMap &map) {
    if (dt <= 0.0f) return;
    dt = std::min(dt, 0.05f);

    body.crouch = input.crouch;
    const float height = body.Height();

    // --- Horizontal velocity: accelerate toward wish*speed ----------------
    Vec3 wish = input.wishDir;
    wish.y = 0.0f;
    float wishLen = Length(wish);
    if (wishLen > 1.0f) wish = wish / wishLen;
    float speed = kWalkSpeed * input.speedMul * (body.crouch ? kCrouchMul : 1.0f);
    Vec3 targetVel = wish * speed;

    const float accel = body.grounded ? 14.0f : 3.5f; // snappy ground, drifty air
    float blend = 1.0f - std::exp(-accel * dt);
    body.vel.x = LerpF(body.vel.x, targetVel.x, blend);
    body.vel.z = LerpF(body.vel.z, targetVel.z, blend);

    // --- Gravity + jump ----------------------------------------------------
    body.vel.y -= kGravity * dt;
    if (input.jump && body.grounded) {
        body.vel.y = kJumpVelocity;
        body.grounded = false;
    }
    if (body.vel.y < -40.0f) body.vel.y = -40.0f; // terminal velocity

    const Vec3 start = body.pos;
    bool wasGrounded = body.grounded;

    // --- Y axis ------------------------------------------------------------
    {
        Vec3 next = body.pos;
        next.y += body.vel.y * dt;
        if (next.y <= 0.0f) {
            next.y = 0.0f;
            body.vel.y = 0.0f;
            body.grounded = true;
        } else if (CollidesAny(map, PlayerAabb(next, height))) {
            if (body.vel.y < 0.0f) {
                // Land on the highest box top we penetrated this step.
                float landY = body.pos.y;
                Aabb test = PlayerAabb(next, height);
                for (const MapBox &box : map.boxes) {
                    if (Overlaps(test, box.bounds) && box.bounds.max.y <= body.pos.y + kStepHeight + 0.4f &&
                        box.bounds.max.y > landY) {
                        landY = box.bounds.max.y;
                    }
                }
                Vec3 landed = next;
                landed.y = landY;
                if (landY > body.pos.y && !CollidesAny(map, PlayerAabb(landed, height))) {
                    next = landed;
                    body.grounded = true;
                } else {
                    next.y = body.pos.y; // stay
                }
                body.vel.y = 0.0f;
            } else {
                next.y = body.pos.y; // bonked ceiling
                body.vel.y = 0.0f;
            }
            if (next.y == body.pos.y) body.grounded = wasGrounded && body.vel.y <= 0.0f;
        } else {
            body.grounded = false;
        }
        body.pos.y = next.y;
    }

    // --- X axis ------------------------------------------------------------
    {
        Vec3 next = body.pos;
        next.x += body.vel.x * dt;
        if (CollidesAny(map, PlayerAabb(next, height))) {
            if (!TryStepUp(map, body, next, height)) {
                next.x = body.pos.x;
                body.vel.x = 0.0f;
            }
        }
        body.pos.x = next.x;
        body.pos.y = next.y;
    }

    // --- Z axis ------------------------------------------------------------
    {
        Vec3 next = body.pos;
        next.z += body.vel.z * dt;
        if (CollidesAny(map, PlayerAabb(next, height))) {
            if (!TryStepUp(map, body, next, height)) {
                next.z = body.pos.z;
                body.vel.z = 0.0f;
            }
        }
        body.pos.z = next.z;
        if (next.y > body.pos.y) body.grounded = true; // stepped up onto something
        body.pos.y = next.y;
    }

    // --- Safety clamps -------------------------------------------------------
    const float lim = map.halfSize - kPlayerHalf;
    body.pos.x = ClampF(body.pos.x, -lim, lim);
    body.pos.z = ClampF(body.pos.z, -lim, lim);
    if (body.pos.y < 0.0f) {
        body.pos.y = 0.0f;
        body.vel.y = 0.0f;
        body.grounded = true;
    }

    // Walk-cycle phase (proportional to horizontal speed).
    float hSpeed = std::sqrt(body.vel.x * body.vel.x + body.vel.z * body.vel.z);
    if (body.grounded) body.walkPhase += dt * hSpeed * 1.6f;
    (void)start;
}

} // namespace rc
