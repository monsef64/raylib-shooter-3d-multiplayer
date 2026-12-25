// protocol.h -- wire format shared by every transport (Steam / LAN).
// Payloads are: [u8 type][type-specific little-endian fields].
// The host is authoritative for health / kills / deaths / respawns.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "math3d.h"

namespace rc {

inline constexpr uint32_t kProtocolVersion = 5; // v5: knife/sniper/grenade weapons (RPG removed), grenade throw packets
inline constexpr uint32_t kMaxPlayers = 12;  // simultaneous real players (host + clients)
inline constexpr uint32_t kMaxBots = 100000;  // host-simulated bots (not counted above)
inline constexpr uint32_t kBotIdBase = 1000000u; // bot ids are kBotIdBase + slot
inline constexpr uint32_t kBaseDamage = 25;
inline constexpr uint32_t kHeadshotDamage = 55;
inline constexpr float kShotRange = 200.0f;

enum class Pkt : uint8_t {
    Hello = 1,       // client -> host : u32 version, string name
    Welcome = 2,     // host -> client : u32 yourPlayerId
    PlayerState = 3, // id u32, pos vec3, vel vec3, yaw f32, pitch f32, flags u8
    Shot = 4,        // client -> host : shooterId u32, seq u32, origin vec3, dir vec3
    Tracer = 5,      // host -> all    : shooterId u32, seq u32, from vec3, to vec3, flags u8(bit0 = hitPlayer)
    Damage = 6,      // host -> all    : victimId, attackerId, damage, victimHealth, seq (all u32)
    Death = 7,       // host -> all    : victimId, killerId, victimDeaths, killerKills (all u32)
    Respawn = 8,     // host -> all    : id u32, pos vec3, health u32
    HealthSync = 9,  // host -> all    : id u32, name str, health u32, kills u32, deaths u32, alive u8
    Chat = 10,       // any -> host -> all : fromId u32, fromName str, text str
    Leave = 11,      // client -> host : id u32, name str   (best-effort goodbye)
    Ping = 12,       // client -> host : ticket u32
    Pong = 13,       // host -> client : ticket u32
    ServerInfo = 14, // LAN announce   : name str, map str, players u32, maxPlayers u32
    GrenadeFire = 15, // client -> host : ownerId u32, seq u32 (throw request)
    GrenadeState = 16,// host -> all    : ownerId u32, seq u32, pos vec3, vel vec3, alive u8 (20 Hz)
    Explosion = 17,  // host -> all    : pos vec3
    PickupSync = 18, // host -> all    : available u8 (sniper pickup)
    WeaponSync = 19, // host -> all    : playerId u32, weapon u8, specialAmmo u8 (grenades carried)
    Input = 20,      // client -> host : seq u32, yaw/pitch f32, wishX/Z f32, buttons u8,
                     //                  lean s8, vehThr s8, vehSteer s8 (60 Hz, x2 redundant)
    VehicleSync = 21, // host -> all   : id u8, pos vec3, yaw f32, speed f32, driverId u32
    VehicleAction = 22, // client -> host: action u8 (0 enter / 1 exit), vehicleId u8
    HealthPickup = 23,  // host -> all    : action u8 (0 spawn / 1 taken), id u32, pos vec3
    ArmorSync = 24,     // host -> all    : playerId u32, armor u8
    ArmorPickup = 25,   // host -> all    : action u8 (0 spawn / 1 taken), id u32, pos vec3
};

inline constexpr uint8_t kStateGrounded = 1 << 0;
inline constexpr uint8_t kStateCrouch = 1 << 1;
inline constexpr uint8_t kStateAlive = 1 << 2;
inline constexpr uint8_t kStateLeanL = 1 << 3;
inline constexpr uint8_t kStateLeanR = 1 << 4;
inline constexpr uint8_t kStateSwimming = 1 << 5;
inline constexpr uint8_t kStateDodge = 1 << 6; // mid dodge-roll (pose + whoosh)

// Input packet button bits.
inline constexpr uint8_t kInJump = 1 << 0;
inline constexpr uint8_t kInCrouch = 1 << 1;
inline constexpr uint8_t kInSprint = 1 << 2;
inline constexpr uint8_t kInBrake = 1 << 3;
inline constexpr uint8_t kInDodge = 1 << 4; // dodge triggered this step (C while sprinting)

// ---- Binary writer / reader ------------------------------------------------
struct Writer {
    std::vector<uint8_t> data;
    void U8(uint8_t v) { data.push_back(v); }
    void U16(uint16_t v);
    void U32(uint32_t v);
    void F32(float v);
    void Vec3(const rc::Vec3 &v);
    void Str(const std::string &s); // u16 length + bytes (clamped)
    std::vector<uint8_t> Take() { return data; }
};

struct Reader {
    const uint8_t *p = nullptr;
    size_t n = 0;
    size_t off = 0;
    bool ok = true;
    Reader(const uint8_t *data, size_t size) : p(data), n(size) {}
    uint8_t U8();
    uint16_t U16();
    uint32_t U32();
    float F32();
    rc::Vec3 Vec();
    std::string Str();
    bool AtEnd() const { return off >= n; }
};

// ---- Packet builders ---------------------------------------------------------
std::vector<uint8_t> MakeHello(const std::string &playerName);
std::vector<uint8_t> MakeWelcome(uint32_t yourId, uint8_t mapId = 0);
std::vector<uint8_t> MakePlayerState(uint32_t id, const rc::Vec3 &pos, const rc::Vec3 &vel,
                                     float yaw, float pitch, uint8_t flags, uint32_t ackSeq = 0);
std::vector<uint8_t> MakeShot(uint32_t shooterId, uint32_t seq, const rc::Vec3 &origin,
                              const rc::Vec3 &dir, uint8_t weapon = 0);
std::vector<uint8_t> MakeTracer(uint32_t shooterId, uint32_t seq, const rc::Vec3 &from,
                                const rc::Vec3 &to, bool hitPlayer);
std::vector<uint8_t> MakeDamage(uint32_t victimId, uint32_t attackerId, uint32_t damage,
                                uint32_t victimHealth, uint32_t seq, uint8_t flags = 0);
std::vector<uint8_t> MakeDeath(uint32_t victimId, uint32_t killerId, uint32_t victimDeaths,
                               uint32_t killerKills, uint8_t weapon = 255);
std::vector<uint8_t> MakeRespawn(uint32_t id, const rc::Vec3 &pos, uint32_t health,
                                   uint32_t ackSeq = 0);
std::vector<uint8_t> MakeHealthSync(uint32_t id, const std::string &name, uint32_t health,
                                    uint32_t kills, uint32_t deaths, bool alive);
std::vector<uint8_t> MakeChat(uint32_t fromId, const std::string &fromName,
                              const std::string &text);
std::vector<uint8_t> MakeLeave(uint32_t id, const std::string &name);
std::vector<uint8_t> MakePing(uint32_t ticket);
std::vector<uint8_t> MakePong(uint32_t ticket);
std::vector<uint8_t> MakeServerInfo(const std::string &name, const std::string &mapName,
                                    uint32_t players, uint32_t maxPlayers);
std::vector<uint8_t> MakeGrenadeFire(uint32_t ownerId, uint32_t seq);
std::vector<uint8_t> MakeGrenadeState(uint32_t ownerId, uint32_t seq, const rc::Vec3 &pos,
                                     const rc::Vec3 &vel, bool alive);
std::vector<uint8_t> MakeExplosion(const rc::Vec3 &pos);
std::vector<uint8_t> MakePickupSync(bool available);
std::vector<uint8_t> MakeWeaponSync(uint32_t playerId, uint8_t weapon, uint8_t specialAmmo);
std::vector<uint8_t> MakeInput(uint32_t seq, float yaw, float pitch, float wishX, float wishZ,
                               uint8_t buttons, int8_t lean, int8_t vehThr, int8_t vehSteer);
std::vector<uint8_t> MakeVehicleSync(uint8_t id, const rc::Vec3 &pos, float yaw, float speed,
                                     uint32_t driverId);
std::vector<uint8_t> MakeVehicleAction(uint8_t action, uint8_t vehicleId);
std::vector<uint8_t> MakeHealthPickup(uint8_t action, uint32_t id, const rc::Vec3 &pos);

// ---- Parsed views -------------------------------------------------------------
struct PlayerStateMsg {
    uint32_t id = 0;
    rc::Vec3 pos, vel;
    float yaw = 0, pitch = 0;
    uint8_t flags = 0;
    uint32_t ackSeq = 0; // last client input seq the host applied (own-player prediction)
};
struct NetInputMsg {
    uint32_t seq = 0;
    float yaw = 0, pitch = 0, wishX = 0, wishZ = 0;
    uint8_t buttons = 0;
    int8_t lean = 0, vehThr = 0, vehSteer = 0;
};
struct VehicleSyncMsg {
    uint8_t id = 0;
    rc::Vec3 pos;
    float yaw = 0, speed = 0;
    uint32_t driverId = 0;
};
struct VehicleActionMsg { uint8_t action = 0, vehicleId = 0; };
struct HealthPickupMsg { uint8_t action = 0; uint32_t id = 0; rc::Vec3 pos; };
struct ShotMsg { uint32_t shooterId = 0, seq = 0; rc::Vec3 origin, dir; uint8_t weapon = 0; };
struct TracerMsg { uint32_t shooterId = 0, seq = 0; rc::Vec3 from, to; bool hitPlayer = false; };
struct DamageMsg {
    uint32_t victimId = 0, attackerId = 0, damage = 0, victimHealth = 0, seq = 0;
    uint8_t flags = 0; // bit0: headshot
};
struct DeathMsg {
    uint32_t victimId = 0, killerId = 0, victimDeaths = 0, killerKills = 0;
    uint8_t weapon = 255; // WeaponId of the killing blow, 255 = world/none
};
struct ArmorMsg { uint32_t id = 0; uint8_t armor = 0; };
struct ArmorPickupMsg { uint8_t action = 0; uint32_t id = 0; rc::Vec3 pos; };
struct RespawnMsg { uint32_t id = 0; rc::Vec3 pos; uint32_t health = 0; uint32_t ackSeq = 0; };
struct HealthSyncMsg {
    uint32_t id = 0; std::string name; uint32_t health = 0, kills = 0, deaths = 0; bool alive = false;
};
struct ChatMsg { uint32_t fromId = 0; std::string fromName, text; };
struct ServerInfoMsg { std::string name, map; uint32_t players = 0, maxPlayers = 0; };

bool ParsePlayerState(const std::vector<uint8_t> &data, PlayerStateMsg &out);
bool ParseShot(const std::vector<uint8_t> &data, ShotMsg &out);
bool ParseTracer(const std::vector<uint8_t> &data, TracerMsg &out);
bool ParseDamage(const std::vector<uint8_t> &data, DamageMsg &out);
bool ParseDeath(const std::vector<uint8_t> &data, DeathMsg &out);
bool ParseRespawn(const std::vector<uint8_t> &data, RespawnMsg &out);
bool ParseInput(const std::vector<uint8_t> &data, NetInputMsg &out);
bool ParseVehicleSync(const std::vector<uint8_t> &data, VehicleSyncMsg &out);
bool ParseVehicleAction(const std::vector<uint8_t> &data, VehicleActionMsg &out);
bool ParseHealthPickup(const std::vector<uint8_t> &data, HealthPickupMsg &out);
bool ParseArmorSync(const std::vector<uint8_t> &data, ArmorMsg &out);
bool ParseArmorPickup(const std::vector<uint8_t> &data, ArmorPickupMsg &out);
std::vector<uint8_t> MakeArmorSync(uint32_t id, uint8_t armor);
std::vector<uint8_t> MakeArmorPickup(uint8_t action, uint32_t id, const rc::Vec3 &pos);
bool ParseHealthSync(const std::vector<uint8_t> &data, HealthSyncMsg &out);
bool ParseChat(const std::vector<uint8_t> &data, ChatMsg &out);
bool ParseServerInfo(const std::vector<uint8_t> &data, ServerInfoMsg &out);
struct GrenadeFireMsg { uint32_t ownerId = 0, seq = 0; };
struct GrenadeStateMsg { uint32_t ownerId = 0, seq = 0; rc::Vec3 pos, vel; bool alive = false; };
struct ExplosionMsg { rc::Vec3 pos; };
struct PickupSyncMsg { bool available = false; };
struct WeaponSyncMsg { uint32_t playerId = 0; uint8_t weapon = 0, specialAmmo = 0; };

bool ParseGrenadeFire(const std::vector<uint8_t> &data, GrenadeFireMsg &out);
bool ParseGrenadeState(const std::vector<uint8_t> &data, GrenadeStateMsg &out);
bool ParseExplosion(const std::vector<uint8_t> &data, ExplosionMsg &out);
bool ParsePickupSync(const std::vector<uint8_t> &data, PickupSyncMsg &out);
bool ParseWeaponSync(const std::vector<uint8_t> &data, WeaponSyncMsg &out);

} // namespace rc
