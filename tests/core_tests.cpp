// core_tests.cpp -- headless tests for the simulation core.
// These link only src/core/* + settings (no raylib / GPU / Steam), so they
// run anywhere:  cmake --build build --target core_tests && ctest --test-dir build
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "../src/core/audio_synth.h"
#include "../src/core/bot_vision.h"
#include "../src/core/weapons.h"
#include "../src/core/map.h"
#include "../src/core/player_physics.h"
#include "../src/core/protocol.h"
#include "../src/settings.h"

using namespace rc;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_failures++;                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(a, b, eps) CHECK(std::abs(static_cast<float>(a) - b) <= (eps))

static void StepSeconds(PlayerBody &body, const MoveInput &input, float seconds,
                        const GameMap &map) {
    const float dt = 1.0f / 60.0f;
    int steps = static_cast<int>(seconds / dt);
    for (int i = 0; i < steps; i++) StepBody(body, input, dt, map);
}

static void TestMath() {
    CHECK_NEAR(Length(Vec3{3, 4, 0}), 5.0f, 1e-4f);
    CHECK_NEAR(Dot({1, 2, 3}, {4, 5, 6}), 32.0f, 1e-4f);
    Vec3 c = Cross({1, 0, 0}, {0, 1, 0});
    CHECK_NEAR(c.x, 0.0f, 1e-6f);
    CHECK_NEAR(c.y, 0.0f, 1e-6f);
    CHECK_NEAR(c.z, 1.0f, 1e-6f);
    CHECK_NEAR(Length(Normalize({0, 3, 4})), 1.0f, 1e-5f);

    Aabb box{{0, 0, 0}, {2, 2, 2}};
    CHECK_NEAR(RayAabbT({-5, 1, 1}, {1, 0, 0}, box, 100.0f), 5.0f, 1e-4f);
    CHECK_NEAR(RayAabbT({-5, 5, 1}, {1, 0, 0}, box, 100.0f), -1.0f, 1e-4f);
    CHECK_NEAR(RayAabbT({1, 1, 1}, {1, 0, 0}, box, 100.0f), 0.0f, 1e-4f); // inside
    CHECK_NEAR(RayAabbT({-5, 1, 1}, {1, 0, 0}, box, 3.0f), -1.0f, 1e-4f); // beyond maxDist

    // Shortest-arc damping across the +/-pi seam.
    float a = AngleDamp(3.0f, -3.0f, 10.0f, 0.5f);
    CHECK(std::abs(WrapAngle(a - (-3.0f))) < 0.6f);
    CHECK_NEAR(WrapAngle(4.0f * kPi), 0.0f, 1e-4f);

    Vec3 f0 = ForwardFromYawPitch(0.0f, 0.0f);
    CHECK_NEAR(f0.z, -1.0f, 1e-6f);
    Vec3 fUp = ForwardFromYawPitch(0.0f, 1.0f);
    CHECK(fUp.y > 0.8f);
}

static void TestArenaMap() {
    GameMap arena = BuildArenaMap();
    CHECK(arena.name == "BLOCKYARD");
    CHECK_NEAR(arena.halfSize, 32.0f, 0.001f);
    CHECK(arena.spawns.size() == 8);
    CHECK(arena.boxes.size() >= 35);
    CHECK(!arena.boxGrid.empty());
    // Northward ray from the centre hits the perimeter wall (inner z=-31.25).
    RayHit wall = RaycastMap(arena, {0, 2, 0}, {0, 0, -1}, 100.0f);
    CHECK(wall.hit);
    CHECK(wall.boxIndex >= 0);
    CHECK_NEAR(wall.point.z, -31.25f, 0.05f);
    for (const Vec3 &sp : arena.spawns)
        CHECK(!BodyCollides(arena, sp, kPlayerHeight));
    // MapId helpers + BuildMap dispatch.
    CHECK(MapNameOf(MapId::Arena) == std::string("BLOCKYARD"));
    CHECK(MapNameOf(MapId::Erangel) == std::string("ERANGEL"));
    CHECK(MapIdFromName("ERANGEL") == MapId::Erangel);
    CHECK(MapIdFromName("whatever") == MapId::Arena);
    CHECK_NEAR(BuildMap(MapId::Arena).halfSize, 32.0f, 0.001f);
    CHECK_NEAR(BuildMap(MapId::Erangel).halfSize, 512.0f, 0.001f);
}

