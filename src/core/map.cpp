#include "map.h"

#include <algorithm>
#include <cmath>
#include <random>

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

void AddDecorAt(GameMap &m, float cx, float cz, float sx, float baseY, float sy, float sz,
                uint8_t r, uint8_t g, uint8_t b) {
    MapBox box;
    box.bounds.min = {cx - sx * 0.5f, baseY, cz - sz * 0.5f};
    box.bounds.max = {cx + sx * 0.5f, baseY + sy, cz + sz * 0.5f};
    box.kind = BoxKind::Concrete;
    box.r = r; box.g = g; box.b = b;
    m.decor.push_back(box);
}


void BuildBoxGrid(GameMap &m) {
    m.boxGrid.clear();
    for (int i = 0; i < static_cast<int>(m.boxes.size()); i++) {
        const Aabb &b = m.boxes[static_cast<size_t>(i)].bounds;
        int x0 = BoxGridCellOf(b.min.x), x1 = BoxGridCellOf(b.max.x);
        int z0 = BoxGridCellOf(b.min.z), z1 = BoxGridCellOf(b.max.z);
        for (int cx = x0; cx <= x1; cx++)
            for (int cz = z0; cz <= z1; cz++)
                m.boxGrid[BoxGridKey(cx, cz)].push_back(i);
    }
}

} // namespace

