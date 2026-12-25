// weapons.h -- shared weapon definitions (client prediction, host validation
// and bots all read the same table so damage/rate/ammo can never drift).
#pragma once

#include <cstdint>

#include "math3d.h"

namespace rc {

enum class WeaponId : uint8_t { M4 = 0, Pistol = 1, Knife = 2, Sniper = 3, Grenade = 4, Count = 5 };

struct WeaponDef {
    const char *name;
    float fireInterval;     // seconds between shots/swings
    int magSize;            // 0 = melee / special handling (grenade uses carried count)
    float reloadTime;
    uint32_t damage;        // body damage
    uint32_t headshotDamage;
    float baseSpread;       // radians of random cone at standstill
    bool hitscan;
    float range;            // hitscan range / melee reach (metres)
    // Realistic recoil: per-shot camera climb (pitch rad), a yaw drift
    // pattern for the first shots of a burst (rad), random yaw jitter,
    // spread bloom growth per shot and camera recovery rate (1/s).
    float recoilPitch = 0.0f;
    float recoilPattern[7] = {};
    float recoilYawRand = 0.0f;
    float bloomPerShot = 0.0f;
    float bloomMax = 0.0f;
    float recoilRecover = 6.0f;
    float adsFov = 52.0f;   // camera FOV (deg) while aiming down sights
    float adsSpreadScale = 0.15f; // extra spread multiplier while fully ADS
};

inline constexpr WeaponDef kWeaponDefs[static_cast<size_t>(WeaponId::Count)] = {
    // name      interval  mag  reload  dmg  head  spread  hitscan  range
    {"M4",     0.11f,    30,  1.3f,   25,  55,  0.006f, true,    200.0f,
     0.0055f, {0.0f, -0.0008f, 0.0012f, -0.0016f, 0.0020f, -0.0024f, 0.0028f}, 0.0012f, 0.0035f, 0.018f, 5.0f, 52.0f},
    {"PISTOL", 0.30f,    12,  1.0f,   34,  75,  0.004f, true,    200.0f,
     0.010f,  {0.0f, -0.0010f, 0.0010f, -0.0010f, 0.0010f, 0.0f, 0.0f}, 0.0015f, 0.004f, 0.012f, 7.5f, 55.0f},
    {"KNIFE",  0.45f,     0,  0.0f,   55,  55,  0.0f,    false,   2.4f},
    {"SNIPER", 1.35f,     5,  2.6f,   95, 210,  0.0004f, true,   400.0f,
     0.035f,  {0.0f, -0.002f, 0.002f, -0.002f, 0.0f, 0.0f, 0.0f}, 0.002f, 0.010f, 0.020f, 3.0f, 24.0f, 0.05f},
    {"GRENADE", 0.70f,    0,  0.0f,    0,   0,  0.0f,    false,    0.0f},
};

struct RecoilImpulse {
    float pitch = 0.0f; // camera climb, radians (positive = muzzle rises)
    float yaw = 0.0f;   // camera drift, radians (positive = right)
};

// Per-shot recoil for a burst: strong pattern climb for the first rounds,
// then it settles to a sustained (reduced) climb. `randYaw` is -1..1.
inline RecoilImpulse RecoilForShot(const WeaponDef &d, int burstShot, float randYaw) {
    const int idx = burstShot < 7 ? burstShot : 6;
    const float scale = burstShot < 4 ? 1.0f : 0.75f;
    return {d.recoilPitch * scale, (d.recoilPattern[idx] + randYaw * d.recoilYawRand) * scale};
}

inline const WeaponDef &WeaponDefOf(WeaponId id) {
    return kWeaponDefs[static_cast<size_t>(id)];
}

// Grenade tuning: hand-thrown, gravity + bounce, timed fuse, splash damage.
inline constexpr float kGrenadeThrowSpeed = 18.0f;   // m/s along the aim direction
inline constexpr float kGrenadeUpBias = 2.4f;        // extra upward m/s arc
inline constexpr float kGrenadeGravity = 22.0f;      // m/s^2
inline constexpr float kGrenadeFuseSeconds = 2.5f;   // s until detonation
inline constexpr float kGrenadeBounce = 0.42f;       // velocity kept per bounce
inline constexpr float kGrenadeSplashRadius = 6.0f;  // metres
inline constexpr float kGrenadeMaxDamage = 95.0f;    // at point blank
inline constexpr int kGrenadesOnSpawn = 3;           // carried after every (re)spawn
inline constexpr float kGrenadeFireGateSeconds = 0.45f; // host anti-spam gate

// Health packs drop where a player/bot died: walk over one to heal.
inline constexpr int kHealthPackHeal = 50;              // HP restored (capped at 100)
inline constexpr double kHealthPackLifetimeSeconds = 30.0; // despawn delay
inline constexpr int kMaxHealthPacks = 64;              // oldest dropped when exceeded

// Armor: vests spawn at random ground spots and absorb most damage.
// While armor lasts, only (1 - kArmorAbsorbFrac) of incoming damage reaches
// health and the vest loses kArmorAbsorbFrac * damage points.
inline constexpr int kArmorMax = 100;
inline constexpr float kArmorAbsorbFrac = 0.65f;
inline constexpr int kArmorPickupCount = 3;
inline constexpr double kArmorPickupRespawnSeconds = 20.0;

// The sniper pickup sits in the middle of the central platform (top y = 1.5):
// first living player to touch it gets the sniper; it respawns 20 s later.
inline const Vec3 kSniperPickupPos{0.0f, 1.5f, 0.0f};
inline constexpr float kSniperPickupRespawnSeconds = 20.0f;

} // namespace rc