static void TestMap() {
    GameMap map = BuildErangelMap();
    CHECK(map.boxes.size() >= 400);
    CHECK(map.spawns.size() == 16);
    CHECK(map.halfSize >= 256.0f);          // large island map
    CHECK(!map.boxGrid.empty());            // spatial index built for physics
    for (const Vec3 &s : map.spawns) {
        CHECK(std::abs(s.x) < map.halfSize && std::abs(s.z) < map.halfSize);
        CHECK(!BodyCollides(map, s, kPlayerHeight));
    }

    // Straight down hits the ground plane at y=0 (open ground, away from the platform).
    RayHit ground = RaycastMap(map, {20, 5, -24}, {0, -1, 0}, 100.0f);
    CHECK(ground.hit);
    CHECK(ground.boxIndex == -1);
    CHECK_NEAR(ground.t, 5.0f, 1e-4f);

    // Northward ray from near the north edge hits the seawall (inner z=-511).
    RayHit wall = RaycastMap(map, {0, 2, -480}, {0, 0, -1}, 100.0f);
    CHECK(wall.hit);
    CHECK(wall.boxIndex >= 0);
    CHECK_NEAR(wall.point.z, -511.0f, 0.05f);

    // Upward ray from the middle hits nothing.
    RayHit sky = RaycastMap(map, {0, 2, 0}, {0, 1, 0}, 50.0f);
    CHECK(!sky.hit);

    // PickSpawn prefers the point farthest from enemies.
    int idx = PickSpawn(map, {map.spawns[0]});
    CHECK(idx != 0);
    CHECK(PickSpawn(map, {}) == 0);
}

static void TestPhysics() {
    GameMap map = BuildErangelMap();

    // Gravity: dropped player lands and grounds.
    {
        PlayerBody b;
        b.pos = {20, 5, -24};
        MoveInput in;
        StepSeconds(b, in, 2.0f, map);
        CHECK_NEAR(b.pos.y, 0.0f, 0.02f);
        CHECK(b.grounded);
    }

    // Walking north (-Z) moves and stays grounded.
    {
        PlayerBody b;
        b.pos = {20, 0, -24};
        b.yaw = 0.0f;
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 1.0f, map);
        CHECK(b.pos.z < -3.0f);
        CHECK(b.grounded);
    }

    // Perimeter wall blocks movement.
    {
        PlayerBody b;
        b.pos = {0, 0, -505.0f};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 2.0f, map);
        CHECK(b.pos.z > -511.0f + kPlayerHalf - 0.05f);
        CHECK(b.pos.z < -506.0f);
    }

    // Jump rises then lands.
    {
        PlayerBody b;
        b.pos = {20, 0, -24};
        MoveInput in;
        StepSeconds(b, in, 0.2f, map); // settle onto the ground first
        CHECK(b.grounded);
        float maxY = 0.0f;
        for (int i = 0; i < 120; i++) {
            MoveInput step = in;
            step.jump = (i == 0);
            StepBody(b, step, 1.0f / 60.0f, map);
            maxY = std::max(maxY, b.pos.y);
        }
        CHECK(maxY > 1.0f && maxY < 1.9f); // ~1.53m for v=8.2,g=22 (sans step assists)
        CHECK_NEAR(b.pos.y, 0.0f, 0.05f);
        CHECK(b.grounded);
    }

    // Auto-step: walking into the 0.5m platform stair raises the player.
    {
        PlayerBody b;
        b.pos = {0, 0, 9.0f};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 2.0f, map);
        CHECK(b.pos.y >= 0.45f);
    }

    // Crouch lowers eye height.
    {
        PlayerBody b;
        CHECK_NEAR(b.Eye().y - b.pos.y, kEyeHeight, 1e-6f);
        b.crouch = true;
        CHECK_NEAR(b.Eye().y - b.pos.y, kCrouchEyeHeight, 1e-6f);
        CHECK_NEAR(b.Height(), kCrouchHeight, 1e-6f);
    }

    // BodyCollides detects a player sunk into the wall.
    CHECK(BodyCollides(map, {0, 0, -512.0f}, kPlayerHeight));
    CHECK(!BodyCollides(map, {20, 0, -24}, kPlayerHeight));
}

