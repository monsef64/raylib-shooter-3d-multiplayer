// weapons.h -- shared weapon definitions (client prediction, host validation
// and bots all read the same table so damage/rate/ammo can never drift).
#pragma once

#include <cstdint>

#include "math3d.h"

namespace rc {

enum class WeaponId : uint8_t { M4 = 0, Pistol = 1, Katana = 2, Rpg = 3, Count = 4 };

struct WeaponDef {
    const char *name;
    float fireInterval;     // seconds between shots/swings
    int magSize;            // 0 = melee / special handling (RPG uses rockets)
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
};

inline constexpr WeaponDef kWeaponDefs[static_cast<size_t>(WeaponId::Count)] = {
    // name      interval  mag  reload  dmg  head  spread  hitscan  range
    {"M4",     0.11f,    30,  1.3f,   25,  55,  0.006f, true,    200.0f,
     0.0055f, {0.0f, -0.0008f, 0.0012f, -0.0016f, 0.0020f, -0.0024f, 0.0028f}, 0.0012f, 0.0035f, 0.018f, 6.0f},
    {"PISTOL", 0.30f,    12,  1.0f,   34,  75,  0.004f, true,    200.0f,
     0.010f,  {0.0f, -0.0010f, 0.0010f, -0.0010f, 0.0010f, 0.0f, 0.0f}, 0.0015f, 0.004f, 0.012f, 9.0f},
    {"KATANA", 0.45f,     0,  0.0f,   55,  55,  0.0f,    false,   2.4f},
    {"RPG",    0.90f,     1,  2.2f,    0,   0,  0.0f,    false,   200.0f},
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

// RPG tuning.
inline constexpr float kRocketSpeed = 42.0f;        // m/s
inline constexpr float kRocketSplashRadius = 6.5f;  // metres
inline constexpr float kRocketMaxDamage = 110.0f;   // at point blank
inline constexpr int kRpgRocketsOnPickup = 3;       // total (1 loaded + 2 reserve)

// The RPG pickup sits in the middle of the central platform (top y = 1.5).
inline const Vec3 kRpgPickupPos{0.0f, 1.5f, 0.0f};
inline constexpr float kRpgPickupRespawnSeconds = 20.0f;

} // namespace rc
