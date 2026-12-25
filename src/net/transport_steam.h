// transport_steam.h -- Steamworks backend (only built with the SDK present).
//  * Game traffic: SteamNetworkingSockets P2P (reliable, NAT-traversal via Steam)
//  * Discovery:    Steam Matchmaking public lobbies (host / browse / join)
//  * Rich presence: GameLobbyJoinRequested (friend "join game" invites)
// AppId is the Spacewar development app (480) -- see steam_appid.txt.
#pragma once

#ifdef RC_USE_STEAM

#include <map>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32) && !defined(NOMINMAX)
    #define NOMINMAX // keep windows.h from defining min/max macros over std::min/std::max
#endif
#include <steam/steam_api.h>

#include "transport.h"

namespace rc {

class SteamTransport : public ITransport {
public:
    SteamTransport();
    ~SteamTransport() override;

    bool SteamAlive() const { return steamAlive_; }

    const char *BackendName() const override { return "Steamworks"; }
    bool IsSteam() const override { return true; }
    std::string PersonaName() const override;

    void Poll() override;
    std::vector<NetMessage> DrainReceived() override;

    bool StartHost(const std::string &serverName, uint32_t maxPlayers,
                   std::string &err) override;
    bool StartClientTo(const DiscoveredServer &server, std::string &err) override;
    void Disconnect() override;
    bool IsHosting() const override { return hosting_; }
    bool IsConnected() const override { return clientConn_ != k_HSteamNetConnection_Invalid; }

    bool SendToPeer(uint64_t peer, const std::vector<uint8_t> &data) override;
    bool SendToHost(const std::vector<uint8_t> &data) override;
    bool Broadcast(const std::vector<uint8_t> &data, uint64_t exceptPeer = 0) override;
    std::vector<uint64_t> ConnectedPeers() override;

    void RefreshDiscovery() override;
    std::vector<DiscoveredServer> Discovery() override;

    void SetAdvertisedPlayers(uint32_t players, uint32_t maxPlayers) override;
    void SetAdvertisedMap(const std::string &mapName) override;
    uint64_t CurrentLobbyId() const override {
        return lobbyId_.IsValid() ? lobbyId_.ConvertToUint64() : 0;
    }
    uint64_t TakePendingJoinLobby() override;

private:
    static constexpr int kVirtualPort = 7777;

    void PumpMessages();
    bool SendOnConn(HSteamNetConnection conn, const std::vector<uint8_t> &data);
    void ApplyLobbyData();
    void ConnectP2PTo(CSteamID hostId);
    void CloseAllConnections();

    // Networking connection-state changes (accept + poll-group + cleanup).
    // NOTE: newer SDKs renamed this callback type to
    // SteamNetworkingConnectionStatusCallback_t (old name kept as alias).
    // (STEAM_CALLBACK also declares OnConnectionStatus() for us.)
    STEAM_CALLBACK(SteamTransport, OnConnectionStatus,
                   SteamNetConnectionStatusChangedCallback_t, m_cbConnStatus);

    // Friend join-via-rich-presence.
    CCallback<SteamTransport, GameLobbyJoinRequested_t> m_cbJoinRequested;
    void OnJoinRequested(GameLobbyJoinRequested_t *pInfo);

    // Async matchmaking call results.
    STEAM_CALL_RESULT(LobbyCreated_t)
    void OnLobbyCreated(LobbyCreated_t *pInfo, bool bIOFailure);
    CCallResult<SteamTransport, LobbyCreated_t> m_LobbyCreated;

    STEAM_CALL_RESULT(LobbyMatchList_t)
    void OnLobbyMatchList(LobbyMatchList_t *pInfo, bool bIOFailure);
    CCallResult<SteamTransport, LobbyMatchList_t> m_LobbyMatchList;

    STEAM_CALL_RESULT(LobbyEnter_t)
    void OnLobbyEntered(LobbyEnter_t *pInfo, bool bIOFailure);
    CCallResult<SteamTransport, LobbyEnter_t> m_LobbyEntered;

    bool steamAlive_ = false;
    bool hosting_ = false;

    HSteamListenSocket listenSock_ = k_HSteamListenSocket_Invalid;
    HSteamNetConnection clientConn_ = k_HSteamNetConnection_Invalid;
    HSteamNetPollGroup pollGroup_ = k_HSteamNetPollGroup_Invalid;

    std::map<HSteamNetConnection, uint64_t> connToPeer_; // conn -> peer key (SteamID64)
    std::map<uint64_t, HSteamNetConnection> peerToConn_;
    std::set<HSteamNetConnection> inPollGroup_;

    CSteamID lobbyId_;
    CSteamID joiningLobby_;
    std::string pendingServerName_;
    uint32_t pendingMaxPlayers_ = 0;
    std::string advertisedMap_ = "BLOCKYARD";
    uint32_t advertisedPlayers_ = 1;
    uint32_t advertisedMax_ = 0;
    uint64_t pendingJoinLobby_ = 0;

    std::vector<DiscoveredServer> lobbies_;
    std::vector<NetMessage> inbox_;
};

} // namespace rc

#endif // RC_USE_STEAM
