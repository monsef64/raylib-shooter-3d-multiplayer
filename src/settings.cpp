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
            else if (key == "vm_offset_x") vmOffsetX = std::stof(val);
            else if (key == "vm_offset_y") vmOffsetY = std::stof(val);
            else if (key == "vm_offset_z") vmOffsetZ = std::stof(val);
            else if (key == "vm_yaw") vmYawDeg = std::stof(val);
            else if (key == "vm_pitch") vmPitchDeg = std::stof(val);
            else if (key == "vm_roll") vmRollDeg = std::stof(val);
            else if (key == "vm_scale") vmScale = std::stof(val);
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
    vmOffsetX = clampVmOffset(vmOffsetX);
    vmOffsetY = clampVmOffset(vmOffsetY);
    vmOffsetZ = clampVmOffset(vmOffsetZ);
    auto clampVmAngle = [](float v) { return std::max(-360.0f, std::min(360.0f, v)); };
    vmYawDeg = clampVmAngle(vmYawDeg);
    vmPitchDeg = clampVmAngle(vmPitchDeg);
    vmRollDeg = clampVmAngle(vmRollDeg);
    vmScale = std::max(0.01f, std::min(10.0f, vmScale));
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
    out << "vm_offset_x=" << vmOffsetX << "\n";
    out << "vm_offset_y=" << vmOffsetY << "\n";
    out << "vm_offset_z=" << vmOffsetZ << "\n";
    out << "vm_yaw=" << vmYawDeg << "\n";
    out << "vm_pitch=" << vmPitchDeg << "\n";
    out << "vm_roll=" << vmRollDeg << "\n";
    out << "vm_scale=" << vmScale << "\n";
    out << "show_minimap=" << (showMinimap ? 1 : 0) << "\n";
    out << "realistic_graphics=" << (realisticGraphics ? 1 : 0) << "\n";
    return true;
}

} // namespace rc