GameMap BuildCityMap() {
    GameMap m;
    m.name = MapNameOf(MapId::City);
    m.halfSize = 2048.0f;   // 4096 x 4096 m ocean world
    m.seaFloorY = -4.0f;    // ocean floor (land is provided by plateau boxes)
    const float H = m.halfSize;
    std::mt19937 rng(20241224u);
    auto rr = [&](float lo, float hi) {
        std::uniform_real_distribution<float> d(lo, hi);
        return d(rng);
    };

    // ---- Islands: central landmass + 8 satellites over the ocean ----------
    // Plateau boxes (top y=0) ARE the walkable land on this ocean map;
    // between islands is open water (swimming) crossed by bridges.
    struct Island { float cx, cz, w, d; };
    const Island islands[] = {
        {0, 0, 1024, 1024},          // central island (original layout below)
        {0, -1350, 720, 520},        // N
        {0, 1350, 720, 520},         // S
        {1350, 0, 520, 720},         // E
        {-1350, 0, 520, 720},        // W
        {1350, -1350, 620, 620},     // NE
        {-1350, -1350, 620, 620},    // NW
        {1350, 1350, 620, 620},      // SE
        {-1350, 1350, 620, 620},     // SW
    };
    auto onLand = [&](float x, float z, float inset) {
        for (const Island &is : islands)
            if (std::abs(x - is.cx) < is.w * 0.5f - inset && std::abs(z - is.cz) < is.d * 0.5f - inset)
                return true;
        return false;
    };
    for (const Island &is : islands) {
        uint8_t shade = static_cast<uint8_t>(98 + (rng() % 14));
        AddBox(m, is.cx, is.cz, is.w, -2.0f, 2.0f, is.d, BoxKind::Terrain, shade,
               static_cast<uint8_t>(shade + 12), static_cast<uint8_t>(shade - 16));
    }

    // ---- Spawn points (16 central + 4 per satellite island) ----------------
    m.spawns = {{-450, 0, 350}, {450, 0, -350}, {-450, 0, -350}, {450, 0, 350},
                {0, 0, -470}, {0, 0, 470}, {-470, 0, 0}, {470, 0, 0},
                {-120, 0, -430}, {180, 0, 430}, {-420, 0, 120}, {420, 0, -120},
                {-60, 0, 300}, {90, 0, -300}, {300, 0, 300}, {-300, 0, -300}};
    for (size_t ii = 1; ii < sizeof(islands) / sizeof(islands[0]); ii++) {
        const Island &is = islands[ii];
        float ix = is.w * 0.5f - 48, iz = is.d * 0.5f - 48;
        m.spawns.push_back({is.cx - ix, 0, is.cz - iz});
        m.spawns.push_back({is.cx + ix, 0, is.cz - iz});
        m.spawns.push_back({is.cx - ix, 0, is.cz + iz});
        m.spawns.push_back({is.cx + ix, 0, is.cz + iz});
    }

    // ---- World boundary seawalls + central-island beach decor --------------
    const uint8_t WR = 100, WG = 105, WB = 112;
    AddBox(m, 0, -H, 2 * H + 2, -4, 7, 2, BoxKind::Wall, WR, WG, WB); // seabed to top 3
    AddBox(m, 0, H, 2 * H + 2, -4, 7, 2, BoxKind::Wall, WR, WG, WB);
    AddBox(m, -H, 0, 2, -4, 7, 2 * H + 2, BoxKind::Wall, WR, WG, WB);
    AddBox(m, H, 0, 2, -4, 7, 2 * H + 2, BoxKind::Wall, WR, WG, WB);
    // Beach tier (top 0.26, buried) on the central island rim only.
    AddDecorAt(m, 0, -504, 1020, -0.02f, 0.46f, 14, 192, 177, 132);
    AddDecorAt(m, 0, 504, 1020, -0.02f, 0.46f, 14, 192, 177, 132);
    AddDecorAt(m, -504, 0, 14, -0.02f, 0.46f, 1020, 192, 177, 132);
    AddDecorAt(m, 504, 0, 14, -0.02f, 0.46f, 1020, 192, 177, 132);

    // ---- Central town-square platform (kept from the classic BLOCKYARD) ----
    AddBox(m, 0, 0, 10, 0, 1.5f, 10, BoxKind::Platform, 138, 142, 148);
    for (int s = -1; s <= 1; s += 2) {
        AddBox(m, 0, s * 5.75f, 4, 0, 1.0f, 1.5f, BoxKind::Platform, 130, 134, 140);
        AddBox(m, 0, s * 7.0f, 4, 0, 0.5f, 1.0f, BoxKind::Platform, 126, 130, 136);
        AddBox(m, s * 5.75f, 0, 1.5f, 0, 1.0f, 4, BoxKind::Platform, 130, 134, 140);
        AddBox(m, s * 7.0f, 0, 1.0f, 0, 0.5f, 4, BoxKind::Platform, 126, 130, 136);
    }
    AddBox(m, -2.5f, -2.5f, 2, 1.5f, 2, 2, BoxKind::Crate, 176, 138, 84);
    AddBox(m, 3, 2.5f, 3, 1.5f, 1.15f, 0.8f, BoxKind::Barrier, 96, 120, 140);

    // ---- Wall segment helpers (houses with doors/windows) ------------------
    auto segX = [&](float x0, float x1, float z, float y0, float y1,
                    uint8_t r, uint8_t g, uint8_t b, BoxKind kind) {
        AddBox(m, (x0 + x1) * 0.5f, z, x1 - x0, y0, y1 - y0, 0.3f, kind, r, g, b);
    };
    auto segZ = [&](float z0, float z1, float x, float y0, float y1,
                    uint8_t r, uint8_t g, uint8_t b, BoxKind kind) {
        AddBox(m, x, (z0 + z1) * 0.5f, 0.3f, y0, y1 - y0, z1 - z0, kind, r, g, b);
    };
    auto windowWallX = [&](float cx, float z, float len, uint8_t r, uint8_t g, uint8_t b) {
        segX(cx - len * 0.5f, cx + len * 0.5f, z, 0.0f, 1.0f, r, g, b, BoxKind::Concrete);
        segX(cx - len * 0.5f, cx + len * 0.5f, z, 1.9f, 3.0f, r, g, b, BoxKind::Concrete);
        segX(cx - len * 0.5f, cx - len * 0.5f + 1.0f, z, 1.0f, 1.9f, r, g, b, BoxKind::Concrete);
        segX(cx - 0.5f, cx + 0.5f, z, 1.0f, 1.9f, r, g, b, BoxKind::Concrete);
        segX(cx + len * 0.5f - 1.0f, cx + len * 0.5f, z, 1.0f, 1.9f, r, g, b, BoxKind::Concrete);
    };
    auto windowWallZ = [&](float x, float cz, float len, uint8_t r, uint8_t g, uint8_t b) {
        segZ(cz - len * 0.5f, cz + len * 0.5f, x, 0.0f, 1.0f, r, g, b, BoxKind::Concrete);
        segZ(cz - len * 0.5f, cz + len * 0.5f, x, 1.9f, 3.0f, r, g, b, BoxKind::Concrete);
        segZ(cz - len * 0.5f, cz - len * 0.5f + 1.0f, x, 1.0f, 1.9f, r, g, b, BoxKind::Concrete);
        segZ(cz - 0.5f, cz + 0.5f, x, 1.0f, 1.9f, r, g, b, BoxKind::Concrete);
        segZ(cz + len * 0.5f - 1.0f, cz + len * 0.5f, x, 1.0f, 1.9f, r, g, b, BoxKind::Concrete);
    };
    auto doorWallX = [&](float cx, float z, float len, const std::vector<float> &gaps,
                         uint8_t r, uint8_t g, uint8_t b) {
        float cur = cx - len * 0.5f;
        float end = cx + len * 0.5f;
        for (float gap : gaps) {
            float gc = cx + gap;
            if (gc - 0.7f > cur) segX(cur, gc - 0.7f, z, 0.0f, 2.3f, r, g, b, BoxKind::Concrete);
            segX(gc - 0.7f, gc + 0.7f, z, 2.3f, 3.0f, r, g, b, BoxKind::Concrete); // lintel
            cur = gc + 0.7f;
        }
        if (end > cur) segX(cur, end, z, 0.0f, 2.3f, r, g, b, BoxKind::Concrete);
    };
    auto doorWallZ = [&](float x, float cz, float len, const std::vector<float> &gaps,
                         uint8_t r, uint8_t g, uint8_t b) {
        float cur = cz - len * 0.5f;
        float end = cz + len * 0.5f;
        for (float gap : gaps) {
            float gc = cz + gap;
            if (gc - 0.7f > cur) segZ(cur, gc - 0.7f, x, 0.0f, 2.3f, r, g, b, BoxKind::Concrete);
            segZ(gc - 0.7f, gc + 0.7f, x, 2.3f, 3.0f, r, g, b, BoxKind::Concrete);
            cur = gc + 0.7f;
        }
        if (end > cur) segZ(cur, end, x, 0.0f, 2.3f, r, g, b, BoxKind::Concrete);
    };

    auto addHouse = [&](float cx, float cz, float w, float d, int doorSide,
                        uint8_t r, uint8_t g, uint8_t b, uint8_t rr_, uint8_t rg, uint8_t rb) {
        float zn = cz - d * 0.5f, zs = cz + d * 0.5f;
        float xw = cx - w * 0.5f, xe = cx + w * 0.5f;
        if (doorSide == 0) doorWallX(cx, zn, w, {0.0f}, r, g, b); else windowWallX(cx, zn, w, r, g, b);
        if (doorSide == 1) doorWallX(cx, zs, w, {0.0f}, r, g, b); else windowWallX(cx, zs, w, r, g, b);
        if (doorSide == 2) doorWallZ(xw, cz, d, {0.0f}, r, g, b); else windowWallZ(xw, cz, d, r, g, b);
        if (doorSide == 3) doorWallZ(xe, cz, d, {0.0f}, r, g, b); else windowWallZ(xe, cz, d, r, g, b);
        AddDecorAt(m, cx, cz, w + 1.2f, 3.05f, 0.35f, d + 1.2f, rr_, rg, rb); // roof slab (visual)
        if (rng() % 3 == 0)
            AddBox(m, cx - w * 0.22f, cz + d * 0.18f, 1.4f, 0, 1.8f, 1.4f, BoxKind::Crate, 176, 138, 84);
    };

    // Scatter rejection shared by towns/trees/rocks (keeps spawns & square clear).
    struct Zone { float x, z, r; };
    const std::vector<Zone> townZones = {
        {0, -120, 112}, {190, -260, 98}, {-260, -180, 92}, {60, 330, 98},
        {-300, 240, 78}, {270, 90, 72},
        {0, -1350, 115}, {0, 1350, 115}, {1350, 0, 115}, {-1350, 0, 115},
        {1350, -1350, 105}, {-1350, -1350, 105}, {1350, 1350, 100}, {-1350, 1350, 100}};
    struct HillSpot { float x, z, base; };
    const std::vector<HillSpot> hillSpots = {
        {-360, -360, 92}, {380, -60, 80}, {140, -430, 70},
        {-230, -1520, 120}, {230, 1520, 115}, {1550, 230, 125}, {-1550, -230, 120},
        {1580, -1180, 135}, {-1580, -1180, 130}, {1180, 1580, 125}, {-1180, 1580, 120}};
    std::vector<Zone> hillZones;
    for (const HillSpot &hs : hillSpots) hillZones.push_back({hs.x, hs.z, hs.base * 0.62f});
    auto nearSpawn = [&](float x, float z, float rad) {
        for (const Vec3 &sp : m.spawns)
            if (std::hypot(x - sp.x, z - sp.z) < rad) return true;
        return false;
    };
    auto spotClear = [&](float x, float z, float spawnRad, float roadHalf) {
        if (std::abs(x) > H - 16 || std::abs(z) > H - 16) return false;
        if (!onLand(x, z, 14)) return false; // scatter stays on landmass plateaus
        if (std::hypot(x, z) < 48) return false; // town square
        if (nearSpawn(x, z, spawnRad)) return false;
        if (std::abs(x) < roadHalf || std::abs(z) < roadHalf) return false; // main roads
        for (const Zone &zn : townZones)
            if (std::hypot(x - zn.x, z - zn.z) < zn.r) return false;
        for (const Zone &zn : hillZones)
            if (std::hypot(x - zn.x, z - zn.z) < zn.r) return false;
        return true;
    };

    auto addTown = [&](float cx, float cz, int count, float spread) {
        std::vector<std::pair<float, float>> placed;
        const uint8_t wallCols[4][3] = {{172, 162, 142}, {152, 142, 130}, {142, 152, 162}, {166, 152, 132}};
        const uint8_t roofCols[3][3] = {{128, 74, 62}, {96, 92, 98}, {116, 84, 62}};
        for (int tries = 0; tries < count * 60 && static_cast<int>(placed.size()) < count; tries++) {
            float gx = static_cast<float>(static_cast<int>(rng() % 9) - 4) * spread * 0.22f;
            float gz = static_cast<float>(static_cast<int>(rng() % 9) - 4) * spread * 0.22f;
            float px = cx + gx + rr(-4.0f, 4.0f);
            float pz = cz + gz + rr(-4.0f, 4.0f);
            if (std::hypot(px, pz) < 48 || nearSpawn(px, pz, 26)) continue;
            bool clash = false;
            for (auto &q : placed)
                if (std::hypot(px - q.first, pz - q.second) < 20) { clash = true; break; }
            if (clash) continue;
            float w = 8.0f + static_cast<float>(rng() % 5);
            float d = 8.0f + static_cast<float>(rng() % 5);
            if (rng() % 2) std::swap(w, d);
            const uint8_t *wc = wallCols[rng() % 4];
            const uint8_t *rc = roofCols[rng() % 3];
            addHouse(px, pz, w, d, static_cast<int>(rng() % 4), wc[0], wc[1], wc[2], rc[0], rc[1], rc[2]);
            placed.push_back({px, pz});
        }
    };

    // ---- Towns -------------------------------------------------------------
    addTown(0, -120, 12, 90);      // Pochinki-style main town (north of square)
    addTown(190, -260, 10, 80);    // Yasnaya-style NE town
    addTown(-260, -180, 6, 70);    // Georgopol-style west town
    addTown(60, 330, 8, 75);       // Military-style south town
    addTown(-300, 240, 3, 45);     // prison village (inside walls below)
    // Satellite-island towns (one per island, centres are plateau centres)
    addTown(0, -1350, 10, 85);
    addTown(0, 1350, 9, 85);
    addTown(1350, 0, 9, 85);
    addTown(-1350, 0, 9, 85);
    addTown(1350, -1350, 8, 80);
    addTown(-1350, -1350, 8, 80);
    addTown(1350, 1350, 7, 75);
    addTown(-1350, 1350, 7, 75);

    // Georgopol container yard: stacked rusty boxes in rows.
    {
        const uint8_t contCols[4][3] = {{168, 84, 64}, {70, 110, 150}, {84, 140, 96}, {170, 140, 70}};
        for (int i = 0; i < 24; i++) {
            float px = -336.0f + static_cast<float>(i % 6) * 14.0f;
            float pz = -252.0f + static_cast<float>(i / 6) * 17.0f;
            const uint8_t *c = contCols[i % 4];
            AddBox(m, px, pz, 12, 0, 2.6f, 2.6f, BoxKind::Crate, c[0], c[1], c[2]);
            if (i % 3 == 0) AddBox(m, px, pz, 12, 2.6f, 2.6f, 2.6f, BoxKind::Crate, c[0], c[1], c[2]);
        }
    }

    // Military barracks: long buildings with three doors per long side.
    addHouse(28, 312, 26, 9, 1, 138, 142, 130, 92, 96, 92);
    {
        doorWallX(112, 318, 26, {-8.0f, 0.0f, 8.0f}, 138, 142, 130);
        doorWallX(112, 336, 26, {-8.0f, 0.0f, 8.0f}, 138, 142, 130);
        windowWallZ(112 - 13, 327, 18, 138, 142, 130);
        windowWallZ(112 + 13, 327, 18, 138, 142, 130);
        AddDecorAt(m, 112, 327, 27.2f, 3.05f, 0.35f, 19.2f, 92, 96, 92);
    }

    // Prison: walled compound with gate, corner watchtowers, houses inside.
    {
        const float cx = -300, cz = 240, half = 42;
        AddBox(m, cx, cz - half, 2 * half, 0, 4, 0.6f, BoxKind::Concrete, 130, 132, 136);
        AddBox(m, cx - half - 12, cz + half, 60, 0, 4, 0.6f, BoxKind::Concrete, 130, 132, 136);
        AddBox(m, cx + half + 12, cz + half, 60, 0, 4, 0.6f, BoxKind::Concrete, 130, 132, 136);
        AddBox(m, cx - half, cz, 0.6f, 0, 4, 2 * half, BoxKind::Concrete, 130, 132, 136);
        AddBox(m, cx + half, cz, 0.6f, 0, 4, 2 * half, BoxKind::Concrete, 130, 132, 136);
        const float corners[4][2] = {{-half, -half}, {half, -half}, {-half, half}, {half, half}};
        for (auto &cn : corners) {
            AddBox(m, cx + cn[0], cz + cn[1], 5, 0, 12, 5, BoxKind::Concrete, 120, 122, 126);
            AddBox(m, cx + cn[0], cz + cn[1], 7, 12, 0.6f, 7, BoxKind::Platform, 110, 112, 116);
        }
        addHouse(cx - 18, cz - 14, 10, 9, 1, 158, 150, 138, 120, 70, 60);
        addHouse(cx + 16, cz + 10, 11, 9, 0, 150, 144, 140, 96, 92, 98);
        addHouse(cx - 6, cz + 24, 9, 8, 0, 166, 156, 140, 116, 84, 62);
    }

    // Farm: big barn + silo.
    AddBox(m, 270, 90, 14, 0, 5, 9, BoxKind::Crate, 150, 110, 76);
    AddDecorAt(m, 270, 90, 15.5f, 5.05f, 0.4f, 10.5f, 110, 74, 60);
    AddBox(m, 288, 80, 3, 0, 10, 3, BoxKind::Concrete, 160, 162, 166);
    AddBox(m, 288, 80, 3.6f, 10, 1.2f, 3.6f, BoxKind::Concrete, 130, 132, 136);

    // Stepped hills (0.55 m ledges: auto-steppable, sniper perches on top).
    auto addHill = [&](float cx, float cz, float base) {
        for (int lvl = 0; lvl < 8; lvl++) {
            float size = base - static_cast<float>(lvl) * 11.0f;
            float hgt = static_cast<float>(lvl + 1) * 0.55f;
            uint8_t shade = static_cast<uint8_t>(120 - lvl * 5);
            AddBox(m, cx, cz, size, 0, hgt, size, BoxKind::Platform, shade,
                   static_cast<uint8_t>(shade + 12), shade);
        }
    };
    for (const HillSpot &hs : hillSpots) addHill(hs.x, hs.z, hs.base);

    // ---- Forest, rocks, hay bales (seeded scatter, kept off roads/spawns) --
    {
        int trees = 0;
        for (int tries = 0; tries < 20000 && trees < 550; tries++) {
            float px = rr(-(H - 24), H - 24), pz = rr(-(H - 24), H - 24);
            if (!spotClear(px, pz, 20, 10)) continue;
            AddBox(m, px, pz, 0.5f, 0, 3, 0.5f, BoxKind::Tree, 104, 80, 56);
            uint8_t gshade = static_cast<uint8_t>(86 + rng() % 40);
            AddDecorAt(m, px, pz, 3.4f, 2.7f, 2.2f, 3.4f, static_cast<uint8_t>(gshade * 0.6f), gshade, 52);
            trees++;
        }
        int rocks = 0;
        for (int tries = 0; tries < 9000 && rocks < 220; tries++) {
            float px = rr(-(H - 24), H - 24), pz = rr(-(H - 24), H - 24);
            if (!spotClear(px, pz, 16, 10)) continue;
            float sz = 1.2f + static_cast<float>(rng() % 28) / 10.0f;
            float ht = 0.8f + static_cast<float>(rng() % 18) / 10.0f;
            AddBox(m, px, pz, sz, 0, ht, sz * 0.8f, BoxKind::Concrete, 116, 118, 122);
            rocks++;
        }
        for (int gx = 0; gx < 6; gx++) {
            for (int gz = 0; gz < 6; gz++) {
                float px = 215.0f + gx * 38.0f + rr(-9.0f, 9.0f);
                float pz = 35.0f + gz * 36.0f + rr(-9.0f, 9.0f);
                if (nearSpawn(px, pz, 16)) continue;
                AddBox(m, px, pz, 1.3f, 0, 1.3f, 1.3f, BoxKind::Barrier, 196, 172, 96);
            }
        }
    }

    // ---- Roads & fields (visual decor slabs) -------------------------------
    auto roadV = [&](float x, float z0, float z1) {
        AddDecorAt(m, x, (z0 + z1) * 0.5f, 10, -0.09f, 0.36f, z1 - z0, 72, 74, 80); // top 0.27 (raised: anti z-fight)
    };
    auto roadH = [&](float z, float x0, float x1) {
        AddDecorAt(m, (x0 + x1) * 0.5f, z, x1 - x0, -0.04f, 0.42f, 10, 72, 74, 80); // top 0.38 (raised: anti z-fight)
    };
    roadV(0, -512, 512);
    roadH(0, -512, -6); roadH(0, 6, 512); // abut the vertical road (no coplanar overlap)
    // Satellite-island cross roads through each town centre.
    for (size_t ii = 1; ii < sizeof(islands) / sizeof(islands[0]); ii++) {
        const Island &is = islands[ii];
        roadV(is.cx, is.cz - is.d * 0.5f + 26, is.cz + is.d * 0.5f - 26);
        roadH(is.cz, is.cx - is.w * 0.5f + 26, is.cx - 6);
        roadH(is.cz, is.cx + 6, is.cx + is.w * 0.5f - 26);
    }
    roadH(-180, -500, 0); roadV(-260, -500, -180);      // to Georgopol
    roadH(-260, 0, 500); roadV(190, -500, -260);        // to Yasnaya
    roadV(60, 200, 500); roadH(330, -100, 400);         // to Military
    roadH(90, 150, 500);                                // to Farm
    roadV(-300, 60, 282);                               // to Prison
    auto field = [&](float cx, float cz, float w, float d, uint8_t r, uint8_t g, uint8_t b) {
        AddDecorAt(m, cx, cz, w, -0.14f, 0.34f, d, r, g, b); // top 0.20, buried bottom (raised: anti z-fight)
    };
    field(150, -140, 90, 50, 168, 158, 92);   // wheat
    field(-140, 120, 110, 60, 96, 134, 72);   // pasture
    field(320, 220, 120, 70, 158, 148, 86);
    field(-380, -60, 100, 60, 104, 140, 78);
    field(85, 180, 90, 50, 162, 152, 90);
    field(-90, -330, 100, 55, 100, 136, 74);
    // Satellite-island fields (clear of the town zones).
    field(180, -1500, 110, 60, 164, 154, 88);
    field(-190, 1500, 110, 60, 100, 138, 76);
    field(1500, -170, 60, 110, 158, 148, 86);
    field(-1500, 170, 60, 110, 104, 142, 80);
    field(1500, -1520, 100, 60, 160, 150, 90);
    field(-1500, 1520, 100, 60, 102, 140, 78);

    // ---- Bridges over the ocean channels ----------------------------------
    // Deck top y=0.25 with side rails and support pillars down to the seabed.
    // Road slabs on the decks sit at the 0.42 tier (above deck, below rails top).
    auto addBridge = [&](float x0, float z0, float x1, float z1) {
        const bool alongX = (z0 == z1);
        const float len = alongX ? std::abs(x1 - x0) : std::abs(z1 - z0);
        const float cx = (x0 + x1) * 0.5f, cz = (z0 + z1) * 0.5f;
        AddBox(m, cx, cz, alongX ? len : 10.0f, -1.2f, 1.45f, alongX ? 10.0f : len,
               BoxKind::Concrete, 128, 130, 134);
        if (alongX) {
            AddBox(m, cx, cz - 4.8f, len, 0.25f, 1.0f, 0.4f, BoxKind::Concrete, 118, 120, 124);
            AddBox(m, cx, cz + 4.8f, len, 0.25f, 1.0f, 0.4f, BoxKind::Concrete, 118, 120, 124);
        } else {
            AddBox(m, cx - 4.8f, cz, 0.4f, 0.25f, 1.0f, len, BoxKind::Concrete, 118, 120, 124);
            AddBox(m, cx + 4.8f, cz, 0.4f, 0.25f, 1.0f, len, BoxKind::Concrete, 118, 120, 124);
        }
        const int np = std::max(1, static_cast<int>(len / 55.0f));
        for (int i = 1; i <= np; i++) {
            float t = static_cast<float>(i) / static_cast<float>(np + 1);
            AddBox(m, x0 + (x1 - x0) * t, z0 + (z1 - z0) * t, 3.0f, -4.0f, 4.25f, 3.0f,
                   BoxKind::Concrete, 104, 106, 110);
        }
        AddDecorAt(m, cx, cz, alongX ? len : 9.0f, 0.12f, 0.3f, alongX ? 9.0f : len, 72, 74, 80);
    };
    // Radial bridges: central island <-> axis satellites.
    addBridge(0, -514, 0, -1096);
    addBridge(0, 514, 0, 1096);
    addBridge(514, 0, 1096, 0);
    addBridge(-514, 0, -1096, 0);
    // Ring bridges between neighbouring satellites.
    addBridge(360, -1350, 1042, -1350);
    addBridge(-360, -1350, -1042, -1350);
    addBridge(360, 1350, 1042, 1350);
    addBridge(-360, 1350, -1042, 1350);
    addBridge(1350, -1042, 1350, -362);
    addBridge(1350, 362, 1350, 1042);
    addBridge(-1350, -1042, -1350, -362);
    addBridge(-1350, 362, -1350, 1042);

    // A few classic crate stacks / barriers for mid-field cover near the square.
    auto crateStack = [&](float x, float z) {
        AddBox(m, x, z, 2, 0, 2, 2, BoxKind::Crate, 182, 144, 90);
        AddBox(m, x, z, 2, 2, 2, 2, BoxKind::Crate, 182, 144, 90);
    };
    crateStack(-34, 34); crateStack(36, -30); crateStack(-44, -26); crateStack(30, 44);
    AddBox(m, -26, 8, 6, 0, 1.15f, 0.8f, BoxKind::Barrier, 100, 122, 142);
    AddBox(m, 24, -10, 0.8f, 0, 1.15f, 6, BoxKind::Barrier, 100, 122, 142);
    AddBox(m, -16, -18, 2, 0, 3, 2, BoxKind::Concrete, 150, 152, 156);
    AddBox(m, 18, 20, 2, 0, 3, 2, BoxKind::Concrete, 150, 152, 156);

    // ---- Parked vehicles (town centres, square corners, bridge ends) -------
    {
        auto topAt = [&](float x, float z) {
            float best = m.seaFloorY;
            for (const MapBox &bx : m.boxes) {
                if (x < bx.bounds.min.x - 1.6f || x > bx.bounds.max.x + 1.6f ||
                    z < bx.bounds.min.z - 1.6f || z > bx.bounds.max.z + 1.6f)
                    continue;
                float top = bx.bounds.max.y;
                if (top <= 1.2f && top > best) best = top;
            }
            return best;
        };
        auto blockedAt = [&](float x, float z, float y) {
            for (const MapBox &bx : m.boxes) {
                if (bx.bounds.max.y <= y + 0.45f || bx.bounds.min.y >= y + 1.7f) continue;
                if (x > bx.bounds.min.x - 1.7f && x < bx.bounds.max.x + 1.7f &&
                    z > bx.bounds.min.z - 1.7f && z < bx.bounds.max.z + 1.7f)
                    return true;
            }
            return false;
        };
        std::vector<std::pair<float, float>> spots = {
            {18, 18}, {-18, 18}, {18, -18}, {-18, -18}, {0, 44}, {0, -44},
            {0, -120}, {190, -260}, {-260, -180}, {60, 330}, {-300, 240}, {270, 90},
            {0, -1350}, {0, 1350}, {1350, 0}, {-1350, 0},
            {1350, -1350}, {-1350, -1350}, {1350, 1350}, {-1350, 1350},
            {0, -560}, {0, 560}, {560, 0}, {-560, 0},
            {0, -1050}, {0, 1050}, {1050, 0}, {-1050, 0}};
        for (auto &sp : spots) {
            for (int t = 0; t < 6; t++) {
                float px = sp.first + (t == 0 ? 0.0f : rr(-9.0f, 9.0f));
                float pz = sp.second + (t == 0 ? 0.0f : rr(-9.0f, 9.0f));
                float py = topAt(px, pz);
                if (py <= m.seaFloorY + 0.5f) continue;
                if (blockedAt(px, pz, py)) continue;
                VehicleSpawn vs;
                vs.pos = {px, py, pz};
                vs.yaw = rr(0.0f, 6.2831853f);
                vs.colorIdx = static_cast<uint8_t>(rng() % 6);
                m.vehicles.push_back(vs);
                break;
            }
        }
    }

    BuildBoxGrid(m);
    return m;
}

