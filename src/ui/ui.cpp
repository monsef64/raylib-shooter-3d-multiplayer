// ui.cpp -- raygui implementation lives here (single translation unit).
#define RAYGUI_IMPLEMENTATION
#include "raygui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "ui.h"

#include "../core/bot_skill.h"
#include "../core/map.h"
#include "../core/protocol.h"

namespace rc {
namespace {

constexpr float kPanelW = 440.0f;

Rectangle CenteredPanel(float width, float height) {
    float w = GetScreenWidth();
    float h = GetScreenHeight();
    float pw = std::min(width, w - 24.0f);
    return {(w - pw) * 0.5f, (h - height) * 0.5f, pw, height};
}

void DrawTitleText(const char *text, float cx, float y, int size, Color color) {
    int tw = MeasureText(text, size);
    DrawText(text, static_cast<int>(cx - tw * 0.5f), static_cast<int>(y), size, color);
}

bool BigButton(float x, float y, float w, const char *text) {
    return GuiButton({x, y, w, 44}, text);
}

void DrawControlsHint(float x, float y) {
    const char *lines[] = {
        "WASD move      Mouse look     LMB fire",
        "1-5 weapons  Wheel switch  R reload  RMB aim",
        "Shift sprint   Ctrl crouch    Hold Space: bhop",
        "` console      T chat         Tab scores     Esc pause",
    };
    float yy = y;
    for (const char *line : lines) {
        DrawText(line, static_cast<int>(x), static_cast<int>(yy), 16, Color{200, 205, 215, 200});
        yy += 20.0f;
    }
}

// Shared sensitivity/volume/minimap controls. Returns true if changed.
bool DrawCommonSettings(float x, float y, float w, Settings &settings) {
    bool changed = false;
    char buf[64];

    GuiLabel({x, y, w, 24}, "Mouse sensitivity");
    float sensBefore = settings.mouseSens;
    GuiSliderBar({x, y + 24, w, 22}, "", "", &settings.mouseSens, 0.1f, 3.0f);
    std::snprintf(buf, sizeof(buf), "%.2f", settings.mouseSens);
    DrawText(buf, static_cast<int>(x + w - MeasureText(buf, 18) - 4), static_cast<int>(y + 48), 18,
             Color{220, 225, 235, 255});
    if (settings.mouseSens != sensBefore) changed = true;

    GuiLabel({x, y + 78, w, 24}, "Master volume");
    float volBefore = settings.volume;
    GuiSliderBar({x, y + 102, w, 22}, "", "", &settings.volume, 0.0f, 1.0f);
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(settings.volume * 100.0f + 0.5f));
    DrawText(buf, static_cast<int>(x + w - MeasureText(buf, 18) - 4), static_cast<int>(y + 126), 18,
             Color{220, 225, 235, 255});
    if (settings.volume != volBefore) changed = true;

    bool mmBefore = settings.showMinimap;
    GuiCheckBox({x, y + 148, 20, 20}, "Show minimap", &settings.showMinimap);
    if (settings.showMinimap != mmBefore) changed = true;

    bool rgBefore = settings.realisticGraphics;
    GuiCheckBox({x, y + 174, 20, 20}, "Realistic graphics", &settings.realisticGraphics);
    if (settings.realisticGraphics != rgBefore) changed = true;
    DrawText("Textures, sky, fog and softer shadows (takes effect instantly)", static_cast<int>(x),
             static_cast<int>(y + 198), 14, Color{150, 160, 178, 255});

    bool lsBefore = settings.lightShafts;
    GuiCheckBox({x, y + 220, 20, 20}, "Light shafts", &settings.lightShafts);
    if (settings.lightShafts != lsBefore) changed = true;

    bool vsBefore = settings.vsync;
    GuiCheckBox({x, y + 248, 20, 20}, "VSync (restart to apply)", &settings.vsync);
    if (settings.vsync != vsBefore) changed = true;

