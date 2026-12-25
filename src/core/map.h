// map.h -- the "BLOCKYARD" arena: cover blocks, perimeter walls, spawns,
// and the raycast used by shooting / bot line-of-sight checks.
// Pure simulation data (no rendering types) so it can be unit-tested.
#pragma once

#include <cmath>
#include <cstdint>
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

struct GameMap {
    static constexpr const char *kName = "ERANGEL";
    float halfSize = 512.0f;                // playable island is [-halfSize, +halfSize]
    std::vector<MapBox> boxes;              // collidable cover / walls
    std::vector<MapBox> decor;              // non-collidable scenery (roofs, roads, canopy...)
    std::unordered_map<long long, std::vector<int>> boxGrid; // cell -> box indices
    std::vector<Vec3> spawns;               // feet positions
};

// Build the default small arena: perimeter walls, crate stacks, chest-high
// barriers, pillars, a raised central platform with stairs, corner towers.
GameMap BuildBlockyardMap();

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
