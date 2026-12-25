// ui.h -- raygui menu screens (title / host / server browser / settings / pause).
#pragma once

#include <string>
#include <vector>

#include "raylib.h"

#include "../net/transport.h"
#include "../settings.h"

namespace rc {

enum class MenuScreen { Title, Host, Browser, Settings };

struct MenuState {
    MenuScreen screen = MenuScreen::Title;
    char serverName[64] = "My BLOCKYARD server";
    char manualAddress[64] = "127.0.0.1:7777";
    int activeField = 0; // focused text field id (0 = none); see ui.cpp
    int bots = 3;
    char botsText[16] = "3"; // editable mirror of `bots` (bots textbox in Host panel)
    float browserScroll = 0.0f; // rows scrolled
};

struct MenuContext {
    const std::vector<DiscoveredServer> *servers = nullptr;
    std::string backendName;  // "Steamworks" / "LAN (UDP)"
    bool steamActive = false;
    std::string personaName;  // Steam persona or "Player"
    std::string statusLine;   // shown under the title / in the browser
};

struct MenuActions {
    enum class Kind { None, PlayOffline, HostGame, JoinServer, Quit } kind = Kind::None;
    DiscoveredServer joinServer; // valid when kind == JoinServer
    std::string hostName;        // valid when kind == HostGame
    int hostBots = 0;            // valid when kind == HostGame or PlayOffline
    bool refreshRequested = false;
    bool settingsChanged = false;
};

// Call once after InitWindow (loads raygui default style + tweaks).
void UiInitStyles();

// Draw the current menu screen. Returns actions for the game shell to handle.
MenuActions DrawMenuScreen(MenuState &state, const MenuContext &ctx, Settings &settings);

struct PauseActions {
    bool resume = false;
    bool disconnect = false;
    bool quit = false;
    bool settingsChanged = false;
};

// Draws the pause/settings panel content inside `bounds`.
PauseActions DrawPausePanel(const struct Rectangle &bounds, Settings &settings);

} // namespace rc
