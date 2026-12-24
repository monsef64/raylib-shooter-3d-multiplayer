// settings.h -- persisted client settings (save.cfg, plain key=value).
#pragma once

#include <string>

namespace rc {

struct Settings {
    float mouseSens = 1.0f;   // multiplier on raw mouse delta
    float volume = 0.8f;      // master volume 0..1
    std::string playerName;   // empty = use Steam persona / generated name
    int bots = 3;             // bots added by a host (0..5)
    bool showMinimap = true;
    bool realisticGraphics = false; // enhanced textures/sky/fog (off by default)

    bool Load(const std::string &path = "save.cfg");
    bool Save(const std::string &path = "save.cfg") const;
};

} // namespace rc
