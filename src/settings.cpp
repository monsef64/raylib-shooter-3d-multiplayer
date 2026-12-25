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
            else if (key == "show_minimap") showMinimap = (val == "1" || val == "true");
            else if (key == "realistic_graphics") realisticGraphics = (val == "1" || val == "true");
        } catch (...) {
            // Corrupt value: keep the default.
        }
    }
    mouseSens = std::max(0.1f, std::min(3.0f, mouseSens));
    volume = std::max(0.0f, std::min(1.0f, volume));
    bots = std::max(0, std::min(1024, bots));
    mapId = std::max(0, std::min(1, mapId));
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
    out << "show_minimap=" << (showMinimap ? 1 : 0) << "\n";
    out << "realistic_graphics=" << (realisticGraphics ? 1 : 0) << "\n";
    return true;
}

} // namespace rc