static void TestProtocol() {
    // PlayerState round-trip.
    {
        Vec3 pos{1.5f, 2.5f, -3.5f}, vel{0.25f, -1.0f, 4.0f};
        auto data = MakePlayerState(7, pos, vel, 1.25f, -0.4f, kStateAlive | kStateGrounded);
        PlayerStateMsg m;
        CHECK(ParsePlayerState(data, m));
        CHECK(m.id == 7);
        CHECK_NEAR(m.pos.x, 1.5f, 1e-5f);
        CHECK_NEAR(m.pos.z, -3.5f, 1e-5f);
        CHECK_NEAR(m.vel.y, -1.0f, 1e-5f);
        CHECK_NEAR(m.yaw, 1.25f, 1e-5f);
        CHECK_NEAR(m.pitch, -0.4f, 1e-5f);
        CHECK((m.flags & kStateAlive) != 0);
        // Truncated packet must fail cleanly.
        data.resize(data.size() - 4);
        CHECK(!ParsePlayerState(data, m));
    }
    // Shot round-trip.
    {
        auto data = MakeShot(3, 42, {0, 1.6f, 0}, {0, 0, -1});
        ShotMsg m;
        CHECK(ParseShot(data, m));
        CHECK(m.shooterId == 3 && m.seq == 42);
        CHECK_NEAR(m.dir.z, -1.0f, 1e-6f);
    }
    // Damage / Death / Respawn / HealthSync round-trips.
    {
        DamageMsg m;
        CHECK(ParseDamage(MakeDamage(2, 5, 55, 45, 9), m));
        CHECK(m.victimId == 2 && m.attackerId == 5 && m.damage == 55 && m.victimHealth == 45);
        DeathMsg d;
        CHECK(ParseDeath(MakeDeath(2, 5, 3, 7), d));
        CHECK(d.victimDeaths == 3 && d.killerKills == 7);
        RespawnMsg r;
        CHECK(ParseRespawn(MakeRespawn(4, {10, 0, -10}, 100), r));
        CHECK(r.id == 4 && r.health == 100);
        CHECK_NEAR(r.pos.x, 10.0f, 1e-5f);
        HealthSyncMsg h;
        CHECK(ParseHealthSync(MakeHealthSync(9, "BOT-Alpha", 80, 2, 1, true), h));
        CHECK(h.name == "BOT-Alpha" && h.health == 80 && h.kills == 2 && h.alive);
    }
    // Chat + ServerInfo round-trips (strings with spaces).
    {
        ChatMsg c;
        CHECK(ParseChat(MakeChat(1, "monsef", "hello world gg"), c));
        CHECK(c.fromName == "monsef" && c.text == "hello world gg");
        ServerInfoMsg s;
        CHECK(ParseServerInfo(MakeServerInfo("My server", "BLOCKYARD", 3, 12), s));
        CHECK(s.name == "My server" && s.players == 3 && s.maxPlayers == 12);
    }
    // Wrong-type payloads are rejected by the typed parsers.
    {
        PlayerStateMsg m;
        CHECK(!ParsePlayerState(MakePing(1), m));
        CHECK(!ParsePlayerState({}, m));
    }
    // Shot weapon byte round-trip.
    {
        ShotMsg m;
        CHECK(ParseShot(MakeShot(3, 42, {0, 1.6f, 0}, {0, 0, -1}, 2), m));
        CHECK(m.weapon == 2);
    }
    // RPG / pickup / weapon-sync round-trips.
    {
        RocketFireMsg rf;
        CHECK(ParseRocketFire(MakeRocketFire(5, 99), rf));
        CHECK(rf.ownerId == 5 && rf.seq == 99);
        RocketStateMsg rs;
        CHECK(ParseRocketState(MakeRocketState(5, 99, {1, 2, 3}, {0, 0, -42}, true), rs));
        CHECK(rs.alive && rs.ownerId == 5);
        CHECK_NEAR(rs.pos.y, 2.0f, 1e-5f);
        CHECK_NEAR(rs.vel.z, -42.0f, 1e-5f);
        ExplosionMsg ex;
        CHECK(ParseExplosion(MakeExplosion({-4, 1, 7}), ex));
        CHECK_NEAR(ex.pos.x, -4.0f, 1e-5f);
        PickupSyncMsg ps;
        CHECK(ParsePickupSync(MakePickupSync(true), ps));
        CHECK(ps.available);
        WeaponSyncMsg ws;
        CHECK(ParseWeaponSync(MakeWeaponSync(8, 3, 2), ws));
        CHECK(ws.playerId == 8 && ws.weapon == 3 && ws.rockets == 2);
        CHECK(!ParseRocketState(MakeExplosion({0, 0, 0}), rs));
        CHECK(kProtocolVersion == 3);
        CHECK(kMaxBots == 1024);
        {   // Welcome carries id + map byte; older (short) packets still parse.
            auto w = MakeWelcome(42, 1);
            Reader r(w.data(), w.size());
            CHECK(r.U8() == static_cast<uint8_t>(Pkt::Welcome));
            CHECK(r.U32() == 42);
            CHECK(!r.AtEnd());
            CHECK(r.U8() == 1);
            auto w0 = MakeWelcome(7);
            Reader r0(w0.data(), w0.size());
            r0.U8();
            CHECK(r0.U32() == 7);
            CHECK(r0.U8() == 0); // default map = arena
        }
        CHECK(kBotIdBase > 900u && kBotIdBase > kMaxPlayers);
    }
}

