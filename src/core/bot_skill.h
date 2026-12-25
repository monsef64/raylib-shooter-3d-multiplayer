// bot_skill.h -- bot difficulty presets. The host picks one global skill
// level (persisted in settings, switchable live via the Host screen button
// or the `botskill` console command); each bot then gets the preset values
// scaled by a small per-bot jitter so individuals differ.
#pragma once

#include <algorithm>

namespace rc {

enum class BotSkillLevel : int { Novice = 0, Average = 1, Veteran = 2, Elite = 3 };

inline constexpr int kBotSkillCount = 4;

struct BotSkillPreset {
    const char *name;
    float reactionMul;  // vision scan interval multiplier (<1 = faster reactions)
    float aimErrMul;    // aim error multiplier (<1 = tighter shots)
    float fireMul;      // pause between bursts multiplier (<1 = more aggressive)
    int burstShots;     // shots per burst before a pause
    float burstPauseMul;
};

inline constexpr BotSkillPreset kBotSkillPresets[kBotSkillCount] = {
    // name        react  aimErr  fire   burst  pause
    {"Novice",   1.9f,  2.3f,   1.6f,  1,     1.5f},
    {"Average",  1.0f,  1.0f,   1.0f,  1,     1.0f},
    {"Veteran",  0.72f, 0.68f,  0.85f, 3,     0.8f},
    {"Elite",    0.48f, 0.42f,  0.68f, 5,     0.6f},
};

inline const BotSkillPreset &BotSkillPresetOf(int level) {
    level = std::max(0, std::min(kBotSkillCount - 1, level));
    return kBotSkillPresets[level];
}

} // namespace rc
