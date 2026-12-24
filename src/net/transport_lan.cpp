#include "transport_lan.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "../core/map.h"
#include "../core/protocol.h"
#include "transport_factory.h"

namespace rc {
namespace {

constexpr uint8_t kMagic[4] = {'R', 'P', 'L', '1'};
constexpr size_t kMaxPayload = 1200;

uint64_t PeerKey(const sockaddr_in &addr) {
    uint64_t ip = static_cast<uint32_t>(ntohl(addr.sin_addr.s_addr));
    return (ip << 32) | static_cast<uint64_t>(ntohs(addr.sin_port));
}

bool ParseIpPort(const std::string &text, uint16_t defaultPort, sockaddr_in &out,
                 std::string &err) {
    std::string host = text;
    uint16_t port = defaultPort;
    size_t colon = text.rfind(':');
    if (colon != std::string::npos) {
        host = text.substr(0, colon);
        std::string portStr = text.substr(colon + 1);
        if (!portStr.empty()) {
            long p = std::strtol(portStr.c_str(), nullptr, 10);
            if (p <= 0 || p > 65535) {
                err = "Invalid port in address '" + text + "'";
                return false;
            }
            port = static_cast<uint16_t>(p);
        }
    }
    if (host == "localhost" || host.empty()) host = "127.0.0.1";
    std::memset(&out, 0, sizeof(out));
    out.sin_family = AF_INET;
    out.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &out.sin_addr) != 1) {
        err = "Could not parse IP address '" + host + "' (expected e.g. 192.168.1.5[:7777])";
        return false;
    }
    return true;
}

void SetNonBlocking(RcSocket s) {
#if defined(_WIN32)
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
}

} // namespace

LanTransport::LanTransport() {
#if defined(_WIN32)
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
}

LanTransport::~LanTransport() { Disconnect(); }

uint16_t LanTransport::DefaultPort() {
    const char *env = std::getenv("RC_LAN_PORT");
    if (env && *env) {
        long p = std::strtol(env, nullptr, 10);
        if (p > 0 && p <= 65535) return static_cast<uint16_t>(p);
    }
    return 7777;
}

double LanTransport::NowSec() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

bool LanTransport::OpenSocket(std::string &err) {
    if (sock_ != kInvalidSocket) return true;
    sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock_ == kInvalidSocket) {
        err = "Failed to create UDP socket";
        return false;
    }
    int yes = 1;
    setsockopt(sock_, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&yes), sizeof(yes));
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof(yes));
    SetNonBlocking(sock_);
    return true;
}

void LanTransport::CloseSocket() {
    if (sock_ != kInvalidSocket) {
#if defined(_WIN32)
        closesocket(sock_);
#else
        close(sock_);
#endif
        sock_ = kInvalidSocket;
    }
}

