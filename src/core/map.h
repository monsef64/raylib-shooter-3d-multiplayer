// map.h -- playable maps (classic BLOCKYARD arena + CITY ocean world): cover
// blocks, spawns, and the raycast used by shooting / bot line-of-sight checks.
// Pure simulation data (no rendering types) so it can be unit-tested.
#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "math3d.h"

namespace rc {

enum class BoxKind : uint8_t { Crate, Concrete, Barrier, Platform, Wall, Tree, Terrain };

// Uniform spatial index over collidable boxes (cell size in metres). Physics
// queries only the cells overlapped by a body AABB instead of scanning every
// box, which is what makes a large map with many boxes cheap to simulate.
inline constexpr float kBoxGridCell = 16.0f;
inline int BoxGridCellOf(float v) {
    return static_cast<int>(std::floor(v / kBoxGridCell));
}
inline long long BoxGridKey(int cx, int cz) {
    return (static_cast<long long>(cx + 2048) << 32) |
           static_cast<long long>(static_cast<uint32_t>(cz + 2048));
}

struct MapBox {
    Aabb bounds;
    BoxKind kind = BoxKind::Concrete;
    uint8_t r = 128, g = 128, b = 128; // base colour (render layer may jitter)
};

// Selectable maps. Arena is the original small map; City is the large
// island. Values are persisted in save.cfg and sent in the Welcome packet.
enum class MapId : int { Arena = 0, City = 1 };
inline constexpr const char *MapNameOf(MapId id) {
    return id == MapId::City ? "CITY" : "BLOCKYARD";
}
inline MapId MapIdFromName(const std::string &name) {
    // "ERANGEL" accepted for compat with pre-1.4.0 hosts/clients.
    return (name == "CITY" || name == "ERANGEL") ? MapId::City : MapId::Arena;
}

// Where driveable vehicles are parked (per-map spawn points, filled by the
// map builders; vehicles themselves are simulated by the game layer).
struct VehicleSpawn {
    Vec3 pos;
    float yaw = 0.0f;
    uint8_t colorIdx = 0;
};

struct GameMap {
    std::string name = "BLOCKYARD";         // display/advertised name
    float halfSize = 32.0f;                 // playable area is [-halfSize, +halfSize]
    float seaFloorY = 0.0f;                 // floor plane when no box is underfoot
                                            // (0 = solid ground everywhere; <0 = ocean maps)
    std::vector<MapBox> boxes;              // collidable cover / walls
    std::vector<MapBox> decor;              // non-collidable scenery (roofs, roads, canopy...)
    std::unordered_map<long long, std::vector<int>> boxGrid; // cell -> box indices
    std::vector<Vec3> spawns;               // feet positions
    std::vector<VehicleSpawn> vehicles;     // parked-vehicle spawn points
};

// The classic small arena (the game's first map): perimeter walls, crate
// stacks, chest-high barriers, pillars, central platform with stairs.
GameMap BuildArenaMap();

// The large CITY ocean world (4096x4096 m): island towns, prison, container
// yard, hills, forests, roads, fields and a beach ring.
GameMap BuildCityMap();

inline GameMap BuildMap(MapId id) {
    return id == MapId::City ? BuildCityMap() : BuildArenaMap();
}

struct RayHit {
    bool hit = false;
    float t = 0.0f;       // distance along the (normalised) ray
    Vec3 point;           // world hit point
    int boxIndex = -2;    // >=0 map box, -1 ground plane, -2 nothing
};

// Cast against every box plus the ground plane y=0. `dir` must be normalised.
RayHit RaycastMap(const GameMap &map, const Vec3 &origin, const Vec3 &dir, float maxDist);

// Index of the spawn point furthest from all given enemy positions
// (falls back to index 0 when there are no enemies).
int PickSpawn(const GameMap &map, const std::vector<Vec3> &enemyFeetPositions);

} // namespace rc
