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
};

inline constexpr WeaponDef kWeaponDefs[static_cast<size_t>(WeaponId::Count)] = {
    // name      interval  mag  reload  dmg  head  spread  hitscan  range
    {"M4",     0.11f,    30,  1.3f,   25,  55,  0.006f, true,    200.0f},
    {"PISTOL", 0.30f,    12,  1.0f,   34,  75,  0.004f, true,    200.0f},
    {"KATANA", 0.45f,     0,  0.0f,   55,  55,  0.0f,    false,   2.4f},
    {"RPG",    0.90f,     1,  2.2f,    0,   0,  0.0f,    false,   200.0f},
};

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
