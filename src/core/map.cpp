#include "map.h"

#include <algorithm>
#include <cmath>

namespace rc {
namespace {

void AddBox(GameMap &m, float cx, float cz, float sizeX, float baseY, float sizeY, float sizeZ,
            BoxKind kind, uint8_t r, uint8_t g, uint8_t b) {
    MapBox box;
    box.bounds.min = {cx - sizeX * 0.5f, baseY, cz - sizeZ * 0.5f};
    box.bounds.max = {cx + sizeX * 0.5f, baseY + sizeY, cz + sizeZ * 0.5f};
    box.kind = kind;
    box.r = r; box.g = g; box.b = b;
    m.boxes.push_back(box);
}

void AddDecor(GameMap &m, float cx, float cz, float sx, float sy, float sz,
              uint8_t r, uint8_t g, uint8_t b) {
    MapBox box;
    box.bounds.min = {cx - sx * 0.5f, 0.0f, cz - sz * 0.5f};
    box.bounds.max = {cx + sx * 0.5f, sy, cz + sz * 0.5f};
    box.kind = BoxKind::Concrete;
    box.r = r; box.g = g; box.b = b;
    m.decor.push_back(box);
}

} // namespace

GameMap BuildBlockyardMap() {
    GameMap m;
    const float H = m.halfSize; // 32

    // ---- Perimeter walls (height 5) -------------------------------------
    const uint8_t WR = 105, WG = 112, WB = 120;
    AddBox(m, 0, -H, 2 * H + 2, 0, 5, 1.5f, BoxKind::Wall, WR, WG, WB); // north
    AddBox(m, 0, H, 2 * H + 2, 0, 5, 1.5f, BoxKind::Wall, WR, WG, WB);  // south
    AddBox(m, -H, 0, 1.5f, 0, 5, 2 * H + 2, BoxKind::Wall, WR, WG, WB); // west
    AddBox(m, H, 0, 1.5f, 0, 5, 2 * H + 2, BoxKind::Wall, WR, WG, WB);   // east

    // ---- Central raised platform with 0.5m stairs ------------------------
    // Platform top at y=1.5; steps of 0.5 on each side (auto-step/walkable).
    AddBox(m, 0, 0, 10, 0, 1.5f, 10, BoxKind::Platform, 138, 142, 148);
    for (int s = -1; s <= 1; s += 2) {
        AddBox(m, 0, s * 5.75f, 4, 0, 1.0f, 1.5f, BoxKind::Platform, 130, 134, 140);
        AddBox(m, 0, s * 7.0f, 4, 0, 0.5f, 1.0f, BoxKind::Platform, 126, 130, 136);
        AddBox(m, s * 5.75f, 0, 1.5f, 0, 1.0f, 4, BoxKind::Platform, 130, 134, 140);
        AddBox(m, s * 7.0f, 0, 1.0f, 0, 0.5f, 4, BoxKind::Platform, 126, 130, 136);
    }
    // One crate + one barrier on top of the platform.
    AddBox(m, -2.5f, -2.5f, 2, 1.5f, 2, 2, BoxKind::Crate, 176, 138, 84);
    AddBox(m, 3, 2.5f, 3, 1.5f, 1.15f, 0.8f, BoxKind::Barrier, 96, 120, 140);

    // ---- Crate stacks (1m cubes; pairs are jumpable cover) ---------------
    const uint8_t CR = 182, CG = 144, CB = 90;
    auto crate = [&](float x, float z, float baseY) {
        AddBox(m, x, z, 2, baseY, 2, 2, BoxKind::Crate, CR, CG, CB);
    };
    crate(-14, -12, 0); crate(-14, -12, 2);          // tall stack NW
    crate(-11.8f, -12, 0);                            // neighbour
    crate(14, 12, 0); crate(14, 12, 2);
    crate(11.8f, 12, 0);
    crate(-16, 14, 0); crate(-16, 14, 2);             // SW stack
    crate(16, -14, 0); crate(16, -14, 2);             // NE stack
    crate(-6, -16, 0); crate(8, 18, 0);               // singletons
    crate(-20, -4, 0); crate(20, 5, 0);
    crate(-9, 9, 0); crate(9, -9, 0);                 // inner singles
    crate(-4, -20, 0); crate(4, 20, 0);

    // ---- Chest-high barriers (1.15m, crouch = full cover) ----------------
    const uint8_t BR = 100, BG = 122, BB = 142;
    AddBox(m, -12, -22, 6, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 12, 22, 6, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, -22, 10, 0.8f, 0, 1.15f, 6, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 22, -10, 0.8f, 0, 1.15f, 6, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 0, -13, 5, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 0, 13, 5, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, -13, 0, 0.8f, 0, 1.15f, 5, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 13, 0, 0.8f, 0, 1.15f, 5, BoxKind::Barrier, BR, BG, BB);

    // ---- Concrete pillars / blocks (2x3x2, solid mid cover) --------------
    const uint8_t PR = 150, PG = 152, PB = 156;
    AddBox(m, -18, -18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, 18, 18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, 18, -18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, -18, 18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, -7, -7, 3, 0, 2.2f, 3, BoxKind::Concrete, 144, 146, 150);
    AddBox(m, 7, 7, 3, 0, 2.2f, 3, BoxKind::Concrete, 144, 146, 150);
    AddBox(m, 7, -18, 4, 0, 1.6f, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, -7, 18, 4, 0, 1.6f, 2, BoxKind::Concrete, PR, PG, PB);

    // ---- Spawn points (8, well inside the walls) --------------------------
    m.spawns = {{0, 0, -27}, {0, 0, 27}, {-27, 0, 0}, {27, 0, 0},
                {-24, 0, -24}, {24, 0, -24}, {-24, 0, 24}, {24, 0, 24}};

    // ---- Distant skyline decor (outside the walls, no collision) ----------
    AddDecor(m, -70, -90, 26, 34, 18, 84, 96, 110);
    AddDecor(m, -20, -110, 34, 48, 20, 76, 88, 102);
    AddDecor(m, 45, -95, 22, 28, 16, 90, 100, 114);
    AddDecor(m, 95, -40, 20, 40, 24, 80, 92, 106);
    AddDecor(m, 110, 30, 28, 30, 18, 86, 98, 110);
    AddDecor(m, 60, 105, 36, 44, 20, 78, 90, 104);
    AddDecor(m, -15, 115, 24, 26, 16, 88, 100, 114);
    AddDecor(m, -85, 70, 22, 38, 20, 82, 94, 108);
    AddDecor(m, -105, -15, 18, 24, 30, 90, 102, 112);

    return m;
}

RayHit RaycastMap(const GameMap &map, const Vec3 &origin, const Vec3 &dir, float maxDist) {
    RayHit best;
    best.t = maxDist;

    int idx = 0;
    for (const MapBox &box : map.boxes) {
        float t = RayAabbT(origin, dir, box.bounds, best.t);
        if (t >= 0.0f && t < best.t) {
            best.t = t;
            best.boxIndex = idx;
        }
        idx++;
    }

    // Ground plane y = 0.
    if (dir.y < -1e-8f) {
        float t = -origin.y / dir.y;
        if (t >= 0.0f && t < best.t) {
            best.t = t;
            best.boxIndex = -1;
        }
    }

    if (best.boxIndex != -2) {
        best.hit = true;
        best.point = origin + dir * best.t;
    }
    return best;
}

int PickSpawn(const GameMap &map, const std::vector<Vec3> &enemyFeetPositions) {
    if (map.spawns.empty()) return 0;
    if (enemyFeetPositions.empty()) return 0;
    int bestIdx = 0;
    float bestScore = -1.0f;
    int idx = 0;
    for (const Vec3 &s : map.spawns) {
        float minDistSq = 1e30f;
        for (const Vec3 &e : enemyFeetPositions) {
            float dx = s.x - e.x, dz = s.z - e.z;
            minDistSq = std::min(minDistSq, dx * dx + dz * dz);
        }
        if (minDistSq > bestScore) {
            bestScore = minDistSq;
            bestIdx = idx;
        }
        idx++;
    }
    return bestIdx;
}

} // namespace rc
