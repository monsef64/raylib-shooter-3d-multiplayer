#include "player_physics.h"

#include <algorithm>
#include <cmath>

namespace rc {
namespace {

// Visit collidable boxes whose grid cells overlap `area` (each box is indexed
// in every cell its AABB covers, so any box overlapping `area` is guaranteed
// to appear; duplicates across cells are harmless for these queries).
// Falls back to a full scan when the map has no grid (or the area is huge),
// keeping behaviour identical for hand-built maps.
template <typename F>
void ForEachBoxNear(const GameMap &map, const Aabb &area, F &&fn) {
    if (map.boxGrid.empty()) {
        for (size_t i = 0; i < map.boxes.size(); i++)
            if (fn(static_cast<int>(i))) return;
        return;
    }
    int x0 = BoxGridCellOf(area.min.x), x1 = BoxGridCellOf(area.max.x);
    int z0 = BoxGridCellOf(area.min.z), z1 = BoxGridCellOf(area.max.z);
    if ((x1 - x0) + (z1 - z0) > 512) { // huge area: full scan is cheaper
        for (size_t i = 0; i < map.boxes.size(); i++)
            if (fn(static_cast<int>(i))) return;
        return;
    }
    for (int cx = x0; cx <= x1; cx++) {
        for (int cz = z0; cz <= z1; cz++) {
            auto it = map.boxGrid.find(BoxGridKey(cx, cz));
            if (it == map.boxGrid.end()) continue;
            for (int idx : it->second)
                if (fn(idx)) return;
        }
    }
}

bool CollidesAny(const GameMap &map, const Aabb &a) {
    bool hit = false;
    ForEachBoxNear(map, a, [&](int idx) {
        if (Overlaps(a, map.boxes[static_cast<size_t>(idx)].bounds)) {
            hit = true;
            return true; // stop early
        }
        return false;
    });
    return hit;
}

// Try to step up onto a box whose top is at most kStepHeight above the feet.
// `feet` is the would-be position after the horizontal move. If stepping up
// is free (no overlap at the raised position), feet.y is raised and we
// report success so the caller keeps the horizontal move.
bool TryStepUp(const GameMap &map, PlayerBody &body, Vec3 &feet, float height) {
    Aabb moved = PlayerAabb(feet, height);
    bool stepped = false;
    ForEachBoxNear(map, moved, [&](int idx) {
        const MapBox &box = map.boxes[static_cast<size_t>(idx)];
        if (!Overlaps(moved, box.bounds)) return false;
        float top = box.bounds.max.y;
        float rise = top - body.pos.y;
        if (rise <= 0.01f || rise > kStepHeight) return false;
        Vec3 raised = feet;
        raised.y = top;
        if (!CollidesAny(map, PlayerAabb(raised, height))) {
            feet = raised;
            stepped = true;
            return true; // stop early
        }
        return false;
    });
    return stepped;
}

} // namespace

bool BodyCollides(const GameMap &map, const Vec3 &feet, float height) {
    if (feet.y < map.seaFloorY) return true;
    return CollidesAny(map, PlayerAabb(feet, height));
}

float MaxTopOverlapping(const GameMap &map, const Aabb &aabb) {
    float best = -1e30f;
    ForEachBoxNear(map, aabb, [&](int idx) {
        const MapBox &box = map.boxes[static_cast<size_t>(idx)];
        if (Overlaps(aabb, box.bounds) && box.bounds.max.y > best) best = box.bounds.max.y;
        return false;
    });
    return best;
}

float GroundTopAt(const GameMap &map, float x, float z, float half, float refY) {
    float best = map.seaFloorY;
    const float maxTop = refY + kStepHeight;
    Aabb probe{{x - half, refY - 1000.0f, z - half}, {x + half, refY + 1000.0f, z + half}};
    ForEachBoxNear(map, probe, [&](int idx) {
        const MapBox &box = map.boxes[static_cast<size_t>(idx)];
        if (box.bounds.max.x <= probe.min.x || box.bounds.min.x >= probe.max.x ||
            box.bounds.max.z <= probe.min.z || box.bounds.min.z >= probe.max.z)
            return false;
        float top = box.bounds.max.y;
        if (top <= maxTop && top > best) best = top;
        return false;
    });
    return best;
}

void StepBody(PlayerBody &body, const MoveInput &input, float dt, const GameMap &map) {
    if (dt <= 0.0f) return;
    dt = std::min(dt, 0.05f);
    if (body.dodgeCool > 0.0f) body.dodgeCool -= dt;
    if (body.dodgeT > 0.0f) body.dodgeT -= dt;

    // Cheat noclip: fly freely in the wish direction (jump = up, crouch =
    // down), ignoring all collision. Bounds are kept generous so you can
    // leave the arena to look around, but not get lost in infinity.
    if (body.noclip) {
        Vec3 wish = input.wishDir;
        wish.y = 0.0f;
        float wl = Length(wish);
        if (wl > 1.0f) wish = wish / wl;
        float sp = kWalkSpeed * 2.2f * input.speedMul;
        Vec3 target = wish * sp;
        if (input.jump) target.y += sp * 0.85f;
        if (input.crouch) target.y -= sp * 0.85f;
        float blend = 1.0f - std::exp(-10.0f * dt);
        body.vel.x = LerpF(body.vel.x, target.x, blend);
        body.vel.y = LerpF(body.vel.y, target.y, blend);
        body.vel.z = LerpF(body.vel.z, target.z, blend);
        body.pos += body.vel * dt;
        float lim = map.halfSize + 12.0f;
        body.pos.x = ClampF(body.pos.x, -lim, lim);
        body.pos.z = ClampF(body.pos.z, -lim, lim);
        body.pos.y = ClampF(body.pos.y, map.seaFloorY - 1.0f, 60.0f);
        body.grounded = false;
        body.swimming = false;
        body.crouch = input.crouch;
        float hs = std::sqrt(body.vel.x * body.vel.x + body.vel.z * body.vel.z);
        body.walkPhase += dt * hs * 1.6f;
        return;
    }

    body.crouch = input.crouch;
    const float height = body.Height();

    // Ground support under the feet + ocean/swim state. On land maps
    // (seaFloorY == 0) supportY never drops below 0, which reproduces the
    // old global ground-plane behaviour exactly.
    const float supportY = GroundTopAt(map, body.pos.x, body.pos.z, kPlayerHalf, body.pos.y);
    const bool oceanMap = map.seaFloorY < kWaterLevel - 0.01f;
    const bool inWater =
        oceanMap && body.pos.y < kWaterLevel && supportY < kWaterLevel;
    body.swimming = inWater;

    if (inWater) {
        // --- Swimming: draggy horizontal swim, buoyancy vertical -----------
        // jump = swim up, crouch = dive; no input = gentle sink. The feet
        // cap at treading height (head above water) unless standing on a
        // submerged ledge (supportY higher). Shore climb-out lets swimmers
        // haul onto banks whose tops are within reach of the surface.
        Vec3 wish = input.wishDir;
        wish.y = 0.0f;
        float wl = Length(wish);
        if (wl > 1.0f) wish = wish / wl;
        const float swimSpeed =
            kWalkSpeed * 0.62f * (input.speedMul > 1.05f ? 1.3f : 1.0f);
        const float blendH = 1.0f - std::exp(-3.2f * dt);
        body.vel.x = LerpF(body.vel.x, wish.x * swimSpeed, blendH);
        body.vel.z = LerpF(body.vel.z, wish.z * swimSpeed, blendH);
        const float targetY = input.jump ? 2.6f : (input.crouch ? -2.6f : -0.5f);
        body.vel.y = LerpF(body.vel.y, targetY, 1.0f - std::exp(-5.0f * dt));
        const float yCap = std::max(supportY, kWaterLevel - 1.05f);
        body.pos.y = ClampF(body.pos.y + body.vel.y * dt, map.seaFloorY + 0.25f, yCap);
        if (body.pos.y >= yCap - 0.001f && body.vel.y > 0.0f) body.vel.y = 0.0f;

        auto swimMove = [&](float dx, float dz) {
            Vec3 next = body.pos;
            next.x += dx;
            next.z += dz;
            if (!CollidesAny(map, PlayerAabb(next, height))) {
                body.pos.x = next.x;
                body.pos.z = next.z;
                return;
            }
            // Blocked: try climbing onto a shore/ledge top near the surface.
            float climbTop = -1e30f;
            Aabb test = PlayerAabb(next, height);
            ForEachBoxNear(map, test, [&](int idx) {
                const MapBox &box = map.boxes[static_cast<size_t>(idx)];
                float top = box.bounds.max.y;
                if (Overlaps(test, box.bounds) && top <= kWaterLevel + 0.8f && top > climbTop)
                    climbTop = top;
                return false;
            });
            if (climbTop > -1e29f && climbTop <= body.pos.y + 2.2f) {
                Vec3 raised{next.x, climbTop, next.z};
                body.pos.y = climbTop;
                body.vel.y = 0.0f;
                if (!CollidesAny(map, PlayerAabb(raised, height))) {
                    body.pos.x = next.x;
                    body.pos.z = next.z;
                }
            }
        };
        swimMove(body.vel.x * dt, 0.0f);
        swimMove(0.0f, body.vel.z * dt);
        body.grounded = false;
        const float lim = map.halfSize - kPlayerHalf;
        body.pos.x = ClampF(body.pos.x, -lim, lim);
        body.pos.z = ClampF(body.pos.z, -lim, lim);
        float hs = std::sqrt(body.vel.x * body.vel.x + body.vel.z * body.vel.z);
        body.walkPhase += dt * hs * 1.1f;
        return;
    }

    // --- Horizontal velocity: Half-Life style ground friction + air accel ---
    // Grounded (and not jump-starting): friction-blend toward wish*speed.
    // Airborne (and on the exact jump frame): Quake/HL "accelerate" adds
    // speed along the wish direction only up to the wish speed projected
    // onto it -- so strafing perpendicular to travel Keeps Building Speed,
    // and holding jump re-jumps the instant we land, skipping ground
    // friction that frame. Together that is bunny-hopping.
    Vec3 wish = input.wishDir;
    wish.y = 0.0f;
    float wishLen = Length(wish);
    if (wishLen > 1.0f) wish = wish / wishLen;
    wishLen = Length(wish);
    float speed = kWalkSpeed * input.speedMul * (body.crouch ? kCrouchMul : 1.0f);

    const bool wantJump = input.jump && body.grounded;

    // Dodge-roll: while sprinting (speedMul > 1 = running, not walking),
    // grounded and upright, a dodge request bursts horizontal velocity
    // along the wish direction for kDodgeDuration, then cools down.
    if (input.dodge && body.dodgeCool <= 0.0f && body.dodgeT <= 0.0f && body.grounded &&
        !body.crouch && input.speedMul > 1.05f && wishLen > 0.05f) {
        body.dodgeDir = wish / wishLen;
        body.dodgeT = kDodgeDuration;
        body.dodgeCool = kDodgeDuration + kDodgeCooldown;
    }
    if (body.dodgeT > 0.0f) {
        const float dk = body.dodgeT / kDodgeDuration;
        const float dsp = kDodgeSpeed * (0.55f + 0.45f * dk);
        body.vel.x = body.dodgeDir.x * dsp;
        body.vel.z = body.dodgeDir.z * dsp;
    } else if (body.grounded && !wantJump) {
        Vec3 targetVel = wish * speed;
        const float accel = wishLen > 0.01f ? 14.0f : 10.0f; // friction with no input
        float blend = 1.0f - std::exp(-accel * dt);
        body.vel.x = LerpF(body.vel.x, targetVel.x, blend);
        body.vel.z = LerpF(body.vel.z, targetVel.z, blend);
    } else if (wishLen > 0.01f) {
        Vec3 wishDir = wish / wishLen;
        float current = body.vel.x * wishDir.x + body.vel.z * wishDir.z;
        float addSpeed = speed - current;
        if (addSpeed > 0.0f) {
            float accelSpeed = kAirAccel * speed * dt;
            float applied = std::min(accelSpeed, addSpeed);
            body.vel.x += wishDir.x * applied;
            body.vel.z += wishDir.z * applied;
        }
    }

    // --- Gravity + jump ------------------------------------------------------
    body.vel.y -= kGravity * dt;
    if (wantJump) {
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
        if (body.vel.y <= 0.0f && next.y <= supportY) {
            next.y = supportY;
            body.vel.y = 0.0f;
            body.grounded = true;
        } else if (CollidesAny(map, PlayerAabb(next, height))) {
            if (body.vel.y < 0.0f) {
                // Land on the highest box top we penetrated this step.
                float landY = body.pos.y;
                Aabb test = PlayerAabb(next, height);
                ForEachBoxNear(map, test, [&](int idx) {
                    const MapBox &box = map.boxes[static_cast<size_t>(idx)];
                    if (Overlaps(test, box.bounds) && box.bounds.max.y <= body.pos.y + kStepHeight + 0.4f &&
                        box.bounds.max.y > landY) {
                        landY = box.bounds.max.y;
                    }
                    return false;
                });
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

    // --- Snap-down -----------------------------------------------------------
    // Walking down a step/ledge of <= kStepHeight should stay grounded. Without
    // this, the first frame past the edge is airborne (ground friction off,
    // air-accel on), the next frame lands again -- the grounded flag flickers
    // every step and horizontal speed pulses: the "frictioning on ground" feel.
    if (!body.grounded && wasGrounded && body.vel.y <= 0.0f) {
        float bestTop = (supportY >= body.pos.y - kStepHeight && supportY < body.pos.y)
                            ? supportY
                            : -1e30f; // support surface underfoot
        Aabb feetBox = PlayerAabb(body.pos, height);
        ForEachBoxNear(map, feetBox, [&](int idx) {
            const MapBox &box = map.boxes[static_cast<size_t>(idx)];
            if (!Overlaps(feetBox, box.bounds)) return false;
            float top = box.bounds.max.y;
            if (top <= body.pos.y + 0.01f && top >= body.pos.y - kStepHeight && top > bestTop)
                bestTop = top;
            return false;
        });
        if (bestTop > -1e29f && bestTop < body.pos.y) {
            body.pos.y = bestTop;
            body.vel.y = 0.0f;
            body.grounded = true;
        }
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
    if (body.pos.y < map.seaFloorY) {
        body.pos.y = map.seaFloorY;
        body.vel.y = 0.0f;
        body.grounded = true;
    }

    // Walk-cycle phase (proportional to horizontal speed).
    float hSpeed = std::sqrt(body.vel.x * body.vel.x + body.vel.z * body.vel.z);
    if (body.grounded) body.walkPhase += dt * hSpeed * 1.6f;
    (void)start;
}

} // namespace rc