bool LanTransport::SendRawTo(const sockaddr_in &addr, const std::vector<uint8_t> &payload) {
    if (sock_ == kInvalidSocket || payload.size() > kMaxPayload) return false;
    uint8_t frame[4 + 2 + kMaxPayload];
    std::memcpy(frame, kMagic, 4);
    uint16_t len = static_cast<uint16_t>(payload.size());
    frame[4] = static_cast<uint8_t>(len & 0xFF);
    frame[5] = static_cast<uint8_t>((len >> 8) & 0xFF);
    if (!payload.empty()) std::memcpy(frame + 6, payload.data(), payload.size());
    int sent = sendto(sock_, reinterpret_cast<const char *>(frame), 6 + (int)payload.size(), 0,
                      reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    return sent >= 0;
}

bool LanTransport::StartHost(const std::string &serverName, uint32_t maxPlayers,
                             std::string &err) {
    Disconnect();
    port_ = DefaultPort();
    if (!OpenSocket(err)) return false;
    sockaddr_in addr{};
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port_);
    if (bind(sock_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        err = "Could not bind UDP port " + std::to_string(port_) +
              " (is another host already running?)";
        CloseSocket();
        return false;
    }
    hosting_ = true;
    clientMode_ = false;
    serverName_ = serverName;
    advertisedPlayers_ = 1;
    advertisedMax_ = maxPlayers;
    lastAnnounce_ = 0.0;
    return true;
}

bool LanTransport::StartClientTo(const DiscoveredServer &server, std::string &err) {
    Disconnect();
    if (!OpenSocket(err)) return false;
    // Bind ephemeral port so we can receive broadcasts + replies.
    sockaddr_in addr{};
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(0);
    if (bind(sock_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        err = "Could not bind a local UDP port";
        CloseSocket();
        return false;
    }
    if (!ParseIpPort(server.address, DefaultPort(), hostAddr_, err)) {
        CloseSocket();
        return false;
    }
    hasHostAddr_ = true;
    clientMode_ = true;
    hosting_ = false;
    return true;
}

void LanTransport::Disconnect() {
    CloseSocket();
    hosting_ = false;
    clientMode_ = false;
    hasHostAddr_ = false;
    peers_.clear();
    inbox_.clear();
    lastAnnounce_ = 0.0;
}

void LanTransport::Poll() {
    double now = NowSec();
    // Idle (menus): keep a discovery socket open so LAN broadcasts are heard.
    if (sock_ == kInvalidSocket && !hosting_ && !clientMode_) {
        std::string err;
        if (OpenSocket(err)) {
            sockaddr_in addr{};
            std::memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
            addr.sin_port = htons(0);
            if (bind(sock_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0)
                CloseSocket();
        }
    }
    if (sock_ != kInvalidSocket) PumpReceive();

    if (hosting_ && sock_ != kInvalidSocket && now - lastAnnounce_ >= 1.0) {
        lastAnnounce_ = now;
        auto payload = MakeServerInfo(serverName_, GameMap::kName, advertisedPlayers_,
                                      advertisedMax_);
        sockaddr_in bcast{};
        std::memset(&bcast, 0, sizeof(bcast));
        bcast.sin_family = AF_INET;
        bcast.sin_port = htons(port_);
        bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        SendRawTo(bcast, payload);
    }

    // Prune stale peers / cache entries.
    for (auto it = peers_.begin(); it != peers_.end();) {
        if (now - it->second.lastSeen > 20.0) it = peers_.erase(it);
        else ++it;
    }
    for (auto it = discovered_.begin(); it != discovered_.end();) {
        if (now - it->second.lastSeen > 8.0) it = discovered_.erase(it);
        else ++it;
    }
}

void LanTransport::PumpReceive() {
    uint8_t buf[6 + kMaxPayload + 64];
    for (;;) {
        sockaddr_in from{};
#if defined(_WIN32)
        int fromLen = static_cast<int>(sizeof(from)); // WinSock uses int*, no socklen_t
#else
        socklen_t fromLen = sizeof(from);
#endif
#if defined(_WIN32)
        int received = recvfrom(sock_, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                                reinterpret_cast<sockaddr *>(&from), &fromLen);
#else
        ssize_t received = recvfrom(sock_, buf, sizeof(buf), 0,
                                    reinterpret_cast<sockaddr *>(&from), &fromLen);
#endif
        if (received <= 0) break;
        if (received < 6) continue;
        if (std::memcmp(buf, kMagic, 4) != 0) continue;
        uint16_t len = static_cast<uint16_t>(buf[4] | (buf[5] << 8));
        if (len > kMaxPayload || received < 6 + len) continue;
        std::vector<uint8_t> payload(buf + 6, buf + 6 + len);
        if (payload.empty()) continue;

        uint64_t key = PeerKey(from);
        double now = NowSec();

        if (static_cast<Pkt>(payload[0]) == Pkt::ServerInfo) {
            ServerInfoMsg info;
            if (ParseServerInfo(payload, info)) {
                CachedServer cs;
                cs.server.name = info.name;
                cs.server.mapName = info.map;
                char ipBuf[64] = {};
                inet_ntop(AF_INET, &from.sin_addr, ipBuf, sizeof(ipBuf));
                cs.server.address = std::string(ipBuf) + ":" + std::to_string(ntohs(from.sin_port));
                cs.server.players = info.players;
                cs.server.maxPlayers = info.maxPlayers;
                cs.server.viaSteam = false;
                cs.lastSeen = now;
                discovered_[key] = cs;
            }
            continue;
        }

        if (hosting_) {
            KnownPeer kp;
            kp.addr = from;
            kp.port = ntohs(from.sin_port);
            char ipBuf[64] = {};
            inet_ntop(AF_INET, &from.sin_addr, ipBuf, sizeof(ipBuf));
            kp.ip = ipBuf;
            kp.lastSeen = now;
            peers_[key] = kp;
        }
        NetMessage msg;
        msg.peer = key;
        msg.data = std::move(payload);
        inbox_.push_back(std::move(msg));
    }
}

std::vector<NetMessage> LanTransport::DrainReceived() {
    std::vector<NetMessage> out;
    out.swap(inbox_);
    return out;
}

bool LanTransport::SendToPeer(uint64_t peer, const std::vector<uint8_t> &data) {
    auto it = peers_.find(peer);
    if (it == peers_.end()) return false;
    return SendRawTo(it->second.addr, data);
}

bool LanTransport::SendToHost(const std::vector<uint8_t> &data) {
    if (!hasHostAddr_) return false;
    return SendRawTo(hostAddr_, data);
}

bool LanTransport::Broadcast(const std::vector<uint8_t> &data, uint64_t exceptPeer) {
    bool any = false;
    for (auto &kv : peers_) {
        if (kv.first == exceptPeer) continue;
        if (SendRawTo(kv.second.addr, data)) any = true;
    }
    return any;
}

std::vector<uint64_t> LanTransport::ConnectedPeers() {
    std::vector<uint64_t> out;
    double now = NowSec();
    for (auto &kv : peers_) {
        if (now - kv.second.lastSeen <= 20.0) out.push_back(kv.first);
    }
    return out;
}

std::vector<DiscoveredServer> LanTransport::Discovery() {
    std::vector<DiscoveredServer> out;
    double now = NowSec();
    for (auto &kv : discovered_) {
        if (now - kv.second.lastSeen <= 8.0) out.push_back(kv.second.server);
    }
    std::sort(out.begin(), out.end(), [](const DiscoveredServer &a, const DiscoveredServer &b) {
        return a.name < b.name;
    });
    return out;
}

std::unique_ptr<ITransport> MakeLanTransport() {
    return std::make_unique<LanTransport>();
}

#ifndef RC_USE_STEAM
std::unique_ptr<ITransport> MakeSteamTransport(bool &alive) {
    alive = false;
    return nullptr;
}
#endif

} // namespace rc
