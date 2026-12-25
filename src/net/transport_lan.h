#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "transport.h"

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <winsock2.h>
    #include <ws2tcpip.h>
    using RcSocket = SOCKET;
    inline constexpr RcSocket kInvalidSocket = INVALID_SOCKET;
#else
    #include <arpa/inet.h>
    #include <fcntl.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <unistd.h>
    using RcSocket = int;
    inline constexpr RcSocket kInvalidSocket = -1;
#endif

namespace rc {

// Dependency-free UDP transport with broadcast discovery (port 7777).
// This is the fallback used when Steamworks is unavailable at runtime
// (no Steam client) or was not linked at build time.
class LanTransport : public ITransport {
public:
    LanTransport();
    ~LanTransport() override;

    const char *BackendName() const override { return "LAN (UDP)"; }
    bool IsSteam() const override { return false; }
    std::string PersonaName() const override { return "Player"; }

    void Poll() override;
    std::vector<NetMessage> DrainReceived() override;

    bool StartHost(const std::string &serverName, uint32_t maxPlayers, std::string &err) override;
    bool StartClientTo(const DiscoveredServer &server, std::string &err) override;
    void Disconnect() override;
    bool IsHosting() const override { return hosting_; }
    bool IsConnected() const override { return clientMode_ && hasHostAddr_; }

    bool SendToPeer(uint64_t peer, const std::vector<uint8_t> &data) override;
    bool SendToHost(const std::vector<uint8_t> &data) override;
    bool Broadcast(const std::vector<uint8_t> &data, uint64_t exceptPeer = 0) override;
    std::vector<uint64_t> ConnectedPeers() override;

    void RefreshDiscovery() override {}
    std::vector<DiscoveredServer> Discovery() override;

    void SetAdvertisedMap(const std::string &mapName) override { advertisedMap_ = mapName; }
    void SetAdvertisedPlayers(uint32_t players, uint32_t maxPlayers) override {
        advertisedPlayers_ = players;
        advertisedMax_ = maxPlayers;
    }

    static uint16_t DefaultPort();

private:
    static double NowSec();
    bool OpenSocket(std::string &err);
    void CloseSocket();
    bool SendRawTo(const sockaddr_in &addr, const std::vector<uint8_t> &payload);
    void PumpReceive();

    RcSocket sock_ = kInvalidSocket;
    bool hosting_ = false;
    bool clientMode_ = false;
    bool hasHostAddr_ = false;
    sockaddr_in hostAddr_{};
    uint16_t port_ = 7777;
    std::string serverName_;
    std::string advertisedMap_ = "BLOCKYARD";
    uint32_t advertisedPlayers_ = 1;
    uint32_t advertisedMax_ = 12;
    double lastAnnounce_ = 0.0;

    struct KnownPeer {
        sockaddr_in addr{};
        std::string ip;
        uint16_t port = 0;
        double lastSeen = 0.0;
    };
    std::map<uint64_t, KnownPeer> peers_; // host side

    struct CachedServer {
        DiscoveredServer server;
        double lastSeen = 0.0;
    };
    std::map<uint64_t, CachedServer> discovered_; // by peer key

    std::vector<NetMessage> inbox_;
};

} // namespace rc
