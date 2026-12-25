// Steamworks backend -- see transport_steam.h. Compiled only when the
// Steamworks SDK is present (CMake option USE_STEAMWORKS + SDK found);
// otherwise the game transparently uses the LAN transport.
#include "transport_steam.h"

#ifdef RC_USE_STEAM

#include <cstdio>

#include "../core/map.h"
#include "../core/protocol.h"
#include "transport_factory.h"

namespace rc {
namespace {

// Spacewar development AppId (also in steam_appid.txt next to the exe).
constexpr uint32_t kSteamAppId = 480;
constexpr int kMaxLobbyResults = 50;

} // namespace

SteamTransport::SteamTransport()
    : m_cbConnStatus(this, &SteamTransport::OnConnectionStatus),
      m_cbJoinRequested(this, &SteamTransport::OnJoinRequested) {
    SteamErrMsg errMsg = {};
    ESteamAPIInitResult result = SteamAPI_InitEx(&errMsg);
    if (result == k_ESteamAPIInitResult_OK) {
        steamAlive_ = true;
        lastError.clear();
    } else {
        steamAlive_ = false;
        lastError = std::string("SteamAPI_InitEx failed (") + errMsg +
                    "). Is the Steam client running? Falling back to LAN.";
    }
}

SteamTransport::~SteamTransport() {
    if (steamAlive_) {
        Disconnect();
        SteamAPI_Shutdown();
    }
}

std::string SteamTransport::PersonaName() const {
    if (steamAlive_ && SteamUser() && SteamFriends())
        return SteamFriends()->GetPersonaName();
    return "Player";
}

void SteamTransport::Poll() {
    if (!steamAlive_) return;
    SteamAPI_RunCallbacks();
    PumpMessages();
}

std::vector<NetMessage> SteamTransport::DrainReceived() {
    std::vector<NetMessage> out;
    out.swap(inbox_);
    return out;
}

void SteamTransport::PumpMessages() {
    if (pollGroup_ == k_HSteamNetPollGroup_Invalid) return;
    SteamNetworkingMessage_t *msgs[64];
    int count = SteamNetworkingSockets()->ReceiveMessagesOnPollGroup(pollGroup_, msgs, 64);
    for (int i = 0; i < count; i++) {
        SteamNetworkingMessage_t *msg = msgs[i];
        uint64_t peer = msg->m_identityPeer.GetSteamID().ConvertToUint64();
        if (peer == 0) {
            auto it = connToPeer_.find(msg->m_conn);
            if (it != connToPeer_.end()) peer = it->second;
        }
        NetMessage netMsg;
        netMsg.peer = peer;
        netMsg.data.assign(static_cast<const uint8_t *>(msg->m_pData),
                           static_cast<const uint8_t *>(msg->m_pData) + msg->m_cbSize);
        inbox_.push_back(std::move(netMsg));
        msg->Release();
    }
}

bool SteamTransport::StartHost(const std::string &serverName, uint32_t maxPlayers,
                               std::string &err) {
    if (!steamAlive_) {
        err = lastError;
        return false;
    }
    Disconnect();

    pollGroup_ = SteamNetworkingSockets()->CreatePollGroup();
    listenSock_ = SteamNetworkingSockets()->CreateListenSocketP2P(kVirtualPort, 0, nullptr);
    if (listenSock_ == k_HSteamListenSocket_Invalid) {
        err = "Failed to create Steam listen socket";
        return false;
    }

    hosting_ = true;
    pendingServerName_ = serverName;
    pendingMaxPlayers_ = maxPlayers;
    advertisedPlayers_ = 1;
    advertisedMax_ = maxPlayers;

    SteamAPICall_t call = SteamMatchmaking()->CreateLobby(k_ELobbyTypePublic,
                                                          static_cast<int>(maxPlayers));
    m_LobbyCreated.Set(call, this, &SteamTransport::OnLobbyCreated);
    return true;
}

bool SteamTransport::StartClientTo(const DiscoveredServer &server, std::string &err) {
    if (!steamAlive_) {
        err = lastError;
        return false;
    }
    Disconnect();
    pollGroup_ = SteamNetworkingSockets()->CreatePollGroup();
    joiningLobby_ = CSteamID(static_cast<unsigned long long>(server.lobbyId));
    SteamAPICall_t call = SteamMatchmaking()->JoinLobby(joiningLobby_);
    m_LobbyEntered.Set(call, this, &SteamTransport::OnLobbyEntered);
    return true;
}

void SteamTransport::ConnectP2PTo(CSteamID hostId) {
    SteamNetworkingIdentity identity;
    identity.SetSteamID(hostId);
    clientConn_ = SteamNetworkingSockets()->ConnectP2P(identity, kVirtualPort, 0, nullptr);
    if (clientConn_ != k_HSteamNetConnection_Invalid) {
        SteamNetworkingSockets()->SetConnectionPollGroup(clientConn_, pollGroup_);
        inPollGroup_.insert(clientConn_);
        uint64_t peer = hostId.ConvertToUint64();
        connToPeer_[clientConn_] = peer;
        peerToConn_[peer] = clientConn_;
    }
}

void SteamTransport::Disconnect() {
    CloseAllConnections();
    if (listenSock_ != k_HSteamListenSocket_Invalid) {
        SteamNetworkingSockets()->CloseListenSocket(listenSock_);
        listenSock_ = k_HSteamListenSocket_Invalid;
    }
    if (pollGroup_ != k_HSteamNetPollGroup_Invalid) {
        SteamNetworkingSockets()->DestroyPollGroup(pollGroup_);
        pollGroup_ = k_HSteamNetPollGroup_Invalid;
    }
    if (lobbyId_.IsValid()) {
        SteamMatchmaking()->LeaveLobby(lobbyId_);
        lobbyId_ = CSteamID();
    }
    joiningLobby_ = CSteamID();
    hosting_ = false;
    inbox_.clear();
}

void SteamTransport::CloseAllConnections() {
    if (!steamAlive_) return;
    if (listenSock_ != k_HSteamListenSocket_Invalid ||
        clientConn_ != k_HSteamNetConnection_Invalid || !peerToConn_.empty()) {
        std::set<HSteamNetConnection> all;
        for (auto &kv : connToPeer_) all.insert(kv.first);
        if (clientConn_ != k_HSteamNetConnection_Invalid) all.insert(clientConn_);
        for (HSteamNetConnection c : all) SteamNetworkingSockets()->CloseConnection(c, 0, "", false);
    }
    connToPeer_.clear();
    peerToConn_.clear();
    inPollGroup_.clear();
    clientConn_ = k_HSteamNetConnection_Invalid;
}

bool SteamTransport::SendOnConn(HSteamNetConnection conn, const std::vector<uint8_t> &data) {
    if (conn == k_HSteamNetConnection_Invalid || data.empty()) return false;
    // Player-state streams at 20 Hz: unreliable is fine (next tick replaces it).
    int flags = k_nSteamNetworkingSend_Reliable;
    if (static_cast<Pkt>(data[0]) == Pkt::PlayerState)
        flags = k_nSteamNetworkingSend_UnreliableNoDelay;
    EResult r = SteamNetworkingSockets()->SendMessageToConnection(
        conn, data.data(), static_cast<uint32_t>(data.size()), flags, nullptr);
    return r == k_EResultOK;
}

bool SteamTransport::SendToPeer(uint64_t peer, const std::vector<uint8_t> &data) {
    auto it = peerToConn_.find(peer);
    if (it == peerToConn_.end()) return false;
    return SendOnConn(it->second, data);
}

bool SteamTransport::SendToHost(const std::vector<uint8_t> &data) {
    return SendOnConn(clientConn_, data);
}

bool SteamTransport::Broadcast(const std::vector<uint8_t> &data, uint64_t exceptPeer) {
    bool any = false;
    for (auto &kv : peerToConn_) {
        if (kv.first == exceptPeer) continue;
        if (SendOnConn(kv.second, data)) any = true;
    }
    return any;
}

std::vector<uint64_t> SteamTransport::ConnectedPeers() {
    std::vector<uint64_t> out;
    for (auto &kv : peerToConn_) out.push_back(kv.first);
    return out;
}

void SteamTransport::RefreshDiscovery() {
    if (!steamAlive_) return;
    SteamMatchmaking()->AddRequestLobbyListResultCountFilter(kMaxLobbyResults);
    SteamMatchmaking()->AddRequestLobbyListStringFilter("ver", "1", k_ELobbyComparisonEqual);
    SteamMatchmaking()->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
    SteamAPICall_t call = SteamMatchmaking()->RequestLobbyList();
    m_LobbyMatchList.Set(call, this, &SteamTransport::OnLobbyMatchList);
}

std::vector<DiscoveredServer> SteamTransport::Discovery() { return lobbies_; }

void SteamTransport::SetAdvertisedMap(const std::string &mapName) {
    advertisedMap_ = mapName;
    if (lobbyId_.IsValid()) ApplyLobbyData();
}

void SteamTransport::SetAdvertisedPlayers(uint32_t players, uint32_t maxPlayers) {
    advertisedPlayers_ = players;
    advertisedMax_ = maxPlayers;
    if (lobbyId_.IsValid()) ApplyLobbyData();
}

uint64_t SteamTransport::TakePendingJoinLobby() {
    uint64_t p = pendingJoinLobby_;
    pendingJoinLobby_ = 0;
    return p;
}

void SteamTransport::ApplyLobbyData() {
    if (!lobbyId_.IsValid()) return;
    char buf[16];
    SteamMatchmaking()->SetLobbyData(lobbyId_, "name", pendingServerName_.c_str());
    SteamMatchmaking()->SetLobbyData(lobbyId_, "map", advertisedMap_.c_str());
    SteamMatchmaking()->SetLobbyData(lobbyId_, "ver", "1");
    std::snprintf(buf, sizeof(buf), "%u", advertisedPlayers_);
    SteamMatchmaking()->SetLobbyData(lobbyId_, "players", buf);
    std::snprintf(buf, sizeof(buf), "%u", advertisedMax_);
    SteamMatchmaking()->SetLobbyData(lobbyId_, "maxplayers", buf);
    SteamMatchmaking()->SetLobbyJoinable(lobbyId_, true);
}

// ---- Callbacks -----------------------------------------------------------------

void SteamTransport::OnConnectionStatus(SteamNetConnectionStatusChangedCallback_t *pInfo) {
    HSteamNetConnection conn = pInfo->m_hConn;
    ESteamNetworkingConnectionState state = pInfo->m_info.m_eState;

    switch (state) {
    case k_ESteamNetworkingConnectionState_Connecting: {
        uint64_t peer = pInfo->m_info.m_identityRemote.GetSteamID().ConvertToUint64();
        if (peer != 0) {
            connToPeer_[conn] = peer;
            peerToConn_[peer] = conn;
        }
        // Incoming connections (from our listen socket) must be accepted.
        if (pInfo->m_info.m_hListenSocket != k_HSteamListenSocket_Invalid) {
            SteamNetworkingSockets()->AcceptConnection(conn);
        }
        if (pollGroup_ != k_HSteamNetPollGroup_Invalid && !inPollGroup_.count(conn)) {
            SteamNetworkingSockets()->SetConnectionPollGroup(conn, pollGroup_);
            inPollGroup_.insert(conn);
        }
        break;
    }
    case k_ESteamNetworkingConnectionState_Connected: {
        uint64_t peer = pInfo->m_info.m_identityRemote.GetSteamID().ConvertToUint64();
        if (peer != 0) {
            connToPeer_[conn] = peer;
            peerToConn_[peer] = conn;
        }
        if (pollGroup_ != k_HSteamNetPollGroup_Invalid && !inPollGroup_.count(conn)) {
            SteamNetworkingSockets()->SetConnectionPollGroup(conn, pollGroup_);
            inPollGroup_.insert(conn);
        }
        break;
    }
    case k_ESteamNetworkingConnectionState_ClosedByPeer:
    case k_ESteamNetworkingConnectionState_ProblemDetectedLocally:
    case k_ESteamNetworkingConnectionState_None: {
        auto itp = connToPeer_.find(conn);
        if (itp != connToPeer_.end()) {
            peerToConn_.erase(itp->second);
            connToPeer_.erase(itp);
        }
        inPollGroup_.erase(conn);
        if (conn == clientConn_) clientConn_ = k_HSteamNetConnection_Invalid;
        SteamNetworkingSockets()->CloseConnection(conn, 0, "", false);
        break;
    }
    default:
        break;
    }
}

void SteamTransport::OnJoinRequested(GameLobbyJoinRequested_t *pInfo) {
    if (pInfo && pInfo->m_steamIDLobby.IsValid())
        pendingJoinLobby_ = pInfo->m_steamIDLobby.ConvertToUint64();
}

void SteamTransport::OnLobbyCreated(LobbyCreated_t *pInfo, bool bIOFailure) {
    if (bIOFailure || !pInfo || pInfo->m_eResult != k_EResultOK) {
        lastError = "Steam lobby creation failed";
        hosting_ = false;
        return;
    }
    lobbyId_ = CSteamID(static_cast<unsigned long long>(pInfo->m_ulSteamIDLobby));
    ApplyLobbyData();
}

void SteamTransport::OnLobbyMatchList(LobbyMatchList_t *pInfo, bool bIOFailure) {
    lobbies_.clear();
    if (bIOFailure || !pInfo) return;
    int count = static_cast<int>(pInfo->m_nLobbiesMatching);
    char numBuf[16];
    for (int i = 0; i < count; i++) {
        CSteamID lobby = SteamMatchmaking()->GetLobbyByIndex(i);
        if (!lobby.IsValid()) continue;
        if (lobbyId_.IsValid() && lobby == lobbyId_) continue; // hide our own lobby
        DiscoveredServer s;
        s.name = SteamMatchmaking()->GetLobbyData(lobby, "name");
        if (s.name.empty()) s.name = "Unnamed server";
        s.mapName = SteamMatchmaking()->GetLobbyData(lobby, "map");
        if (s.mapName.empty()) s.mapName = advertisedMap_;
        s.lobbyId = lobby.ConvertToUint64();
        s.address = std::to_string(s.lobbyId);
        const char *players = SteamMatchmaking()->GetLobbyData(lobby, "players");
        s.players = players ? static_cast<uint32_t>(std::atoi(players)) : 0;
        const char *maxp = SteamMatchmaking()->GetLobbyData(lobby, "maxplayers");
        s.maxPlayers = maxp ? static_cast<uint32_t>(std::atoi(maxp)) : kMaxPlayers;
        (void)numBuf;
        s.viaSteam = true;
        lobbies_.push_back(std::move(s));
    }
}

void SteamTransport::OnLobbyEntered(LobbyEnter_t *pInfo, bool bIOFailure) {
    if (bIOFailure || !pInfo) return;
    CSteamID lobby(static_cast<unsigned long long>(pInfo->m_ulSteamIDLobby));
    if (!joiningLobby_.IsValid() || lobby != joiningLobby_) return; // e.g. our own create echo
    joiningLobby_ = CSteamID();
    if (pInfo->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess) {
        lastError = "Failed to join Steam lobby (response " +
                    std::to_string(pInfo->m_EChatRoomEnterResponse) + ")";
        return;
    }
    lobbyId_ = lobby;
    CSteamID owner = SteamMatchmaking()->GetLobbyOwner(lobby);
    if (owner.IsValid()) ConnectP2PTo(owner);
}

std::unique_ptr<ITransport> MakeSteamTransport(bool &alive) {
    auto transport = std::make_unique<SteamTransport>();
    alive = transport->SteamAlive();
    if (!alive) return nullptr;
    return transport;
}

} // namespace rc

#endif // RC_USE_STEAM