    return changed;
}

const char *KeyNameOf(int key) {
    switch (key) {
        case KEY_SPACE: return "SPACE";
        case KEY_LEFT_CONTROL: return "L-CTRL";
        case KEY_RIGHT_CONTROL: return "R-CTRL";
        case KEY_LEFT_SHIFT: return "L-SHIFT";
        case KEY_RIGHT_SHIFT: return "R-SHIFT";
        case KEY_LEFT_ALT: return "L-ALT";
        case KEY_RIGHT_ALT: return "R-ALT";
        case KEY_ENTER: return "ENTER";
        case KEY_TAB: return "TAB";
        case KEY_CAPS_LOCK: return "CAPS";
        case KEY_UP: return "UP";
        case KEY_DOWN: return "DOWN";
        case KEY_LEFT: return "LEFT";
        case KEY_RIGHT: return "RIGHT";
        case KEY_HOME: return "HOME";
        case KEY_END: return "END";
        case KEY_PAGE_UP: return "PGUP";
        case KEY_PAGE_DOWN: return "PGDN";
        case KEY_INSERT: return "INS";
        case KEY_DELETE: return "DEL";
        case KEY_BACKSPACE: return "BACKSPACE";
        case KEY_F1: return "F1";
        case KEY_F2: return "F2";
        case KEY_F3: return "F3";
        case KEY_F4: return "F4";
        case KEY_F5: return "F5";
        case KEY_F6: return "F6";
        case KEY_F7: return "F7";
        case KEY_F8: return "F8";
        case KEY_F9: return "F9";
        case KEY_F10: return "F10";
        case KEY_F11: return "F11";
        case KEY_F12: return "F12";
        default:
            if (key >= KEY_A && key <= KEY_Z) {
                static char letter[2] = {0, 0};
                letter[0] = static_cast<char>(key); // 'A'..'Z' == 65..90
                return letter;
            }
            if (key >= KEY_ZERO && key <= KEY_NINE) {
                static char digit[2] = {0, 0};
                digit[0] = static_cast<char>(key);
                return digit;
            }
            return "KEY";
    }
}

// Remappable controls: two-column grid of label + "click then press a key"
// buttons. Returns true when any binding changed.
bool DrawKeybinds(float x, float y, float w, Settings &settings) {
    static int *captureTarget = nullptr;
    bool changed = false;
    struct Row { const char *label; int *key; int def; };
    Row rows[7] = {
        {"Jump", &settings.jumpKey, 32},
        {"Crouch", &settings.crouchKey, 341},
        {"Sprint", &settings.sprintKey, 340},
        {"Reload", &settings.reloadKey, 82},
        {"Peek left", &settings.leanLeftKey, 81},
        {"Peek right", &settings.leanRightKey, 69},
        {"Drive / use", &settings.interactKey, 70},
    };
    if (captureTarget) {
        int pressed = GetKeyPressed();
        if (pressed != 0) {
            if (pressed != KEY_ESCAPE) {
                *captureTarget = pressed;
                changed = true;
            }
            captureTarget = nullptr;
        }
    }
    const float colW = w * 0.5f;
    for (int i = 0; i < 7; i++) {
        float cx = x + (i % 2 == 0 ? 0.0f : colW);
        float cy = y + (i / 2) * 24.0f;
        GuiLabel({cx, cy + 2, colW - 118.0f, 22}, rows[static_cast<size_t>(i)].label);
        char buf[40];
        if (captureTarget == rows[static_cast<size_t>(i)].key)
            std::snprintf(buf, sizeof(buf), "press a key...");
        else if (*rows[static_cast<size_t>(i)].key == 0)
            std::snprintf(buf, sizeof(buf), "(none)");
        else
            std::snprintf(buf, sizeof(buf), "%s", KeyNameOf(*rows[static_cast<size_t>(i)].key));
        if (GuiButton({cx + colW - 112.0f, cy, 108, 22}, buf)) {
            captureTarget = (captureTarget == rows[static_cast<size_t>(i)].key)
                                ? nullptr : rows[static_cast<size_t>(i)].key;
        }
    }
    float ry = y + 4 * 24.0f;
    if (GuiButton({x, ry, 150, 22}, "Reset keys")) {
        for (auto &r : rows)
            if (*r.key != r.def) { *r.key = r.def; changed = true; }
        captureTarget = nullptr;
    }
    DrawText("Movement stays on WASD / arrows.", static_cast<int>(x + 162), static_cast<int>(ry + 4), 14,
             Color{150, 160, 178, 255});
    return changed;
}

} // namespace

void UiInitStyles() {
    GuiLoadStyleDefault();
    GuiSetStyle(DEFAULT, TEXT_SIZE, 20);
    GuiSetStyle(BUTTON, TEXT_SIZE, 20);
    GuiSetStyle(LABEL, TEXT_SIZE, 18);
    GuiSetStyle(VALUEBOX, TEXT_SIZE, 18);
    GuiSetStyle(TEXTBOX, TEXT_SIZE, 18);
    // Text editing in raygui only works with wrap-mode NONE and read-write
    // boxes; set them explicitly so typing can never be silently disabled.
    GuiSetStyle(DEFAULT, TEXT_WRAP_MODE, TEXT_WRAP_NONE);
    GuiSetStyle(TEXTBOX, TEXT_READONLY, 0);
}