static void TestAudio() {
    PcmSfx shot = GenerateShot();
    CHECK(!shot.Empty());
    CHECK(shot.sampleRate == 44100);
    CHECK_NEAR(shot.Duration(), 0.35f, 0.01f);
    float peak = PeakAbs(shot);
    CHECK(peak > 0.85f && peak <= 1.0f);
    CHECK(RmsLevel(shot) > 0.05);            // loud gunshot body, not silence
    CHECK(std::abs(shot.samples.back()) < 0.05f); // faded tail

    // M4 variants: muzzle shot + bolt-cycle clicks in the between-shots
    // window (~75-110 ms), variants audibly distinct.
    for (int v = 0; v < 3; v++) {
        PcmSfx m4 = GenerateM4Shot(v);
        CHECK(!m4.Empty() && m4.sampleRate == 44100);
        CHECK_NEAR(m4.Duration(), 0.26f, 0.01f);
        CHECK(PeakAbs(m4) > 0.8f);
        float cyc = 0.0f;
        int a = static_cast<int>(0.075f * 44100);
        int b = static_cast<int>(0.11f * 44100);
        for (int i = a; i < b && i < static_cast<int>(m4.samples.size()); i++)
            cyc = std::max(cyc, std::abs(m4.samples[static_cast<size_t>(i)]));
        CHECK(cyc > 0.05f);
    }
    CHECK(std::abs(GenerateM4Shot(0).samples[4000] - GenerateM4Shot(1).samples[4000]) > 1e-6f);

    // Footsteps: alternating feet, short audible thuds.
    {
        PcmSfx stepL = GenerateFootstep(true);
        PcmSfx stepR = GenerateFootstep(false);
        CHECK(PeakAbs(stepL) > 0.5f && PeakAbs(stepR) > 0.5f);
        CHECK(stepL.Duration() > 0.1f && stepL.Duration() < 0.25f);
        CHECK(RmsLevel(stepL) > 0.02 && RmsLevel(stepR) > 0.02);
        CHECK(std::abs(stepL.samples[1000] - stepR.samples[1000]) > 1e-6f);
    }

    PcmSfx hit = GenerateHitTick();
    CHECK(PeakAbs(hit) > 0.6f && hit.Duration() < 0.15f);
    PcmSfx kill = GenerateKillConfirm();
    CHECK(PeakAbs(kill) > 0.6f);
    PcmSfx reload = GenerateReload();
    CHECK(reload.Duration() > 0.9f);
    CHECK(RmsLevel(reload) > 0.02);
    PcmSfx empty = GenerateEmptyClick();
    CHECK(PeakAbs(empty) > 0.5f && empty.Duration() < 0.1f);
    PcmSfx spawn = GenerateSpawnBlip();
    CHECK(PeakAbs(spawn) > 0.5f);

    // New weapon / explosion sounds: generated, audible, sensible lengths.
    PcmSfx pistol = GeneratePistolShot();
    CHECK(PeakAbs(pistol) > 0.6f && pistol.Duration() > 0.1f && pistol.Duration() < 0.25f);
    PcmSfx katana = GenerateKatanaSwing();
    CHECK(PeakAbs(katana) > 0.5f && katana.Duration() > 0.15f);
    PcmSfx rocket = GenerateRocketLaunch();
    CHECK(PeakAbs(rocket) > 0.6f && rocket.Duration() > 0.3f);
    PcmSfx boom = GenerateExplosionBoom();
    CHECK(PeakAbs(boom) > 0.7f && boom.Duration() > 0.6f);
    PcmSfx pickup = GeneratePickupChime();
    CHECK(PeakAbs(pickup) > 0.5f);
    CHECK(RmsLevel(boom) > 0.05);

    // WAV writer produces a valid RIFF header.
    const char *path = "core_test_sfx.wav";
    CHECK(WriteWav16(path, shot));
    std::ifstream in(path, std::ios::binary);
    char magic[12] = {};
    in.read(magic, 12);
    CHECK(std::string(magic, 4) == "RIFF");
    CHECK(std::string(magic + 8, 4) == "WAVE");
    in.seekg(0, std::ios::end);
    long size = static_cast<long>(in.tellg());
    CHECK(size == 44 + static_cast<long>(shot.samples.size() * 2));
    in.close();
    std::remove(path);
}

