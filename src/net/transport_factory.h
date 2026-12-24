#pragma once

#include <memory>

#include "transport.h"

namespace rc {

// Create the Steamworks transport if the SDK init succeeds; otherwise
// returns nullptr (alive=false). Declared here so game code never has to
// include <steam/steam_api.h> (which pulls in <windows.h> and clashes with
// raylib's declarations on Windows).
std::unique_ptr<ITransport> MakeSteamTransport(bool &alive);

// Create the fallback LAN-UDP transport (keeps WinSock headers out of
// translation units that include raylib.h).
std::unique_ptr<ITransport> MakeLanTransport();

} // namespace rc