// --- Text-field focus manager ---------------------------------------------------
// raygui's GuiTextBox takes editMode by value and reports "clicked" via its
// return value; juggling several of those toggles independently is fragile.
// Instead we track ONE focused field per screen and drive editMode from
// mouse clicks ourselves: click a field to focus it, click elsewhere or
// press Enter/Esc to unfocus. Typing then always goes to the focused box.
enum TextFieldId {
    FIELD_NONE = 0,
    FIELD_SERVER_NAME = 1,
    FIELD_MANUAL_ADDR = 2,
    FIELD_PLAYER_NAME = 3,
    FIELD_BOTS = 4
};

bool DrawTextField(MenuState &state, Rectangle bounds, char *text, int textSize, int fieldId) {
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        Vector2 mp = GetMousePosition();
        if (CheckCollisionPointRec(mp, bounds)) state.activeField = fieldId;
        else if (state.activeField == fieldId) state.activeField = FIELD_NONE;
    }
    const bool focused = (state.activeField == fieldId);
    int result = GuiTextBox(bounds, text, textSize, focused);
    if (focused && (result != 0 || IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_ESCAPE))) {
        state.activeField = FIELD_NONE;
        return false;
    }
    return focused;
}

MenuActions DrawMenuScreen(MenuState &state, const MenuContext &ctx, Settings &settings) {
    MenuActions actions;
    // Map select button: toggles BLOCKYARD arena <-> CITY ocean world. The host
    // advertises the chosen map and clients load the same world (Welcome pkt).
    auto drawSkillToggle = [&](float bx, float by, float bw) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Bot skill: %s [click to cycle]",
                      BotSkillPresetOf(settings.botSkill).name);
        if (GuiButton({bx, by, bw, 36}, buf)) {
            settings.botSkill = (settings.botSkill + 1) % kBotSkillCount;
            actions.settingsChanged = true;
        }
    };
    auto drawMapToggle = [&](float bx, float by, float bw) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Map: %s [%s]",
                      settings.mapId == 1 ? "CITY ocean world (4km)" : "BLOCKYARD arena (64m)",
                      "click to switch");
        if (GuiButton({bx, by, bw, 36}, buf)) {
            settings.mapId = settings.mapId == 0 ? 1 : 0;
            actions.settingsChanged = true;
        }
    };
    float sw = static_cast<float>(GetScreenWidth());
    float sh = static_cast<float>(GetScreenHeight());
    (void)sh;

    // Darken the 3D backdrop behind menus.
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Color{10, 12, 18, 150});

    if (state.screen == MenuScreen::Title) {
        Rectangle panel = CenteredPanel(kPanelW, 470);
        GuiPanel(panel, nullptr);
        float x = panel.x + 28;
        float w = panel.width - 56;

        DrawTitleText("BLOCKYARD 3D", sw * 0.5f, panel.y + 22, 44, Color{235, 240, 248, 255});
        DrawTitleText("raylib + Steamworks multiplayer shooter", sw * 0.5f, panel.y + 70, 18,
                      Color{160, 175, 195, 255});

        float y = panel.y + 108;
        if (BigButton(x, y, w, "PLAY OFFLINE (with bots)")) {
            actions.kind = MenuActions::Kind::PlayOffline;
            actions.hostBots = state.bots;
        }
        y += 56;
        if (BigButton(x, y, w, "HOST GAME")) state.screen = MenuScreen::Host;
        y += 56;
        const char *findLabel = ctx.steamActive ? "FIND STEAM SERVERS" : "FIND LAN SERVERS";
        if (BigButton(x, y, w, findLabel)) {
            state.screen = MenuScreen::Browser;
            actions.refreshRequested = true;
        }
        y += 56;
        if (BigButton(x, y, w, "SETTINGS")) state.screen = MenuScreen::Settings;
        y += 56;
        if (BigButton(x, y, w, "QUIT")) actions.kind = MenuActions::Kind::Quit;

        DrawTitleText(ctx.statusLine.c_str(), sw * 0.5f, panel.y + panel.height - 34, 16,
                      Color{150, 200, 150, 255});
        if (panel.x + panel.width + 330 < sw) DrawControlsHint(panel.x + panel.width + 16, panel.y + 60);
    } else if (state.screen == MenuScreen::Host) {
        Rectangle panel = CenteredPanel(kPanelW, 518);
        GuiPanel(panel, "HOST A GAME");
        float x = panel.x + 28;
        float w = panel.width - 56;
        float y = panel.y + 52;

        GuiLabel({x, y, w, 24}, "Server name (click box, then type)");
        DrawTextField(state, {x, y + 26, w, 36}, state.serverName, sizeof(state.serverName),
                      FIELD_SERVER_NAME);
        y += 70;
        GuiLabel({x, y, w, 24}, "Map for this game (advertised to joiners)");
        drawMapToggle(x, y + 24, w);
        y += 70;
        GuiLabel({x, y, w, 24}, "Bot skill (applies to bots in games you host)");
        drawSkillToggle(x, y + 24, w);
        y += 70;
        GuiLabel({x, y, w, 24}, "Bots (click box, type 0-100000, or console: addbot 1000)");
        // Numeric textbox (replaces the old spinner): digits-only, parsed live
        // while editing and clamped to 0..100000; normalised when focus leaves.
        bool botsEditing = DrawTextField(state, {x, y + 26, w, 36}, state.botsText,
                                         sizeof(state.botsText), FIELD_BOTS);
        if (botsEditing) {
            char digits[16];
            int di = 0;
            for (const char *c = state.botsText; *c && di < 15; c++)
                if (*c >= '0' && *c <= '9') digits[di++] = *c;
            digits[di] = '\0';
            if (std::strcmp(digits, state.botsText) != 0) {
                std::strncpy(state.botsText, digits, sizeof(state.botsText) - 1);
                state.botsText[sizeof(state.botsText) - 1] = '\0';
            }
            if (di > 0) {
                int v = std::max(0, std::min(100000, std::atoi(digits)));
                if (v != state.bots) {
                    state.bots = v;
                    settings.bots = v;
                }
            }
        } else {
            std::snprintf(state.botsText, sizeof(state.botsText), "%d", state.bots);
        }
        y += 84;
        char info[128];
        std::snprintf(info, sizeof(info), "Max players: %u   Backend: %s",
                      static_cast<unsigned>(kMaxPlayers), ctx.backendName.c_str());
        GuiLabel({x, y, w, 24}, info);
        y += 30;
        const char *note = ctx.steamActive
                               ? "A public Steam lobby will be created so friends can find & join it."
                               : "Steam unavailable: hosting on LAN UDP port 7777 (same network).";
        GuiLabel({x, y, w, 44}, note);
        y += 58;
        if (BigButton(x, y, w * 0.55f, "START HOSTING")) {
            actions.kind = MenuActions::Kind::HostGame;
            actions.hostName = state.serverName;
            actions.hostBots = state.bots;
        }
        if (GuiButton({x + w * 0.60f, y, w * 0.40f, 44}, "BACK"))
            state.screen = MenuScreen::Title;
    } else if (state.screen == MenuScreen::Browser) {
        float pw = std::min(680.0f, sw - 32.0f);
        Rectangle panel = CenteredPanel(pw, 500);
        GuiPanel(panel, ctx.steamActive ? "STEAM SERVERS (PUBLIC LOBBIES)" : "LAN SERVERS");
        float x = panel.x + 24;
        float w = panel.width - 48;
        float y = panel.y + 48;

        if (GuiButton({x, y, 130, 36}, "REFRESH")) actions.refreshRequested = true;
        if (GuiButton({x + w - 130, y, 130, 36}, "BACK")) state.screen = MenuScreen::Title;
        y += 52;

        std::vector<DiscoveredServer> empty;
        const std::vector<DiscoveredServer> &servers = ctx.servers ? *ctx.servers : empty;

        // Scroll with the mouse wheel over the list.
        float wheel = GetMouseWheelMove();
        if (CheckCollisionPointRec(GetMousePosition(), {x, y, w, 300}))
            state.browserScroll -= wheel;
        int maxScroll = std::max(0, static_cast<int>(servers.size()) - 7);
        state.browserScroll = std::max(0.0f, std::min(static_cast<float>(maxScroll), state.browserScroll));

        if (servers.empty()) {
            const char *msg = ctx.steamActive
                ? "No open Steam lobbies found yet. Press REFRESH, or HOST a game to create one."
                : "No LAN servers heard yet (UDP broadcast, port 7777). Press REFRESH or enter an IP below.";
            // Manual word wrap on spaces via DrawText lines split by helper lambda.
            DrawText(msg, static_cast<int>(x + 10), static_cast<int>(y + 120), 18,
                     Color{180, 190, 205, 255});
        } else {
            int start = static_cast<int>(state.browserScroll);
            int shown = 0;
            for (size_t i = static_cast<size_t>(start); i < servers.size() && shown < 7; i++, shown++) {
                const DiscoveredServer &s = servers[i];
                float ry = y + static_cast<float>(shown) * 42.0f;
                bool hover = CheckCollisionPointRec(GetMousePosition(), {x, ry, w, 36});
                DrawRectangle(static_cast<int>(x), static_cast<int>(ry), static_cast<int>(w), 36,
                              hover ? Color{60, 72, 92, 255} : Color{38, 44, 58, 255});
                char line[192];
                std::snprintf(line, sizeof(line), "%s   [%s]", s.name.c_str(), s.mapName.c_str());
                DrawText(line, static_cast<int>(x + 10), static_cast<int>(ry + 9), 18,
                         Color{235, 240, 248, 255});
                char right[128];
                std::snprintf(right, sizeof(right), "%u/%u", s.players, s.maxPlayers);
                int rw = MeasureText(right, 18);
                DrawText(right, static_cast<int>(x + w - 110 - rw), static_cast<int>(ry + 9), 18,
                         Color{180, 200, 230, 255});
                if (GuiButton({x + w - 100, ry + 3, 92, 30}, "JOIN")) {
                    actions.kind = MenuActions::Kind::JoinServer;
                    actions.joinServer = s;
                }
            }
        }
        y += 7 * 42.0f + 14;

        if (!ctx.steamActive) {
            GuiLabel({x, y, w, 24}, "Direct connect (IP or IP:PORT):");
            DrawTextField(state, {x, y + 26, w - 140, 36}, state.manualAddress,
                          sizeof(state.manualAddress), FIELD_MANUAL_ADDR);
            if (GuiButton({x + w - 130, y + 26, 130, 36}, "CONNECT")) {
                actions.kind = MenuActions::Kind::JoinServer;
                actions.joinServer.name = "Manual server";
                actions.joinServer.mapName = MapNameOf(static_cast<MapId>(settings.mapId));
                actions.joinServer.address = state.manualAddress;
                actions.joinServer.viaSteam = false;
            }
        } else {
            GuiLabel({x, y, w, 24}, "Servers are discovered through Steam lobbies (AppID 480).");
        }
    } else if (state.screen == MenuScreen::Settings) {
        Rectangle panel = CenteredPanel(kPanelW, 700);
        GuiPanel(panel, "SETTINGS");
        float x = panel.x + 28;
        float w = panel.width - 56;
        float y = panel.y + 52;
        if (DrawCommonSettings(x, y, w, settings)) actions.settingsChanged = true;
        GuiLabel({x, y + 284, w, 24}, "Map for games you host / play offline");
        drawMapToggle(x, y + 308, w);
        // Player name override (used instead of Steam persona when set).
        GuiLabel({x, y + 356, w, 24}, "Player name (blank = Steam persona)");
        static char nameBuf[48] = {};
        static bool nameInit = false;
        if (!nameInit) {
            std::strncpy(nameBuf, settings.playerName.c_str(), sizeof(nameBuf) - 1);
            nameInit = true;
        }
        DrawTextField(state, {x, y + 382, w, 34}, nameBuf, sizeof(nameBuf), FIELD_PLAYER_NAME);
        GuiLabel({x, y + 428, w, 24}, "Controls (click a key, then press a key; Esc cancels)");
        if (DrawKeybinds(x, y + 454, w, settings)) actions.settingsChanged = true;
        if (std::strcmp(nameBuf, settings.playerName.c_str()) != 0) {
            settings.playerName = nameBuf;
            actions.settingsChanged = true;
        }
        if (GuiButton({x, panel.y + panel.height - 60, w, 40}, "BACK"))
            state.screen = MenuScreen::Title;
    }

    return actions;
}

PauseActions DrawPausePanel(const Rectangle &bounds, Settings &settings) {
    PauseActions out;
    GuiPanel(bounds, "PAUSED");
    float x = bounds.x + 24;
    float w = bounds.width - 48;
    float y = bounds.y + 48;
    if (DrawCommonSettings(x, y, w, settings)) out.settingsChanged = true;
    if (GuiButton({x, bounds.y + bounds.height - 170, w, 42}, "RESUME")) out.resume = true;
    if (GuiButton({x, bounds.y + bounds.height - 118, w, 42}, "DISCONNECT TO MENU"))
        out.disconnect = true;
    if (GuiButton({x, bounds.y + bounds.height - 66, w, 42}, "QUIT GAME")) out.quit = true;
    return out;
}

} // namespace rc