static void TestSettings() {
    const char *path = "core_test_settings.cfg";
    Settings s;
    s.mouseSens = 1.7f;
    s.volume = 0.42f;
    s.playerName = "tester";
    s.bots = 4;
    s.mapId = 1;
    s.showMinimap = false;
    s.realisticGraphics = true;
    CHECK(s.Save(path));
    Settings loaded;
    CHECK(loaded.Load(path));
    CHECK_NEAR(loaded.mouseSens, 1.7f, 0.01f);
    CHECK_NEAR(loaded.volume, 0.42f, 0.01f);
    CHECK(loaded.playerName == "tester");
    CHECK(loaded.bots == 4);
    CHECK(loaded.mapId == 1);
    CHECK(Settings().mapId == 0); // arena is the default map
    CHECK(!loaded.showMinimap);
    CHECK(loaded.realisticGraphics);
    CHECK(!Settings().realisticGraphics); // off by default
    std::remove(path);

    // Out-of-range values are clamped on load.
    {
        std::ofstream out("core_test_bad.cfg");
        out << "volume=9\nbots=99999\nmouse_sens=-5\nmap=99\n";
    }
    Settings clamped;
    CHECK(clamped.Load("core_test_bad.cfg"));
    CHECK(clamped.volume <= 1.0f && clamped.mouseSens >= 0.1f && clamped.bots == 1024);
    CHECK(clamped.mapId == 1); // out-of-range map clamped to Erangel
    std::remove("core_test_bad.cfg");
}

