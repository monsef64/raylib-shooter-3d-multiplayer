#include "protocol.h"

#include <algorithm>
#include <cstring>

namespace rc {

// ---- Writer ------------------------------------------------------------------
void Writer::U16(uint16_t v) {
    data.push_back(static_cast<uint8_t>(v & 0xFF));
    data.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}
void Writer::U32(uint32_t v) {
    data.push_back(static_cast<uint8_t>(v & 0xFF));
    data.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    data.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    data.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}
void Writer::F32(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    U32(bits);
}
void Writer::Vec3(const rc::Vec3 &v) { F32(v.x); F32(v.y); F32(v.z); }
void Writer::Str(const std::string &s) {
    uint16_t len = static_cast<uint16_t>(std::min<size_t>(s.size(), 200));
    U16(len);
    data.insert(data.end(), s.begin(), s.begin() + len);
}

// ---- Reader ------------------------------------------------------------------
uint8_t Reader::U8() {
    if (off + 1 > n) { ok = false; return 0; }
    return p[off++];
}
uint16_t Reader::U16() {
    if (off + 2 > n) { ok = false; return 0; }
    uint16_t v = static_cast<uint16_t>(p[off] | (p[off + 1] << 8));
    off += 2;
    return v;
}
uint32_t Reader::U32() {
    if (off + 4 > n) { ok = false; return 0; }
    uint32_t v = static_cast<uint32_t>(p[off]) |
                 (static_cast<uint32_t>(p[off + 1]) << 8) |
                 (static_cast<uint32_t>(p[off + 2]) << 16) |
                 (static_cast<uint32_t>(p[off + 3]) << 24);
    off += 4;
    return v;
}
float Reader::F32() {
    uint32_t bits = U32();
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}
rc::Vec3 Reader::Vec() {
    float x = F32(), y = F32(), z = F32();
    return {x, y, z};
}
std::string Reader::Str() {
    uint16_t len = U16();
    if (off + len > n) { ok = false; return ""; }
    std::string s(reinterpret_cast<const char *>(p + off), len);
    off += len;
    return s;
}

// ---- Builders ------------------------------------------------------------------
namespace {
Writer Begin(Pkt type) {
    Writer w;
    w.U8(static_cast<uint8_t>(type));
    return w;
}
} // namespace

std::vector<uint8_t> MakeHello(const std::string &playerName) {
    Writer w = Begin(Pkt::Hello);
    w.U32(kProtocolVersion);
    w.Str(playerName);
    return w.data;
}
std::vector<uint8_t> MakeWelcome(uint32_t yourId, uint8_t mapId) {
    Writer w = Begin(Pkt::Welcome);
    w.U32(yourId);
    w.U8(mapId); // host's map (MapId), so clients load the same world
    return w.data;
}
std::vector<uint8_t> MakePlayerState(uint32_t id, const rc::Vec3 &pos, const rc::Vec3 &vel,
                                     float yaw, float pitch, uint8_t flags, uint32_t ackSeq) {
    Writer w = Begin(Pkt::PlayerState);
    w.U32(id);
    w.Vec3(pos);
    w.Vec3(vel);
    w.F32(yaw);
    w.F32(pitch);
    w.U8(flags);
    w.U32(ackSeq);
    return w.data;
}
std::vector<uint8_t> MakeShot(uint32_t shooterId, uint32_t seq, const rc::Vec3 &origin,
                              const rc::Vec3 &dir, uint8_t weapon) {
    Writer w = Begin(Pkt::Shot);
    w.U32(shooterId);
    w.U32(seq);
    w.Vec3(origin);
    w.Vec3(dir);
    w.U8(weapon);
    return w.data;
}
std::vector<uint8_t> MakeTracer(uint32_t shooterId, uint32_t seq, const rc::Vec3 &from,
                                const rc::Vec3 &to, bool hitPlayer) {
    Writer w = Begin(Pkt::Tracer);
    w.U32(shooterId);
    w.U32(seq);
    w.Vec3(from);
    w.Vec3(to);
    w.U8(hitPlayer ? 1 : 0);
    return w.data;
}
std::vector<uint8_t> MakeDamage(uint32_t victimId, uint32_t attackerId, uint32_t damage,
                                uint32_t victimHealth, uint32_t seq, uint8_t flags) {
    Writer w = Begin(Pkt::Damage);
    w.U32(victimId);
    w.U32(attackerId);
    w.U32(damage);
    w.U32(victimHealth);
    w.U32(seq);
    w.U8(flags); // trailing byte: older peers just ignore it
    return w.data;
}
std::vector<uint8_t> MakeDeath(uint32_t victimId, uint32_t killerId, uint32_t victimDeaths,
                               uint32_t killerKills, uint8_t weapon) {
    Writer w = Begin(Pkt::Death);
    w.U32(victimId);
    w.U32(killerId);
    w.U32(victimDeaths);
    w.U32(killerKills);
    w.U8(weapon); // trailing byte: older peers just ignore it
    return w.data;
}

std::vector<uint8_t> MakeArmorSync(uint32_t id, uint8_t armor) {
    Writer w = Begin(Pkt::ArmorSync);
    w.U32(id);
    w.U8(armor);
    return w.data;
}

std::vector<uint8_t> MakeArmorPickup(uint8_t action, uint32_t id, const rc::Vec3 &pos) {
    Writer w = Begin(Pkt::ArmorPickup);
    w.U8(action);
    w.U32(id);
    w.Vec3(pos);
    return w.data;
}
std::vector<uint8_t> MakeRespawn(uint32_t id, const rc::Vec3 &pos, uint32_t health,
                                   uint32_t ackSeq) {
    Writer w = Begin(Pkt::Respawn);
    w.U32(id);
    w.Vec3(pos);
    w.U32(health);
    w.U32(ackSeq);
    return w.data;
}

std::vector<uint8_t> MakeInput(uint32_t seq, float yaw, float pitch, float wishX, float wishZ,
                               uint8_t buttons, int8_t lean, int8_t vehThr, int8_t vehSteer) {
    Writer w = Begin(Pkt::Input);
    w.U32(seq);
    w.F32(yaw);
    w.F32(pitch);
    w.F32(wishX);
    w.F32(wishZ);
    w.U8(buttons);
    w.U8(static_cast<uint8_t>(lean));
    w.U8(static_cast<uint8_t>(vehThr));
    w.U8(static_cast<uint8_t>(vehSteer));
    return w.data;
}

std::vector<uint8_t> MakeVehicleSync(uint8_t id, const rc::Vec3 &pos, float yaw, float speed,
                                     uint32_t driverId) {
    Writer w = Begin(Pkt::VehicleSync);
    w.U8(id);
    w.Vec3(pos);
    w.F32(yaw);
    w.F32(speed);
    w.U32(driverId);
    return w.data;
}

std::vector<uint8_t> MakeVehicleAction(uint8_t action, uint8_t vehicleId) {
    Writer w = Begin(Pkt::VehicleAction);
    w.U8(action);
    w.U8(vehicleId);
    return w.data;
}
std::vector<uint8_t> MakeHealthPickup(uint8_t action, uint32_t id, const rc::Vec3 &pos) {
    Writer w = Begin(Pkt::HealthPickup);
    w.U8(action);
    w.U32(id);
    w.Vec3(pos);
    return w.data;
}
std::vector<uint8_t> MakeHealthSync(uint32_t id, const std::string &name, uint32_t health,
                                    uint32_t kills, uint32_t deaths, bool alive) {
    Writer w = Begin(Pkt::HealthSync);
    w.U32(id);
    w.Str(name);
    w.U32(health);
    w.U32(kills);
    w.U32(deaths);
    w.U8(alive ? 1 : 0);
    return w.data;
}
std::vector<uint8_t> MakeChat(uint32_t fromId, const std::string &fromName,
                              const std::string &text) {
    Writer w = Begin(Pkt::Chat);
    w.U32(fromId);
    w.Str(fromName);
    w.Str(text);
    return w.data;
}
std::vector<uint8_t> MakeLeave(uint32_t id, const std::string &name) {
    Writer w = Begin(Pkt::Leave);
    w.U32(id);
    w.Str(name);
    return w.data;
}
std::vector<uint8_t> MakePing(uint32_t ticket) {
    Writer w = Begin(Pkt::Ping);
    w.U32(ticket);
    return w.data;
}
std::vector<uint8_t> MakePong(uint32_t ticket) {
    Writer w = Begin(Pkt::Pong);
    w.U32(ticket);
    return w.data;
}
std::vector<uint8_t> MakeServerInfo(const std::string &name, const std::string &mapName,
                                    uint32_t players, uint32_t maxPlayers) {
    Writer w = Begin(Pkt::ServerInfo);
    w.Str(name);
    w.Str(mapName);
    w.U32(players);
    w.U32(maxPlayers);
    return w.data;
}

std::vector<uint8_t> MakeGrenadeFire(uint32_t ownerId, uint32_t seq) {
    Writer w = Begin(Pkt::GrenadeFire);
    w.U32(ownerId);
    w.U32(seq);
    return w.data;
}
std::vector<uint8_t> MakeGrenadeState(uint32_t ownerId, uint32_t seq, const rc::Vec3 &pos,
                                     const rc::Vec3 &vel, bool alive) {
    Writer w = Begin(Pkt::GrenadeState);
    w.U32(ownerId);
    w.U32(seq);
    w.Vec3(pos);
    w.Vec3(vel);
    w.U8(alive ? 1 : 0);
    return w.data;
}
std::vector<uint8_t> MakeExplosion(const rc::Vec3 &pos) {
    Writer w = Begin(Pkt::Explosion);
    w.Vec3(pos);
    return w.data;
}
std::vector<uint8_t> MakePickupSync(bool available) {
    Writer w = Begin(Pkt::PickupSync);
    w.U8(available ? 1 : 0);
    return w.data;
}
std::vector<uint8_t> MakeWeaponSync(uint32_t playerId, uint8_t weapon, uint8_t specialAmmo) {
    Writer w = Begin(Pkt::WeaponSync);
    w.U32(playerId);
    w.U8(weapon);
    w.U8(specialAmmo);
    return w.data;
}

// ---- Parsers -------------------------------------------------------------------
namespace {
bool HeaderOk(const std::vector<uint8_t> &data, Pkt expect) {
    return data.size() >= 1 && static_cast<Pkt>(data[0]) == expect;
}
} // namespace

bool ParsePlayerState(const std::vector<uint8_t> &data, PlayerStateMsg &out) {
    if (!HeaderOk(data, Pkt::PlayerState)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.id = r.U32();
    out.pos = r.Vec();
    out.vel = r.Vec();
    out.yaw = r.F32();
    out.pitch = r.F32();
    out.flags = r.U8();
    out.ackSeq = r.U32();
    return r.ok;
}
bool ParseShot(const std::vector<uint8_t> &data, ShotMsg &out) {
    if (!HeaderOk(data, Pkt::Shot)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.shooterId = r.U32();
    out.seq = r.U32();
    out.origin = r.Vec();
    out.dir = r.Vec();
    out.weapon = r.U8();
    return r.ok;
}
bool ParseTracer(const std::vector<uint8_t> &data, TracerMsg &out) {
    if (!HeaderOk(data, Pkt::Tracer)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.shooterId = r.U32();
    out.seq = r.U32();
    out.from = r.Vec();
    out.to = r.Vec();
    out.hitPlayer = r.U8() != 0;
    return r.ok;
}
bool ParseDamage(const std::vector<uint8_t> &data, DamageMsg &out) {
    if (!HeaderOk(data, Pkt::Damage)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.victimId = r.U32();
    out.attackerId = r.U32();
    out.damage = r.U32();
    out.victimHealth = r.U32();
    out.seq = r.U32();
    if (!r.AtEnd()) out.flags = r.U8();
    return r.ok;
}
bool ParseDeath(const std::vector<uint8_t> &data, DeathMsg &out) {
    if (!HeaderOk(data, Pkt::Death)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.victimId = r.U32();
    out.killerId = r.U32();
    out.victimDeaths = r.U32();
    out.killerKills = r.U32();
    if (!r.AtEnd()) out.weapon = r.U8();
    return r.ok;
}

bool ParseArmorSync(const std::vector<uint8_t> &data, ArmorMsg &out) {
    if (!HeaderOk(data, Pkt::ArmorSync)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.id = r.U32();
    out.armor = r.U8();
    return r.ok;
}

bool ParseArmorPickup(const std::vector<uint8_t> &data, ArmorPickupMsg &out) {
    if (!HeaderOk(data, Pkt::ArmorPickup)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.action = r.U8();
    out.id = r.U32();
    out.pos = r.Vec();
    return r.ok;
}
bool ParseRespawn(const std::vector<uint8_t> &data, RespawnMsg &out) {
    if (!HeaderOk(data, Pkt::Respawn)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.id = r.U32();
    out.pos = r.Vec();
    out.health = r.U32();
    out.ackSeq = r.U32();
    return r.ok;
}

bool ParseInput(const std::vector<uint8_t> &data, NetInputMsg &out) {
    if (!HeaderOk(data, Pkt::Input)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.seq = r.U32();
    out.yaw = r.F32();
    out.pitch = r.F32();
    out.wishX = r.F32();
    out.wishZ = r.F32();
    out.buttons = r.U8();
    out.lean = static_cast<int8_t>(r.U8());
    out.vehThr = static_cast<int8_t>(r.U8());
    out.vehSteer = static_cast<int8_t>(r.U8());
    return r.ok;
}

bool ParseVehicleSync(const std::vector<uint8_t> &data, VehicleSyncMsg &out) {
    if (!HeaderOk(data, Pkt::VehicleSync)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.id = r.U8();
    out.pos = r.Vec();
    out.yaw = r.F32();
    out.speed = r.F32();
    out.driverId = r.U32();
    return r.ok;
}

bool ParseVehicleAction(const std::vector<uint8_t> &data, VehicleActionMsg &out) {
    if (!HeaderOk(data, Pkt::VehicleAction)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.action = r.U8();
    out.vehicleId = r.U8();
    return r.ok;
}
bool ParseHealthPickup(const std::vector<uint8_t> &data, HealthPickupMsg &out) {
    if (!HeaderOk(data, Pkt::HealthPickup)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.action = r.U8();
    out.id = r.U32();
    out.pos = r.Vec();
    return r.ok;
}

bool ParseHealthSync(const std::vector<uint8_t> &data, HealthSyncMsg &out) {
    if (!HeaderOk(data, Pkt::HealthSync)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.id = r.U32();
    out.name = r.Str();
    out.health = r.U32();
    out.kills = r.U32();
    out.deaths = r.U32();
    out.alive = r.U8() != 0;
    return r.ok;
}
bool ParseChat(const std::vector<uint8_t> &data, ChatMsg &out) {
    if (!HeaderOk(data, Pkt::Chat)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.fromId = r.U32();
    out.fromName = r.Str();
    out.text = r.Str();
    return r.ok;
}
bool ParseGrenadeFire(const std::vector<uint8_t> &data, GrenadeFireMsg &out) {
    if (!HeaderOk(data, Pkt::GrenadeFire)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.ownerId = r.U32();
    out.seq = r.U32();
    return r.ok;
}
bool ParseGrenadeState(const std::vector<uint8_t> &data, GrenadeStateMsg &out) {
    if (!HeaderOk(data, Pkt::GrenadeState)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.ownerId = r.U32();
    out.seq = r.U32();
    out.pos = r.Vec();
    out.vel = r.Vec();
    out.alive = r.U8() != 0;
    return r.ok;
}
bool ParseExplosion(const std::vector<uint8_t> &data, ExplosionMsg &out) {
    if (!HeaderOk(data, Pkt::Explosion)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.pos = r.Vec();
    return r.ok;
}
bool ParsePickupSync(const std::vector<uint8_t> &data, PickupSyncMsg &out) {
    if (!HeaderOk(data, Pkt::PickupSync)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.available = r.U8() != 0;
    return r.ok;
}
bool ParseWeaponSync(const std::vector<uint8_t> &data, WeaponSyncMsg &out) {
    if (!HeaderOk(data, Pkt::WeaponSync)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.playerId = r.U32();
    out.weapon = r.U8();
    out.specialAmmo = r.U8();
    return r.ok;
}
bool ParseServerInfo(const std::vector<uint8_t> &data, ServerInfoMsg &out) {
    if (!HeaderOk(data, Pkt::ServerInfo)) return false;
    Reader r(data.data(), data.size());
    r.U8();
    out.name = r.Str();
    out.map = r.Str();
    out.players = r.U32();
    out.maxPlayers = r.U32();
    return r.ok;
}

} // namespace rc
