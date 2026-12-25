// transport.h -- transport abstraction.
// Two implementations share one wire protocol (core/protocol.h):
//   * SteamTransport  (transport_steam.cpp, needs the Steamworks SDK)
//       - SteamNetworkingSockets (P2P) for game traffic
//       - Steam Matchmaking lobbies for host/discover/join
//   * LanTransport    (transport_lan.cpp, dependency-free UDP)
//       - used automatically when Steam is unavailable (no client running,
//         SDK not present at build time) so the game still works on a LAN
//         and for local testing. Discovery via UDP broadcast on port 7777.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rc {

struct NetMessage {
    uint64_t peer = 0; // transport-specific peer key (SteamID / ip:port hash)
    std::vector<uint8_t> data;
};

struct DiscoveredServer {
    std::string name;      // server / lobby name
    std::string mapName;   // e.g. "BLOCKYARD"
    std::string address;   // LAN: "192.168.1.5:7777" ; Steam: lobby id as string
    uint64_t lobbyId = 0;  // Steam only (0 for LAN)
    uint32_t players = 0;
    uint32_t maxPlayers = 0;
    bool viaSteam = false;
};

class ITransport {
public:
    virtual ~ITransport() = default;

    // Human-readable backend label for menus/HUD ("Steamworks", "LAN UDP", ...).
    virtual const char *BackendName() const = 0;
    virtual bool IsSteam() const = 0;
    // Name shown for the local player (Steam persona, or "Player").
    virtual std::string PersonaName() const = 0;

    // Pump sockets/callbacks and queue received messages. Call every frame,
    // in menus too (steam lobby list + discovery live here).
    virtual void Poll() = 0;
    virtual std::vector<NetMessage> DrainReceived() = 0;

    // Start listening as host. `serverName` is advertised in discovery.
    virtual bool StartHost(const std::string &serverName, uint32_t maxPlayers,
                           std::string &err) = 0;
    // Connect to a discovered/manual server (LAN ip[:port] or Steam lobby).
    virtual bool StartClientTo(const DiscoveredServer &server, std::string &err) = 0;
    virtual void Disconnect() = 0;
    virtual bool IsHosting() const = 0;
    virtual bool IsConnected() const = 0; // client side: connection established/likely

    virtual bool SendToPeer(uint64_t peer, const std::vector<uint8_t> &data) = 0;
    virtual bool SendToHost(const std::vector<uint8_t> &data) = 0; // client -> host
    virtual bool Broadcast(const std::vector<uint8_t> &data, uint64_t exceptPeer = 0) = 0;

    // Host side: currently connected client peer keys.
    virtual std::vector<uint64_t> ConnectedPeers() = 0;

    // Discovery (Steam lobby list / LAN broadcast cache).
    virtual void RefreshDiscovery() = 0;
    virtual std::vector<DiscoveredServer> Discovery() = 0;

    // Steam extras (no-ops for LAN). Lobby player count shown in browser.
    virtual void SetAdvertisedPlayers(uint32_t, uint32_t) {}
    // Map name advertised in discovery (browser column + client map select).
    virtual void SetAdvertisedMap(const std::string &) {}
    virtual uint64_t CurrentLobbyId() const { return 0; }
    // Set when a friend invites / rich-presence joins while in the menu.
    virtual uint64_t TakePendingJoinLobby() { return 0; }
    virtual std::string LastError() const { return lastError; }

protected:
    std::string lastError;
};

} // namespace rc
