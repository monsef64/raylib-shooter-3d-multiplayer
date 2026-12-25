#include "settings.h"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace rc {
namespace {

std::string Trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

} // namespace

bool Settings::Load(const std::string &path) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));
        try {
            if (key == "mouse_sens") mouseSens = std::stof(val);
            else if (key == "volume") volume = std::stof(val);
            else if (key == "player_name") playerName = val;
            else if (key == "bots") bots = std::stoi(val);
            else if (key == "map") mapId = std::stoi(val);
            else if (key == "bot_skill") botSkill = std::stoi(val);
            else if (key == "light_shafts") lightShafts = (std::stoi(val) != 0);
            else if (key == "vsync") vsync = (std::stoi(val) != 0);
            else if (key == "key_jump") jumpKey = std::stoi(val);
            else if (key == "key_crouch") crouchKey = std::stoi(val);
            else if (key == "key_sprint") sprintKey = std::stoi(val);
            else if (key == "key_reload") reloadKey = std::stoi(val);
            else if (key == "key_lean_l") leanLeftKey = std::stoi(val);
            else if (key == "key_lean_r") leanRightKey = std::stoi(val);
            else if (key == "key_interact") interactKey = std::stoi(val);
            else if (key == "viewmodel_m4") viewmodelM4 = val;
            else if (key == "viewmodel_pistol") viewmodelPistol = val;
            else if (key == "viewmodel_knife" || key == "viewmodel_katana") viewmodelKnife = val;
            else if (key == "viewmodel_sniper" || key == "viewmodel_rpg") viewmodelSniper = val;
            else if (key == "viewmodel_grenade") viewmodelGrenade = val;
            else if (key == "vm_offset_x") { float v = std::stof(val); for (int i = 0; i < 5; i++) vmOffX[i] = v; }
            else if (key == "vm_offset_y") { float v = std::stof(val); for (int i = 0; i < 5; i++) vmOffY[i] = v; }
            else if (key == "vm_offset_z") { float v = std::stof(val); for (int i = 0; i < 5; i++) vmOffZ[i] = v; }
            else if (key == "vm_yaw") { float v = std::stof(val); for (int i = 0; i < 5; i++) vmYaw[i] = v; }
            else if (key == "vm_pitch") { float v = std::stof(val); for (int i = 0; i < 5; i++) vmPitch[i] = v; }
            else if (key == "vm_roll") { float v = std::stof(val); for (int i = 0; i < 5; i++) vmRoll[i] = v; }
            else if (key == "vm_scale") { float v = std::stof(val); for (int i = 0; i < 5; i++) vmScale[i] = v; }
            else if (key.rfind("vm_anim_", 0) == 0) {
                static const char *kW[5] = {"m4", "pistol", "knife", "sniper", "grenade"};
                static const char *kA[12] = {"idle", "shoot", "ads", "adsfire", "reload",
                                             "equip", "holster", "melee", "throw",
                                             "walk", "run", "jump"};
                for (int wi = 0; wi < 5; wi++) {
                    std::string p = std::string("vm_anim_") + kW[wi] + "_";
                    if (key.rfind(p, 0) == 0) {
                        std::string act = key.substr(p.size());
                        for (int ai = 0; ai < 12; ai++)
                            if (act == kA[ai]) vmAnim[wi][ai] = val;
                    }
                }
            }
            else if (key.rfind("vm_", 0) == 0) {
                static const char *kNames[5] = {"m4", "pistol", "knife", "sniper", "grenade"};
                for (int i = 0; i < 5; i++) {
                    std::string p = std::string("vm_") + kNames[i] + "_";
                    if (key == p + "x") vmOffX[i] = std::stof(val);
                    else if (key == p + "y") vmOffY[i] = std::stof(val);
                    else if (key == p + "z") vmOffZ[i] = std::stof(val);
                    else if (key == p + "yaw") vmYaw[i] = std::stof(val);
                    else if (key == p + "pitch") vmPitch[i] = std::stof(val);
                    else if (key == p + "roll") vmRoll[i] = std::stof(val);
                    else if (key == p + "scale") vmScale[i] = std::stof(val);
                }
            }
            else if (key == "show_minimap") showMinimap = (val == "1" || val == "true");
            else if (key == "realistic_graphics") realisticGraphics = (val == "1" || val == "true");
        } catch (...) {
            // Corrupt value: keep the default.
        }
    }
    mouseSens = std::max(0.1f, std::min(3.0f, mouseSens));
    volume = std::max(0.0f, std::min(1.0f, volume));
    bots = std::max(0, std::min(100000, bots));
    mapId = std::max(0, std::min(1, mapId));
    botSkill = std::max(0, std::min(3, botSkill));
    auto clampKey = [](int k) { return std::max(0, std::min(1024, k)); };
    jumpKey = clampKey(jumpKey);
    crouchKey = clampKey(crouchKey);
    sprintKey = clampKey(sprintKey);
    reloadKey = clampKey(reloadKey);
    leanLeftKey = clampKey(leanLeftKey);
    leanRightKey = clampKey(leanRightKey);
    interactKey = clampKey(interactKey);
    auto clampVmOffset = [](float v) { return std::max(-2.0f, std::min(2.0f, v)); };
    auto clampVmAngle = [](float v) { return std::max(-360.0f, std::min(360.0f, v)); };
    for (int i = 0; i < 5; i++) {
        vmOffX[i] = clampVmOffset(vmOffX[i]);
        vmOffY[i] = clampVmOffset(vmOffY[i]);
        vmOffZ[i] = clampVmOffset(vmOffZ[i]);
        vmYaw[i] = clampVmAngle(vmYaw[i]);
        vmPitch[i] = clampVmAngle(vmPitch[i]);
        vmRoll[i] = clampVmAngle(vmRoll[i]);
        vmScale[i] = std::max(0.01f, std::min(10.0f, vmScale[i]));
    }
    return true;
}

