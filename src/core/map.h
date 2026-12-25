// map.h -- playable maps (classic BLOCKYARD arena + ERANGEL island): cover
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

enum class BoxKind : uint8_t { Crate, Concrete, Barrier, Platform, Wall, Tree };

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

// Selectable maps. Arena is the original small map; Erangel is the large
// island. Values are persisted in save.cfg and sent in the Welcome packet.
enum class MapId : int { Arena = 0, Erangel = 1 };
inline constexpr const char *MapNameOf(MapId id) {
    return id == MapId::Erangel ? "ERANGEL" : "BLOCKYARD";
}
inline MapId MapIdFromName(const std::string &name) {
    return name == "ERANGEL" ? MapId::Erangel : MapId::Arena;
}

struct GameMap {
    std::string name = "BLOCKYARD";         // display/advertised name
    float halfSize = 32.0f;                 // playable area is [-halfSize, +halfSize]
    std::vector<MapBox> boxes;              // collidable cover / walls
    std::vector<MapBox> decor;              // non-collidable scenery (roofs, roads, canopy...)
    std::unordered_map<long long, std::vector<int>> boxGrid; // cell -> box indices
    std::vector<Vec3> spawns;               // feet positions
};

// The classic small arena (the game's first map): perimeter walls, crate
// stacks, chest-high barriers, pillars, central platform with stairs.
GameMap BuildArenaMap();

// The large Erangel-style island (1024x1024 m): towns, prison, container
// yard, hills, forests, roads, fields and a beach ring.
GameMap BuildErangelMap();

inline GameMap BuildMap(MapId id) {
    return id == MapId::Erangel ? BuildErangelMap() : BuildArenaMap();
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
