// core_tests.cpp -- headless tests for the simulation core.
// These link only src/core/* + settings (no raylib / GPU / Steam), so they
// run anywhere:  cmake --build build --target core_tests && ctest --test-dir build
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "../src/core/audio_synth.h"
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

static void TestMap() {
    GameMap map = BuildBlockyardMap();
    CHECK(map.boxes.size() >= 35);
    CHECK(map.spawns.size() == 8);
    for (const Vec3 &s : map.spawns) {
        CHECK(std::abs(s.x) < map.halfSize && std::abs(s.z) < map.halfSize);
        CHECK(!BodyCollides(map, s, kPlayerHeight));
    }

    // Straight down hits the ground plane at y=0 (open ground, away from the platform).
    RayHit ground = RaycastMap(map, {20, 5, -24}, {0, -1, 0}, 100.0f);
    CHECK(ground.hit);
    CHECK(ground.boxIndex == -1);
    CHECK_NEAR(ground.t, 5.0f, 1e-4f);

    // Northward ray from centre hits the perimeter wall (inner face z=-31.25).
    RayHit wall = RaycastMap(map, {0, 2, 0}, {0, 0, -1}, 200.0f);
    CHECK(wall.hit);
    CHECK(wall.boxIndex >= 0);
    CHECK_NEAR(wall.point.z, -31.25f, 0.05f);

    // Upward ray from the middle hits nothing.
    RayHit sky = RaycastMap(map, {0, 2, 0}, {0, 1, 0}, 50.0f);
    CHECK(!sky.hit);

    // PickSpawn prefers the point farthest from enemies.
    int idx = PickSpawn(map, {{0, 0, -27}});
    CHECK(idx != 0);
    CHECK(PickSpawn(map, {}) == 0);
}

static void TestPhysics() {
    GameMap map = BuildBlockyardMap();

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
        b.pos = {0, 0, -29.0f};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 2.0f, map);
        CHECK(b.pos.z > -31.25f + kPlayerHalf - 0.05f);
        CHECK(b.pos.z < -29.5f);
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
    CHECK(BodyCollides(map, {0, 0, -32.0f}, kPlayerHeight));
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
    s.showMinimap = false;
    CHECK(s.Save(path));
    Settings loaded;
    CHECK(loaded.Load(path));
    CHECK_NEAR(loaded.mouseSens, 1.7f, 0.01f);
    CHECK_NEAR(loaded.volume, 0.42f, 0.01f);
    CHECK(loaded.playerName == "tester");
    CHECK(loaded.bots == 4);
    CHECK(!loaded.showMinimap);
    std::remove(path);

    // Out-of-range values are clamped on load.
    {
        std::ofstream out("core_test_bad.cfg");
        out << "volume=9\nbots=99\nmouse_sens=-5\n";
    }
    Settings clamped;
    CHECK(clamped.Load("core_test_bad.cfg"));
    CHECK(clamped.volume <= 1.0f && clamped.mouseSens >= 0.1f && clamped.bots <= 5);
    std::remove("core_test_bad.cfg");
}

int main() {
    TestMath();
    TestMap();
    TestPhysics();
    TestProtocol();
    TestAudio();
    TestSettings();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) std::printf("ALL CORE TESTS PASSED\n");
    return g_failures == 0 ? 0 : 1;
}