bool Settings::Save(const std::string &path) const {
    std::ofstream out(path);
    if (!out) return false;
    out << "# raylib-shooter-3d-multiplayer settings\n";
    out << "mouse_sens=" << mouseSens << "\n";
    out << "volume=" << volume << "\n";
    out << "player_name=" << playerName << "\n";
    out << "bots=" << bots << "\n";
    out << "map=" << mapId << "\n";
    out << "bot_skill=" << botSkill << "\n";
    out << "light_shafts=" << (lightShafts ? 1 : 0) << "\n";
    out << "vsync=" << (vsync ? 1 : 0) << "\n";
    out << "key_jump=" << jumpKey << "\n";
    out << "key_crouch=" << crouchKey << "\n";
    out << "key_sprint=" << sprintKey << "\n";
    out << "key_reload=" << reloadKey << "\n";
    out << "key_lean_l=" << leanLeftKey << "\n";
    out << "key_lean_r=" << leanRightKey << "\n";
    out << "key_interact=" << interactKey << "\n";
    out << "viewmodel_m4=" << viewmodelM4 << "\n";
    out << "viewmodel_pistol=" << viewmodelPistol << "\n";
    out << "viewmodel_knife=" << viewmodelKnife << "\n";
    out << "viewmodel_sniper=" << viewmodelSniper << "\n";
    out << "viewmodel_grenade=" << viewmodelGrenade << "\n";
    {
        static const char *kNames[5] = {"m4", "pistol", "knife", "sniper", "grenade"};
        for (int i = 0; i < 5; i++) {
            std::string p = std::string("vm_") + kNames[i] + "_";
            out << p << "x=" << vmOffX[i] << "\n";
            out << p << "y=" << vmOffY[i] << "\n";
            out << p << "z=" << vmOffZ[i] << "\n";
            out << p << "yaw=" << vmYaw[i] << "\n";
            out << p << "pitch=" << vmPitch[i] << "\n";
            out << p << "roll=" << vmRoll[i] << "\n";
            out << p << "scale=" << vmScale[i] << "\n";
        }
        static const char *kA[12] = {"idle", "shoot", "ads", "adsfire", "reload",
                                     "equip", "holster", "melee", "throw",
                                     "walk", "run", "jump"};
        for (int wi = 0; wi < 5; wi++)
            for (int ai = 0; ai < 12; ai++)
                if (!vmAnim[wi][ai].empty())
                    out << "vm_anim_" << kNames[wi] << "_" << kA[ai] << "=" << vmAnim[wi][ai] << "\n";
    }
    out << "show_minimap=" << (showMinimap ? 1 : 0) << "\n";
    out << "realistic_graphics=" << (realisticGraphics ? 1 : 0) << "\n";
    return true;
}

} // namespace rc