GameMap BuildArenaMap() {
    GameMap m;
    m.name = MapNameOf(MapId::Arena);
    m.halfSize = 32.0f;
    const float H = m.halfSize; // 32 -> classic 64x64 m arena

    // ---- Perimeter walls (height 5) ---------------------------------------
    const uint8_t WR = 105, WG = 112, WB = 120;
    AddBox(m, 0, -H, 2 * H + 2, 0, 5, 1.5f, BoxKind::Wall, WR, WG, WB); // north
    AddBox(m, 0, H, 2 * H + 2, 0, 5, 1.5f, BoxKind::Wall, WR, WG, WB);  // south
    AddBox(m, -H, 0, 1.5f, 0, 5, 2 * H + 2, BoxKind::Wall, WR, WG, WB); // west
    AddBox(m, H, 0, 1.5f, 0, 5, 2 * H + 2, BoxKind::Wall, WR, WG, WB);   // east

    // ---- Central raised platform with 0.5 m stairs -------------------------
    AddBox(m, 0, 0, 10, 0, 1.5f, 10, BoxKind::Platform, 138, 142, 148);
    for (int s = -1; s <= 1; s += 2) {
        AddBox(m, 0, s * 5.75f, 4, 0, 1.0f, 1.5f, BoxKind::Platform, 130, 134, 140);
        AddBox(m, 0, s * 7.0f, 4, 0, 0.5f, 1.0f, BoxKind::Platform, 126, 130, 136);
        AddBox(m, s * 5.75f, 0, 1.5f, 0, 1.0f, 4, BoxKind::Platform, 130, 134, 140);
        AddBox(m, s * 7.0f, 0, 1.0f, 0, 0.5f, 4, BoxKind::Platform, 126, 130, 136);
    }
    AddBox(m, -2.5f, -2.5f, 2, 1.5f, 2, 2, BoxKind::Crate, 176, 138, 84);
    AddBox(m, 3, 2.5f, 3, 1.5f, 1.15f, 0.8f, BoxKind::Barrier, 96, 120, 140);

    // ---- Crate stacks -------------------------------------------------------
    const uint8_t CR = 182, CG = 144, CB = 90;
    auto crate = [&](float x, float z, float baseY) {
        AddBox(m, x, z, 2, baseY, 2, 2, BoxKind::Crate, CR, CG, CB);
    };
    crate(-14, -12, 0); crate(-14, -12, 2);
    crate(-11.8f, -12, 0);
    crate(14, 12, 0); crate(14, 12, 2);
    crate(11.8f, 12, 0);
    crate(-16, 14, 0); crate(-16, 14, 2);
    crate(16, -14, 0); crate(16, -14, 2);
    crate(-6, -16, 0); crate(8, 18, 0);
    crate(-20, -4, 0); crate(20, 5, 0);
    crate(-9, 9, 0); crate(9, -9, 0);
    crate(-4, -20, 0); crate(4, 20, 0);

    // ---- Chest-high barriers ------------------------------------------------
    const uint8_t BR = 100, BG = 122, BB = 142;
    AddBox(m, -12, -22, 6, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 12, 22, 6, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, -22, 10, 0.8f, 0, 1.15f, 6, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 22, -10, 0.8f, 0, 1.15f, 6, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 0, -13, 5, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 0, 13, 5, 0, 1.15f, 0.8f, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, -13, 0, 0.8f, 0, 1.15f, 5, BoxKind::Barrier, BR, BG, BB);
    AddBox(m, 13, 0, 0.8f, 0, 1.15f, 5, BoxKind::Barrier, BR, BG, BB);

    // ---- Concrete pillars / blocks ------------------------------------------
    const uint8_t PR = 150, PG = 152, PB = 156;
    AddBox(m, -18, -18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, 18, 18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, 18, -18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, -18, 18, 2, 0, 3, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, -7, -7, 3, 0, 2.2f, 3, BoxKind::Concrete, 144, 146, 150);
    AddBox(m, 7, 7, 3, 0, 2.2f, 3, BoxKind::Concrete, 144, 146, 150);
    AddBox(m, 7, -18, 4, 0, 1.6f, 2, BoxKind::Concrete, PR, PG, PB);
    AddBox(m, -7, 18, 4, 0, 1.6f, 2, BoxKind::Concrete, PR, PG, PB);

    // Two parked vehicles (mid-edge, clear of spawns).
    m.vehicles.push_back({{-28, 0, -10}, 0.4f, 1});
    m.vehicles.push_back({{28, 0, 10}, -2.4f, 3});
    m.vehicles.push_back({{24, 0, -20}, 0.0f, 4});   // east lane (verified clear)
    m.vehicles.push_back({{-24, 0, 20}, 3.14159f, 5}); // west lane, facing south

    // ---- Spawn points (8, well inside the walls) ----------------------------
    m.spawns = {{0, 0, -27}, {0, 0, 27}, {-27, 0, 0}, {27, 0, 0},
                {-24, 0, -24}, {24, 0, -24}, {-24, 0, 24}, {24, 0, 24}};

    // ---- Distant skyline decor (outside the walls, no collision) ------------
    AddDecorAt(m, -70, -90, 26, 0, 34, 18, 84, 96, 110);
    AddDecorAt(m, -20, -110, 34, 0, 48, 20, 76, 88, 102);
    AddDecorAt(m, 45, -95, 22, 0, 28, 16, 90, 100, 114);
    AddDecorAt(m, 95, -40, 20, 0, 40, 24, 80, 92, 106);
    AddDecorAt(m, 110, 30, 28, 0, 30, 18, 86, 98, 110);
    AddDecorAt(m, 60, 105, 36, 0, 44, 20, 78, 90, 104);
    AddDecorAt(m, -15, 115, 24, 0, 26, 16, 88, 100, 114);
    AddDecorAt(m, -85, 70, 22, 0, 38, 20, 82, 94, 108);
    AddDecorAt(m, -105, -15, 18, 0, 24, 30, 90, 102, 112);

    BuildBoxGrid(m);
    return m;
}

