// settings.h -- persisted client settings (save.cfg, plain key=value).
#pragma once

#include <string>

namespace rc {

struct Settings {
    float mouseSens = 1.0f;   // multiplier on raw mouse delta
    float volume = 0.8f;      // master volume 0..1
    std::string playerName;   // empty = use Steam persona / generated name
    int bots = 3;             // bots added by a host (0..100000)
    int mapId = 0;            // selected map: 0 = BLOCKYARD arena (default), 1 = CITY
    int botSkill = 1;         // bot difficulty preset 0..3 (Novice..Elite)
    bool showMinimap = true;
    bool realisticGraphics = false;
    bool lightShafts = true;  // volumetric god-rays (graphics option)
    bool vsync = true;        // FLAG_VSYNC_HINT at startup (restart to apply)
    // Remappable keys (raylib key codes; 0 = unbound). Defaults match the
    // historical fixed bindings.
    int jumpKey = 32;       // SPACE
    int crouchKey = 341;    // LEFT_CONTROL
    int sprintKey = 340;    // LEFT_SHIFT
    int reloadKey = 82;     // R
    int leanLeftKey = 81;   // Q
    int leanRightKey = 69;  // E
    int interactKey = 70;   // F (vehicles) // enhanced textures/sky/fog (off by default)
    // FBX first-person viewmodels (ufbx). Empty path = auto-discover
    // assets/models/viewmodels/<weapon>.fbx at startup. The vm_* tune is
    // applied in camera space on top of the built-in gun placement.
    std::string viewmodelM4;
    std::string viewmodelPistol;
    std::string viewmodelKnife;
    std::string viewmodelSniper;
    std::string viewmodelGrenade;
    // Per-weapon placement tune (index = WeaponId: m4/pistol/knife/sniper/
    // grenade). Legacy global vm_offset_*/vm_yaw/... keys still load and
    // apply to every weapon; per-weapon vm_<name>_x/... keys override.
    float vmOffX[5] = {};
    float vmOffY[5] = {};
    float vmOffZ[5] = {};
    float vmYaw[5] = {};
    float vmPitch[5] = {};
    float vmRoll[5] = {};
    float vmScale[5] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    // Per-weapon animation overrides (index [weapon][action], action order:
    // idle, shoot, ads, adsfire, reload, equip, holster, melee, throw,
    // walk, run, jump). Value = FBX stack name; empty = auto-detect by name.
    std::string vmAnim[5][12];

    bool Load(const std::string &path = "save.cfg");
    bool Save(const std::string &path = "save.cfg") const;
};

} // namespace rc