static void TestBhop() {
    GameMap map = BuildErangelMap();
    const float dt = 1.0f / 60.0f;

    // Plain run (no jump) tops out at walk speed.
    {
        PlayerBody b;
        b.pos = {0, 0, 24};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 1.2f, map); // stops before the z=13 barrier
        float hs = std::sqrt(b.vel.x * b.vel.x + b.vel.z * b.vel.z);
        CHECK_NEAR(hs, kWalkSpeed, kWalkSpeed * 0.08f);
    }
    // Strafe-bhop: wishDir angled ~35 degrees off velocity each frame while
    // holding jump must build speed well past walk speed (Half-Life style).
    {
        PlayerBody b;
        b.pos = {0, 0, 24};
        MoveInput in;
        in.jump = true; // held down: re-jumps the instant we land
        float maxSpeed = 0.0f;
        for (int i = 0; i < 900; i++) {
            float hs = std::sqrt(b.vel.x * b.vel.x + b.vel.z * b.vel.z);
            if (hs > 0.1f) {
                float ca = std::cos(0.85f), sa = std::sin(0.85f);
                float dx = b.vel.x / hs, dz = b.vel.z / hs;
                in.wishDir = {dx * ca + dz * sa, 0.0f, -dx * sa + dz * ca};
            } else {
                in.wishDir = {0, 0, -1};
            }
            StepBody(b, in, dt, map);
            hs = std::sqrt(b.vel.x * b.vel.x + b.vel.z * b.vel.z);
            if (hs > maxSpeed) maxSpeed = hs;
            if (std::abs(b.pos.x) > 29.0f || std::abs(b.pos.z) > 29.0f) {
                b.pos = {0, 0, 20};
                b.vel = {0, 0, -hs * 0.85f};
            }
        }
        CHECK(maxSpeed > kWalkSpeed * 1.3f);
    }
    // Holding jump with no input must not conjure speed from nothing.
    {
        PlayerBody b;
        b.pos = {12, 0, 12};
        MoveInput in;
        in.jump = true;
        StepSeconds(b, in, 2.0f, map);
        float hs = std::sqrt(b.vel.x * b.vel.x + b.vel.z * b.vel.z);
        CHECK(hs < 0.1f);
    }
}

static void TestWeapons() {
    CHECK(WeaponDefOf(WeaponId::M4).magSize == 30);
    CHECK(WeaponDefOf(WeaponId::M4).damage == 25);
    CHECK(WeaponDefOf(WeaponId::M4).hitscan);
    CHECK(WeaponDefOf(WeaponId::Pistol).magSize == 12);
    CHECK(WeaponDefOf(WeaponId::Pistol).damage > WeaponDefOf(WeaponId::M4).damage);
    CHECK(WeaponDefOf(WeaponId::Katana).magSize == 0);
    CHECK(!WeaponDefOf(WeaponId::Katana).hitscan);
    CHECK(WeaponDefOf(WeaponId::Katana).range < 3.0f);
    CHECK(WeaponDefOf(WeaponId::Katana).damage == 55);
    CHECK(WeaponDefOf(WeaponId::Rpg).magSize == 1);
    CHECK(kRocketSpeed > 30.0f);
    CHECK(kRocketSplashRadius > 4.0f);
    CHECK(kRocketMaxDamage >= 100.0f);
    CHECK(kRpgRocketsOnPickup == 3);
    CHECK_NEAR(kRpgPickupPos.x, 0.0f, 1e-6f);
    CHECK_NEAR(kRpgPickupPos.y, 1.5f, 1e-6f);
    CHECK_NEAR(kRpgPickupPos.z, 0.0f, 1e-6f);
}