RayHit RaycastMap(const GameMap &map, const Vec3 &origin, const Vec3 &dir, float maxDist) {
    RayHit best;
    best.t = maxDist;

    auto testBox = [&](int idx) {
        float t = RayAabbT(origin, dir, map.boxes[static_cast<size_t>(idx)].bounds, best.t);
        if (t >= 0.0f && t < best.t) {
            best.t = t;
            best.boxIndex = idx;
        }
    };

    if (map.boxGrid.empty()) {
        for (int i = 0; i < static_cast<int>(map.boxes.size()); i++) testBox(i);
    } else {
        // Walk the XZ grid cells the ray passes through (Amanatides-Woo DDA)
        // and only test boxes indexed in those cells: every box the ray can
        // hit has its footprint in a visited cell. Stops early once the next
        // cell entry is beyond the current best hit.
        int cx = BoxGridCellOf(origin.x), cz = BoxGridCellOf(origin.z);
        const int stepX = dir.x > 1e-8f ? 1 : (dir.x < -1e-8f ? -1 : 0);
        const int stepZ = dir.z > 1e-8f ? 1 : (dir.z < -1e-8f ? -1 : 0);
        auto boundaryT = [&](float o, float d, int cell, int step) -> float {
            if (step == 0 || std::abs(d) < 1e-12f) return 1e30f;
            float b = (cell + (step > 0 ? 1 : 0)) * kBoxGridCell;
            return (b - o) / d;
        };
        float tMaxX = boundaryT(origin.x, dir.x, cx, stepX);
        float tMaxZ = boundaryT(origin.z, dir.z, cz, stepZ);
        const float tDeltaX = stepX != 0 && std::abs(dir.x) > 1e-12f
                                  ? std::abs(kBoxGridCell / dir.x) : 1e30f;
        const float tDeltaZ = stepZ != 0 && std::abs(dir.z) > 1e-12f
                                  ? std::abs(kBoxGridCell / dir.z) : 1e30f;
        // A box is indexed in every cell its footprint covers, but a ray only
        // needs testing once: dedupe via a small visited stamp is overkill --
        // duplicate RayAabbT calls on shared-edge boxes are cheap and bounded
        // by the cell count along the ray.
        int guard = 0;
        float tEnter = 0.0f;
        while (tEnter <= best.t && tEnter <= maxDist && guard++ < 4096) {
            auto it = map.boxGrid.find(BoxGridKey(cx, cz));
            if (it != map.boxGrid.end())
                for (int idx : it->second) testBox(idx);
            if (tMaxX < tMaxZ) {
                tEnter = tMaxX;
                cx += stepX;
                tMaxX += tDeltaX;
            } else {
                tEnter = tMaxZ;
                cz += stepZ;
                tMaxZ += tDeltaZ;
            }
        }
    }

    // Floor plane (seaFloorY: 0 on land maps, ocean floor on CITY).
    if (dir.y < -1e-8f) {
        float t = (map.seaFloorY - origin.y) / dir.y;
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