static void TestBotVision() {
    const float halfRad = 65.0f * 3.14159265f / 180.0f;
    const float prox = 5.5f;
    Vec3 bot{0, 0, 0};
    float yaw = 0.0f; // facing -Z
    CHECK(InFieldOfView(bot, yaw, {0, 0, -10}, halfRad, prox));       // straight ahead
    CHECK(!InFieldOfView(bot, yaw, {0, 0, 10}, halfRad, prox));       // directly behind
    CHECK(InFieldOfView(bot, yaw, {5, 0, -8.66f}, halfRad, prox));    // ~30 deg off-axis
    CHECK(!InFieldOfView(bot, yaw, {9.85f, 0, -1.74f}, halfRad, prox)); // ~80 deg: blind spot
    CHECK(InFieldOfView(bot, yaw, {0.5f, 0, 1.0f}, halfRad, prox));   // point-blank behind: sensed
    CHECK(!InFieldOfView(bot, yaw, {0, 0, 5.6f}, halfRad, prox));     // just beyond proximity, behind
    // Facing sideways (yaw = +90 deg => facing +X).
    CHECK(InFieldOfView(bot, 3.14159265f * 0.5f, {10, 0, 0}, halfRad, prox));
    CHECK(!InFieldOfView(bot, 3.14159265f * 0.5f, {-10, 0, 0}, halfRad, prox));
    CHECK_NEAR(CosHalfFov(180.0f), 0.0f, 1e-6f);
    CHECK_NEAR(CosHalfFov(0.0f), 1.0f, 1e-6f);
}

// Snap-down: walking down a 0.5 m step must keep `grounded` true every
// frame (no ground-friction/air-control flicker while descending).
static void TestSnapDown() {
    GameMap lm;
    lm.halfSize = 64.0f;
    MapBox step;
    step.bounds.min = {-2, 0, -2};
    step.bounds.max = {2, 0.5f, 2};
    step.kind = BoxKind::Platform;
    step.r = step.g = step.b = 100;
    lm.boxes.push_back(step);
    lm.spawns.push_back({0, 0, 0});

    PlayerBody b;
    b.pos = {-1.5f, 0.5f, 0}; // standing on the step
    b.grounded = true;
    MoveInput in;
    in.wishDir = {-1, 0, 0}; // walk off the step onto the ground
    bool flickered = false;
    bool leftStep = false;
    for (int i = 0; i < 120; i++) {
        StepBody(b, in, 1.0f / 60.0f, lm);
        if (b.pos.x < -2.0f) leftStep = true;
        if (leftStep && !b.grounded) flickered = true;
    }
    CHECK(leftStep);
    CHECK(!flickered); // grounded never dropped while descending the step
    CHECK_NEAR(b.pos.y, 0.0f, 0.001f);
}

static void TestNoclip() {
    GameMap map = BuildErangelMap();
    // Noclip flies through the perimeter wall and vertically.
    {
        PlayerBody b;
        b.pos = {0, 0, -505};
        b.noclip = true;
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 1.0f, map);
        CHECK(b.pos.z < -514.0f); // through the north seawall (inner face z=-511)
        CHECK(!b.grounded);
        in.wishDir = {0, 0, 0};
        in.jump = true;
        StepSeconds(b, in, 0.7f, map);
        CHECK(b.pos.y > 3.0f);
        in.jump = false;
        in.crouch = true;
        StepSeconds(b, in, 0.7f, map);
        CHECK(b.pos.y < 2.0f);
    }
    // Contrast: without noclip the same move is stopped by the wall.
    {
        PlayerBody b;
        b.pos = {0, 0, -505};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 1.0f, map);
        CHECK(b.pos.z > -511.3f);
    }
}

int main() {
    TestMath();
    TestArenaMap();
    TestMap();
    TestPhysics();
    TestSnapDown();
    TestNoclip();
    TestBhop();
    TestWeapons();
    TestBotVision();
    TestProtocol();
    TestAudio();
    TestSettings();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) std::printf("ALL CORE TESTS PASSED\n");
    return g_failures == 0 ? 0 : 1;
}
