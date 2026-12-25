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
#include "../src/core/fbx_model.h"
#include "../src/core/bot_skill.h"
#include "../src/core/vehicles.h"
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
    CHECK(MapNameOf(MapId::City) == std::string("CITY"));
    CHECK(MapIdFromName("CITY") == MapId::City);
    CHECK(MapIdFromName("whatever") == MapId::Arena);
    CHECK(MapIdFromName("ERANGEL") == MapId::City); // legacy pre-1.4 name
    CHECK_NEAR(BuildMap(MapId::Arena).halfSize, 32.0f, 0.001f);
    CHECK_NEAR(BuildMap(MapId::City).halfSize, 2048.0f, 0.001f);
}

static void TestMap() {
    GameMap map = BuildCityMap();
    CHECK(map.boxes.size() >= 2000);
    CHECK(map.spawns.size() == 48);         // 16 central + 4 per satellite island
    CHECK(map.vehicles.size() >= 20);       // parked vehicles on land
    CHECK_NEAR(map.halfSize, 2048.0f, 0.001f); // 4km ocean world
    CHECK_NEAR(map.seaFloorY, -4.0f, 0.001f);
    CHECK(!map.boxGrid.empty());            // spatial index built for physics
    for (const Vec3 &s : map.spawns) {
        CHECK(std::abs(s.x) < map.halfSize && std::abs(s.z) < map.halfSize);
        CHECK(!BodyCollides(map, s, kPlayerHeight));
    }

    // Straight down hits the central plateau top (a Terrain box at y=0).
    RayHit ground = RaycastMap(map, {20, 5, -24}, {0, -1, 0}, 100.0f);
    CHECK(ground.hit);
    CHECK(ground.boxIndex >= 0);
    CHECK_NEAR(ground.point.y, 0.0f, 0.01f);
    CHECK_NEAR(ground.t, 5.0f, 1e-3f);

    // Straight down over the ocean hits the sea-floor plane (boxIndex -1).
    RayHit sea = RaycastMap(map, {300, 3, 900}, {0, -1, 0}, 100.0f);
    CHECK(sea.hit);
    CHECK(sea.boxIndex == -1);
    CHECK_NEAR(sea.point.y, -4.0f, 0.01f);

    // Northward ray crosses islands/bridges and hits the boundary seawall.
    RayHit wall = RaycastMap(map, {0, 2, -1900}, {0, 0, -1}, 300.0f);
    CHECK(wall.hit);
    CHECK(wall.boxIndex >= 0);
    CHECK_NEAR(wall.point.z, -2047.0f, 0.05f);

    // Upward ray from the middle hits nothing.
    RayHit sky = RaycastMap(map, {0, 2, 0}, {0, 1, 0}, 50.0f);
    CHECK(!sky.hit);

    // PickSpawn prefers the point farthest from enemies.
    int idx = PickSpawn(map, {map.spawns[0]});
    CHECK(idx != 0);
    CHECK(PickSpawn(map, {}) == 0);
}

static void TestPhysics() {
    GameMap map = BuildCityMap();

    // Dodge-roll: sprinting + dodge bursts horizontal speed; walking,
    // crouching and cooldown re-presses do nothing.
    {
        PlayerBody b;
        b.pos = {20, 0, -24};
        b.grounded = true;
        MoveInput in;
        in.wishDir = {0, 0, -1};
        in.speedMul = kSprintMul;
        in.dodge = true;
        StepBody(b, in, 1.0f / 60.0f, map);
        CHECK(b.dodgeT > 0.0f);
        float hs = std::sqrt(b.vel.x * b.vel.x + b.vel.z * b.vel.z);
        CHECK(hs > 9.0f);
        CHECK_NEAR(b.dodgeDir.z, -1.0f, 1e-4f);
        in.dodge = false;
        StepSeconds(b, in, 0.5f, map); // burst (0.38 s) over, cooldown still running
        CHECK(b.dodgeT <= 0.0f);
        in.dodge = true;
        StepBody(b, in, 1.0f / 60.0f, map);
        CHECK(b.dodgeT <= 0.0f); // still cooling down
        // Walking cannot dodge.
        PlayerBody w;
        w.pos = {20, 0, -24};
        w.grounded = true;
        MoveInput wi;
        wi.wishDir = {0, 0, -1};
        wi.dodge = true;
        StepBody(w, wi, 1.0f / 60.0f, map);
        CHECK(w.dodgeT == 0.0f);
        // Crouching cannot dodge.
        PlayerBody cr;
        cr.pos = {20, 0, -24};
        cr.grounded = true;
        MoveInput ci;
        ci.wishDir = {0, 0, -1};
        ci.speedMul = kSprintMul;
        ci.crouch = true;
        ci.dodge = true;
        StepBody(cr, ci, 1.0f / 60.0f, map);
        CHECK(cr.dodgeT == 0.0f);
    }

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

    // Walking north off the central plateau crosses onto the bridge deck.
    {
        PlayerBody b;
        b.pos = {0, 0, -500.0f};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 2.0f, map);
        CHECK(b.pos.z < -505.0f);   // past the plateau edge, on the bridge
        CHECK(b.grounded);
    }
    // The boundary seawall blocks movement (even while swimming).
    {
        PlayerBody b;
        b.pos = {0, 0, -2040.0f};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 2.0f, map);
        CHECK(b.pos.z > -2046.8f);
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
    CHECK(BodyCollides(map, {0, 0, -2048.0f}, kPlayerHeight));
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
        CHECK(m.flags == 0); // legacy default: no headshot flag
        DamageMsg mf;
        CHECK(ParseDamage(MakeDamage(2, 5, 55, 45, 9, 1), mf));
        CHECK((mf.flags & 1) != 0); // headshot flag survives the wire
        CHECK(m.victimId == 2 && m.attackerId == 5 && m.damage == 55 && m.victimHealth == 45);
        DeathMsg d;
        CHECK(ParseDeath(MakeDeath(2, 5, 3, 7), d));
        CHECK(d.victimDeaths == 3 && d.killerKills == 7);
        CHECK(d.weapon == 255); // legacy packet without the trailing byte
        DeathMsg dw;
        CHECK(ParseDeath(MakeDeath(2, 5, 3, 7, 3), dw));
        CHECK(dw.weapon == 3); // sniper killing blow (killfeed icon)
        ArmorMsg am;
        CHECK(ParseArmorSync(MakeArmorSync(7, 100), am));
        CHECK(am.id == 7 && am.armor == 100);
        ArmorPickupMsg ap;
        CHECK(ParseArmorPickup(MakeArmorPickup(0, 2, {5, 1.5f, -3}), ap));
        CHECK(ap.action == 0 && ap.id == 2);
        CHECK_NEAR(ap.pos.y, 1.5f, 1e-5f);
        CHECK(ParseArmorPickup(MakeArmorPickup(1, 2, {5, 1.5f, -3}), ap));
        CHECK(ap.action == 1);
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
    // Grenade / pickup / weapon-sync round-trips.
    {
        GrenadeFireMsg gf;
        CHECK(ParseGrenadeFire(MakeGrenadeFire(5, 99), gf));
        CHECK(gf.ownerId == 5 && gf.seq == 99);
        GrenadeStateMsg gs;
        CHECK(ParseGrenadeState(MakeGrenadeState(5, 99, {1, 2, 3}, {0, 8, -14}, true), gs));
        CHECK(gs.alive && gs.ownerId == 5);
        CHECK_NEAR(gs.pos.y, 2.0f, 1e-5f);
        CHECK_NEAR(gs.vel.y, 8.0f, 1e-5f);
        CHECK_NEAR(gs.vel.z, -14.0f, 1e-5f);
        ExplosionMsg ex;
        CHECK(ParseExplosion(MakeExplosion({-4, 1, 7}), ex));
        CHECK_NEAR(ex.pos.x, -4.0f, 1e-5f);
        PickupSyncMsg ps;
        CHECK(ParsePickupSync(MakePickupSync(true), ps));
        CHECK(ps.available);
        WeaponSyncMsg ws;
        CHECK(ParseWeaponSync(MakeWeaponSync(8, 3, 2), ws));
        CHECK(ws.playerId == 8 && ws.weapon == 3 && ws.specialAmmo == 2);
        CHECK(!ParseGrenadeState(MakeExplosion({0, 0, 0}), gs));
        HealthPickupMsg hp;
        CHECK(ParseHealthPickup(MakeHealthPickup(0, 42, {3, 1.5f, -2}), hp));
        CHECK(hp.action == 0 && hp.id == 42);
        CHECK_NEAR(hp.pos.y, 1.5f, 1e-5f);
        CHECK(ParseHealthPickup(MakeHealthPickup(1, 42, {0, 0, 0}), hp));
        CHECK(hp.action == 1 && hp.id == 42);
        CHECK(!ParseHealthPickup(MakeExplosion({0, 0, 0}), hp));
        CHECK(kProtocolVersion == 5);
        CHECK(kMaxBots == 100000);
        {   // Input / vehicle packets round-trip (protocol v4).
            auto inp = MakeInput(77, 1.25f, -0.5f, 0.3f, -0.9f, kInJump | kInSprint, -40, 100, -25);
            NetInputMsg ni;
            CHECK(ParseInput(inp, ni));
            CHECK(ni.seq == 77);
            CHECK_NEAR(ni.yaw, 1.25f, 1e-6f);
            CHECK_NEAR(ni.wishZ, -0.9f, 1e-6f);
            CHECK(ni.buttons == (kInJump | kInSprint));
            CHECK(ni.lean == -40 && ni.vehThr == 100 && ni.vehSteer == -25);
            auto vs = MakeVehicleSync(3, {10, 1, -20}, 0.75f, 12.5f, 42);
            VehicleSyncMsg vm;
            CHECK(ParseVehicleSync(vs, vm));
            CHECK(vm.id == 3 && vm.driverId == 42);
            CHECK_NEAR(vm.speed, 12.5f, 1e-6f);
            CHECK_NEAR(vm.pos.z, -20.0f, 1e-6f);
            auto va = MakeVehicleAction(1, 9);
            VehicleActionMsg vam;
            CHECK(ParseVehicleAction(va, vam));
            CHECK(vam.action == 1 && vam.vehicleId == 9);
            // PlayerState ackSeq round-trip.
            auto ps = MakePlayerState(5, {1, 2, 3}, {0, 0, 0}, 0.1f, 0.2f, kStateAlive, 99);
            PlayerStateMsg pm;
            CHECK(ParsePlayerState(ps, pm));
            CHECK(pm.ackSeq == 99);
        }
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
    PcmSfx headshotSfx = GenerateHeadshot();
    CHECK(PeakAbs(headshotSfx) > 0.5f && headshotSfx.Duration() > 0.08f &&
          headshotSfx.Duration() < 0.25f);
    PcmSfx dodgeSfx = GenerateDodgeWhoosh();
    CHECK(PeakAbs(dodgeSfx) > 0.4f && dodgeSfx.Duration() > 0.2f && dodgeSfx.Duration() < 0.45f);
    CHECK(RmsLevel(dodgeSfx) > 0.02);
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
    PcmSfx sniperShot = GenerateSniperShot();
    CHECK(PeakAbs(sniperShot) > 0.6f && sniperShot.Duration() > 0.5f);
    PcmSfx grenadeThrow = GenerateGrenadeThrow();
    CHECK(PeakAbs(grenadeThrow) > 0.4f && grenadeThrow.Duration() > 0.15f &&
          grenadeThrow.Duration() < 0.45f);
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
    s.botSkill = 3;
    s.showMinimap = false;
    s.realisticGraphics = true;
    s.lightShafts = false;
    s.vsync = false;
    s.jumpKey = 44;    // ',' rebound
    s.interactKey = 75; // 'K'
    s.viewmodelM4 = "assets/models/viewmodels/m4.fbx";
    s.viewmodelSniper = "C:/packs/sniper.fbx";
    s.viewmodelKnife = "assets/models/knife.fbx";
    s.viewmodelGrenade = "assets/models/throwable_grenade.fbx";
    s.vmOffX[0] = 0.25f;    // M4 offset x
    s.vmOffY[0] = -0.1f;    // M4 offset y
    s.vmYaw[0] = 90.0f;     // M4 yaw
    s.vmPitch[0] = -12.5f;  // M4 pitch
    s.vmScale[3] = 1.5f;    // sniper scale (per-weapon tune)
    s.vmRoll[2] = 33.0f;    // knife roll
    CHECK(s.Save(path));
    Settings loaded;
    CHECK(loaded.Load(path));
    CHECK_NEAR(loaded.mouseSens, 1.7f, 0.01f);
    CHECK_NEAR(loaded.volume, 0.42f, 0.01f);
    CHECK(loaded.playerName == "tester");
    CHECK(loaded.bots == 4);
    CHECK(loaded.mapId == 1);
    CHECK(Settings().mapId == 0); // arena is the default map
    CHECK(loaded.botSkill == 3);
    CHECK(Settings().botSkill == 1); // Average by default
    CHECK(!loaded.showMinimap);
    CHECK(loaded.realisticGraphics);
    CHECK(!Settings().realisticGraphics); // off by default
    CHECK(!loaded.lightShafts);
    CHECK(!loaded.vsync && Settings().vsync); // off saved; on by default
    CHECK(Settings().lightShafts); // on by default
    CHECK(loaded.jumpKey == 44 && loaded.interactKey == 75);
    CHECK(Settings().jumpKey == 32); // SPACE by default
    CHECK(loaded.viewmodelM4 == "assets/models/viewmodels/m4.fbx");
    CHECK(loaded.viewmodelSniper == "C:/packs/sniper.fbx");
    CHECK(loaded.viewmodelKnife == "assets/models/knife.fbx");
    CHECK(loaded.viewmodelGrenade == "assets/models/throwable_grenade.fbx");
    CHECK(loaded.viewmodelPistol.empty()); // unset paths stay empty (= auto-discover)
    CHECK_NEAR(loaded.vmOffX[0], 0.25f, 1e-4f);
    CHECK_NEAR(loaded.vmOffY[0], -0.1f, 1e-4f);
    CHECK_NEAR(loaded.vmYaw[0], 90.0f, 1e-4f);
    CHECK_NEAR(loaded.vmPitch[0], -12.5f, 1e-4f);
    CHECK_NEAR(loaded.vmScale[3], 1.5f, 1e-4f);
    CHECK_NEAR(loaded.vmRoll[2], 33.0f, 1e-4f);
    CHECK_NEAR(loaded.vmScale[0], 1.0f, 1e-4f); // untouched weapons keep defaults
    CHECK(Settings().vmScale[0] == 1.0f && Settings().viewmodelM4.empty());
    CHECK(s.vmAnim[0][0].empty() && s.vmAnim[4][11].empty()); // no overrides by default
    {
        Settings a;
        a.vmAnim[0][0] = "WeaponIdle";
        a.vmAnim[0][1] = "Fire Rifle";
        a.vmAnim[2][7] = "Knife Attack";
        a.vmAnim[4][8] = "Throw Grenade";
        a.vmAnim[1][9] = "Pistol Walk";
        CHECK(a.Save(path));
        Settings b;
        CHECK(b.Load(path));
        CHECK(b.vmAnim[0][0] == "WeaponIdle");
        CHECK(b.vmAnim[0][1] == "Fire Rifle");
        CHECK(b.vmAnim[2][7] == "Knife Attack");
        CHECK(b.vmAnim[4][8] == "Throw Grenade");
        CHECK(b.vmAnim[1][9] == "Pistol Walk");
        CHECK(b.vmAnim[0][2].empty() && b.vmAnim[3][11].empty());
    }
    {
        std::ofstream out("core_test_vmanim.cfg");
        out << "vm_offset_x=0.55\n"
               "vm_anim_m4_idle=Custom Idle\n"
               "vm_anim_knife_melee=Knife Stab\n"
               "vm_sniper_roll=-9\n";
        out.close();
    }
    {
        Settings b;
        CHECK(b.Load("core_test_vmanim.cfg"));
        CHECK_NEAR(b.vmOffX[0], 0.55f, 1e-4f); // legacy + vm_anim keys coexist
        CHECK(b.vmAnim[0][0] == "Custom Idle");
        CHECK(b.vmAnim[2][7] == "Knife Stab");
        CHECK(b.vmRoll[3] == -9.0f);
        CHECK(b.vmAnim[0][1].empty());
        std::remove("core_test_vmanim.cfg");
    }
    std::remove(path);

    // Out-of-range values are clamped on load.
    {
        std::ofstream out("core_test_bad.cfg");
        out << "volume=9\nbots=9999999\nmouse_sens=-5\nmap=99\nkey_jump=99999\n"
               "vm_scale=99\nvm_offset_x=55\nvm_yaw=9999\n";
    }
    Settings clamped;
    CHECK(clamped.Load("core_test_bad.cfg"));
    CHECK(clamped.volume <= 1.0f && clamped.mouseSens >= 0.1f && clamped.bots == 100000);
    CHECK(clamped.mapId == 1); // out-of-range map clamped to City
    CHECK(clamped.jumpKey == 1024); // key codes clamped
    CHECK(clamped.vmScale[0] == 10.0f && clamped.vmOffX[0] == 2.0f && clamped.vmYaw[0] == 360.0f);
    CHECK(clamped.vmScale[4] == 10.0f); // legacy global keys clamp for every weapon
    std::remove("core_test_bad.cfg");

    // Legacy global vm keys apply to every weapon; per-weapon keys override.
    {
        std::ofstream out("core_test_vm.cfg");
        out << "vm_offset_x=0.5\nvm_m4_x=0.9\nvm_sniper_scale=2.5\n";
    }
    Settings legacy;
    CHECK(legacy.Load("core_test_vm.cfg"));
    CHECK_NEAR(legacy.vmOffX[0], 0.9f, 1e-4f);  // m4 overridden
    CHECK_NEAR(legacy.vmOffX[3], 0.5f, 1e-4f);  // sniper from global
    CHECK_NEAR(legacy.vmOffX[4], 0.5f, 1e-4f);  // grenade from global
    CHECK_NEAR(legacy.vmScale[3], 2.5f, 1e-4f);
    CHECK_NEAR(legacy.vmScale[0], 1.0f, 1e-4f);
    std::remove("core_test_vm.cfg");
}

#ifndef BLOCKYARD_FBX_FIXTURES
    #define BLOCKYARD_FBX_FIXTURES "tests/fixtures"
#endif

static bool AllFinite(const std::vector<float> &v) {
    for (float f : v)
        if (!std::isfinite(f)) return false;
    return true;
}

static void TestFbxModels() {
    // -- matrix helpers ---------------------------------------------------
    {
        FbxMat4 id = FbxMat4::Identity();
        float qi[4] = {0, 0, 0, 1};
        FbxMat4 trs = FbxMat4FromTRS({1, 2, 3}, qi, {2, 2, 2});
        Vec3 p = FbxMat4TransformPoint(trs, {1, 0, 0});
        CHECK_NEAR(p.x, 3.0f, 1e-5f);
        CHECK_NEAR(p.y, 2.0f, 1e-5f);
        CHECK_NEAR(p.z, 3.0f, 1e-5f);
        FbxMat4 prod = FbxMat4Mul(id, trs);
        Vec3 p2 = FbxMat4TransformPoint(prod, {1, 0, 0});
        CHECK_NEAR(p2.x, p.x, 1e-6f);
        CHECK_NEAR(p2.y, p.y, 1e-6f);
        // 90 degrees about +Y maps +X to -Z.
        float half = std::sin(0.78539816f);
        float qy[4] = {0, half, 0, std::cos(0.78539816f)};
        Vec3 r = FbxMat4TransformPoint(FbxMat4FromTRS({0, 0, 0}, qy, {1, 1, 1}), {1, 0, 0});
        CHECK_NEAR(r.x, 0.0f, 1e-5f);
        CHECK_NEAR(r.z, -1.0f, 1e-5f);
    }

    // -- animation name classification -------------------------------------
    CHECK(ClassifyFbxAnim("Idle") == FbxAnimKind::Idle);
    CHECK(ClassifyFbxAnim("Rifle_Fire") == FbxAnimKind::Shoot);
    CHECK(ClassifyFbxAnim("pistol_shoot") == FbxAnimKind::Shoot);
    CHECK(ClassifyFbxAnim("reload_anim") == FbxAnimKind::Reload);
    CHECK(ClassifyFbxAnim("idle_reload") == FbxAnimKind::Reload); // reload wins over idle
    CHECK(ClassifyFbxAnim("Equip") == FbxAnimKind::Equip);
    CHECK(ClassifyFbxAnim("draw_weapon") == FbxAnimKind::Equip);
    CHECK(ClassifyFbxAnim("katana_slash") == FbxAnimKind::Swing);
    CHECK(ClassifyFbxAnim("Inspect") == FbxAnimKind::Inspect);
    CHECK(ClassifyFbxAnim("Aim Down Sight Fire") == FbxAnimKind::AdsShoot);
    CHECK(ClassifyFbxAnim("AR_Shoot_ADS") == FbxAnimKind::AdsShoot);
    CHECK(ClassifyFbxAnim("Aim Down Sight") == FbxAnimKind::Ads);
    CHECK(ClassifyFbxAnim("ads_idle") == FbxAnimKind::Ads);
    CHECK(ClassifyFbxAnim("Fire") == FbxAnimKind::Shoot);
    CHECK(ClassifyFbxAnim("Holster Weapon") == FbxAnimKind::Holster);
    CHECK(ClassifyFbxAnim("Draw Weapon") == FbxAnimKind::Equip);
    CHECK(ClassifyFbxAnim("Melee attack") == FbxAnimKind::Swing);
    CHECK(ClassifyFbxAnim("Throw Grenade") == FbxAnimKind::Throw);
    CHECK(ClassifyFbxAnim("grenade_throw") == FbxAnimKind::Throw);
    CHECK(ClassifyFbxAnim("Walk") == FbxAnimKind::Walk);
    CHECK(ClassifyFbxAnim("Run") == FbxAnimKind::Run);
    CHECK(ClassifyFbxAnim("Jump") == FbxAnimKind::Jump);
    // Knife pack stacks are prefixed with the weapon name: "Knife Idle"
    // must be Idle, not Swing (the v1.9 knife-idle bug).
    CHECK(ClassifyFbxAnim("Knife Idle") == FbxAnimKind::Idle);
    CHECK(ClassifyFbxAnim("knife_idle") == FbxAnimKind::Idle);
    CHECK(ClassifyFbxAnim("Knife Walk") == FbxAnimKind::Walk);
    CHECK(ClassifyFbxAnim("knife_attack") == FbxAnimKind::Swing);
    CHECK(ClassifyFbxAnim("Knife") == FbxAnimKind::Swing);
    CHECK(ClassifyFbxAnim("Take 001") == FbxAnimKind::None);
    CHECK(ClassifyFbxAnim("Wiggle") == FbxAnimKind::None);

    {
        FbxModel one, two;
        one.animations.push_back(FbxAnimation{"Knife Idle", 0.0, 1.0, 30.0f, 30, {}});
        one.animations.push_back(FbxAnimation{"Knife Walk", 0.0, 1.0, 30.0f, 30, {}});
        one.animations.push_back(FbxAnimation{"Knife Walk Fast", 0.0, 1.0, 30.0f, 30, {}});
        CHECK(FbxFindAnimationByName(one, "Knife Idle") == 0);
        CHECK(FbxFindAnimationByName(one, "KNIFE IDLE") == 0);
        CHECK(FbxFindAnimationByName(one, "idle") == 0);          // unique substring
        CHECK(FbxFindAnimationByName(one, "walk") == -1);          // ambiguous
        CHECK(FbxFindAnimationByName(one, "nope") == -1);
        CHECK(FbxFindAnimationByName(one, "") == -1);
        two.animations.push_back(FbxAnimation{"Walk", 0.0, 1.0, 30.0f, 30, {}});
        CHECK(FbxFindAnimation(one, FbxAnimKind::Idle) == 0);
        CHECK(FbxFindAnimation(one, FbxAnimKind::Walk) == 1);
    }

    std::string fixDir = BLOCKYARD_FBX_FIXTURES;

    // -- missing file is a clean error -------------------------------------
    {
        FbxModel bad = LoadFbxModel(fixDir + "/definitely_missing_12345.fbx");
        CHECK(!bad.ok);
        CHECK(!bad.error.empty());
    }

    // -- static textured cube ----------------------------------------------
    {
        FbxModel cube = LoadFbxModel(fixDir + "/cube_texture.fbx");
        CHECK(cube.ok);
        if (cube.ok) {
            CHECK(!cube.parts.empty());
            CHECK(cube.TriangleCount() == 12);
            CHECK(cube.boundsMax.x > cube.boundsMin.x);
            CHECK(cube.boundsMax.y > cube.boundsMin.y);
            CHECK(cube.boundsMax.z > cube.boundsMin.z);
            CHECK(!cube.Skinned());
            CHECK(cube.animations.size() >= 1); // "Take 001" node animation
            CHECK(cube.nodeCount >= 2);
            const FbxPart &part = cube.parts[0];
            CHECK(!part.vertices.empty());
            CHECK(part.indices.size() == part.vertices.size() || part.indices.size() == 36);
            // Phong diffuse grey from the fixture material.
            CHECK_NEAR(part.diffuse[0], 0.588f, 0.02f);
            CHECK_NEAR(part.diffuse[1], 0.588f, 0.02f);
            // The fixture's diffuse texture connection is disabled in-file.
            CHECK(part.texturePath.empty());
            CHECK(part.textureData.empty());
            // Bind-pose skinning of a static part: finite, right count.
            std::vector<FbxMat4> world;
            FbxEvaluateNodes(cube, -1, 0.0, world);
            CHECK(static_cast<int>(world.size()) == cube.nodeCount);
            std::vector<float> pos, nrm;
            FbxSkinPart(cube, part, world, pos, nrm);
            CHECK(pos.size() == part.vertices.size() * 3);
            CHECK(nrm.size() == part.vertices.size() * 3);
            CHECK(AllFinite(pos));
            CHECK(AllFinite(nrm));
            // Evaluating the node animation also stays finite.
            FbxEvaluateNodes(cube, 0, cube.animations[0].timeEnd, world);
            FbxSkinPart(cube, part, world, pos, nrm);
            CHECK(AllFinite(pos));
        }
    }

    // -- skinned mesh with named animations ---------------------------------
    {
        FbxModel skin = LoadFbxModel(fixDir + "/sausage_skinned_anim.fbx");
        CHECK(skin.ok);
        if (skin.ok) {
            CHECK(skin.Skinned());
            CHECK(skin.skinDeformers.size() == 1);
            CHECK(skin.skinDeformers[0].clusters.size() >= 3);
            CHECK(skin.TriangleCount() == 576);
            CHECK(skin.animations.size() >= 3); // Base / Spin / Wiggle
            CHECK(FbxFindAnimation(skin, FbxAnimKind::Idle) == -1); // none named idle
            int spin = -1, wiggle = -1;
            for (size_t i = 0; i < skin.animations.size(); i++) {
                if (skin.animations[i].name.find("Spin") != std::string::npos) spin = static_cast<int>(i);
                if (skin.animations[i].name.find("Wiggle") != std::string::npos) wiggle = static_cast<int>(i);
            }
            CHECK(spin >= 0);
            CHECK(wiggle >= 0);

            const FbxPart &part = skin.parts[0];
            CHECK(part.skinDeformer == 0);
            // Skin weights are normalized on the first vertices.
            float wsum = 0.0f;
            if (!part.vertices.empty())
                for (float w : part.vertices[0].boneWeight) wsum += w;
            CHECK_NEAR(wsum, 1.0f, 0.01f);

            std::vector<FbxMat4> world;
            std::vector<float> bindPos, bindNrm, animPos, animNrm;
            FbxEvaluateNodes(skin, -1, 0.0, world);
            FbxSkinPart(skin, part, world, bindPos, bindNrm);
            CHECK(AllFinite(bindPos));
            CHECK(AllFinite(bindNrm));

            // The Spin stack must actually move skinned vertices.
            const FbxAnimation &spinAnim = skin.animations[static_cast<size_t>(spin)];
            CHECK(spinAnim.timeEnd > spinAnim.timeBegin);
            CHECK(spinAnim.numFrames >= 2);
            FbxEvaluateNodes(skin, spin, spinAnim.timeEnd, world);
            FbxSkinPart(skin, part, world, animPos, animNrm);
            CHECK(AllFinite(animPos));
            float maxMove = 0.0f;
            for (size_t i = 0; i + 2 < bindPos.size(); i += 3) {
                float dx = animPos[i] - bindPos[i];
                float dy = animPos[i + 1] - bindPos[i + 1];
                float dz = animPos[i + 2] - bindPos[i + 2];
                maxMove = std::max(maxMove, std::sqrt(dx * dx + dy * dy + dz * dz));
            }
            CHECK(maxMove > 0.001f);

            // Mid-Wiggle also evaluates finitely (interpolated between frames).
            const FbxAnimation &wig = skin.animations[static_cast<size_t>(wiggle)];
            FbxEvaluateNodes(skin, wiggle, (wig.timeBegin + wig.timeEnd) * 0.5, world);
            FbxSkinPart(skin, part, world, animPos, animNrm);
            CHECK(AllFinite(animPos));
            CHECK(AllFinite(animNrm));
        }
    }
}

static void TestBhop() {
    GameMap map = BuildCityMap();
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
    CHECK(WeaponDefOf(WeaponId::Knife).magSize == 0);
    CHECK(!WeaponDefOf(WeaponId::Knife).hitscan);
    CHECK(WeaponDefOf(WeaponId::Knife).range < 3.0f);
    CHECK(WeaponDefOf(WeaponId::Knife).damage == 55);
    CHECK(WeaponDefOf(WeaponId::Sniper).magSize == 5);
    CHECK(WeaponDefOf(WeaponId::Sniper).hitscan);
    CHECK(WeaponDefOf(WeaponId::Sniper).damage >= 90);        // one-shot body kill range
    CHECK(WeaponDefOf(WeaponId::Sniper).headshotDamage >= 200);
    CHECK(WeaponDefOf(WeaponId::Sniper).range >= 400.0f);
    CHECK(WeaponDefOf(WeaponId::Sniper).adsFov < 40.0f);      // tight scope zoom
    CHECK(!WeaponDefOf(WeaponId::Grenade).hitscan);
    CHECK(WeaponDefOf(WeaponId::Grenade).magSize == 0);
    CHECK(kGrenadeThrowSpeed > 12.0f);
    CHECK(kGrenadeSplashRadius > 4.0f);
    CHECK(kGrenadeMaxDamage >= 90.0f);
    CHECK(kGrenadeFuseSeconds > 1.0f && kGrenadeFuseSeconds < 5.0f);
    CHECK(kGrenadesOnSpawn == 3);
    CHECK_NEAR(kSniperPickupPos.x, 0.0f, 1e-6f); // centre of the map
    CHECK_NEAR(kSniperPickupPos.y, 1.5f, 1e-6f);
    CHECK_NEAR(kSniperPickupPos.z, 0.0f, 1e-6f);
    CHECK(kSniperPickupRespawnSeconds >= 10.0f);
    CHECK(kHealthPackHeal == 50);
    CHECK(kHealthPackLifetimeSeconds == 30.0); // kits despawn after 30 s
    CHECK(kArmorMax == 100 && kArmorAbsorbFrac > 0.0f && kArmorAbsorbFrac < 1.0f);
    CHECK(kArmorPickupCount >= 1 && kArmorPickupRespawnSeconds >= 5.0);
    CHECK(WeaponDefOf(WeaponId::Sniper).baseSpread <= 0.0004f); // easier sniping
    CHECK(WeaponDefOf(WeaponId::Sniper).adsSpreadScale < 0.2f);
    CHECK(kMaxHealthPacks > 0);
}

static void TestRecoilAndSkills() {
    const WeaponDef &m4 = WeaponDefOf(WeaponId::M4);
    CHECK(m4.recoilPitch > 0.0f);
    CHECK(m4.bloomPerShot > 0.0f && m4.bloomMax > m4.bloomPerShot);
    RecoilImpulse first = RecoilForShot(m4, 0, 0.0f);
    CHECK_NEAR(first.pitch, m4.recoilPitch, 1e-6f);
    CHECK_NEAR(first.yaw, m4.recoilPattern[0], 1e-6f);
    RecoilImpulse later = RecoilForShot(m4, 12, 0.0f);
    CHECK(later.pitch > 0.0f && later.pitch < first.pitch); // pattern settles
    CHECK_NEAR(later.yaw, m4.recoilPattern[6] * 0.75f, 1e-6f);
    RecoilImpulse jittery = RecoilForShot(m4, 3, 1.0f);
    CHECK_NEAR(jittery.yaw - RecoilForShot(m4, 3, 0.0f).yaw, m4.recoilYawRand, 1e-6f);
    CHECK(WeaponDefOf(WeaponId::Knife).recoilPitch == 0.0f);
    CHECK(WeaponDefOf(WeaponId::Sniper).recoilPitch > WeaponDefOf(WeaponId::M4).recoilPitch);

    // Skill presets get strictly harder.
    CHECK(BotSkillPresetOf(0).aimErrMul > BotSkillPresetOf(1).aimErrMul);
    CHECK(BotSkillPresetOf(1).aimErrMul > BotSkillPresetOf(2).aimErrMul);
    CHECK(BotSkillPresetOf(2).aimErrMul > BotSkillPresetOf(3).aimErrMul);
    CHECK(BotSkillPresetOf(0).reactionMul > BotSkillPresetOf(3).reactionMul);
    CHECK(BotSkillPresetOf(3).burstShots > BotSkillPresetOf(0).burstShots);
    CHECK_NEAR(BotSkillPresetOf(99).aimErrMul, BotSkillPresetOf(3).aimErrMul, 1e-6f); // clamped
    CHECK(std::string(BotSkillPresetOf(1).name) == "Average");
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

// Swimming: ocean maps (seaFloorY < water level) support buoyancy, diving
// and climbing out onto shores; land maps are unaffected.
static void TestSwimming() {
    GameMap lm;
    lm.halfSize = 64.0f;
    lm.seaFloorY = -4.0f;
    MapBox shore;
    shore.bounds.min = {-30, -2, -5};
    shore.bounds.max = {0, 0, 5}; // land plateau, top y=0, west side
    shore.kind = BoxKind::Terrain;
    shore.r = shore.g = shore.b = 100;
    lm.boxes.push_back(shore);
    lm.spawns.push_back({5, 0, 0});

    CHECK_NEAR(GroundTopAt(lm, -1, 0, kPlayerHalf, 0.0f), 0.0f, 0.001f);
    CHECK_NEAR(GroundTopAt(lm, 5, 0, kPlayerHalf, 0.0f), -4.0f, 0.001f);

    PlayerBody b;
    b.pos = {5, -0.2f, 0}; // just above the water over the ocean
    b.vel = {0, 0, 0};
    MoveInput idle;
    for (int i = 0; i < 120; i++) StepBody(b, idle, 1.0f / 60.0f, lm);
    CHECK(b.swimming);
    CHECK(b.pos.y < kWaterLevel);       // submerged
    CHECK(b.pos.y > -3.9f);             // buoyant: not sunk to the seabed

    MoveInput up;
    up.jump = true;
    for (int i = 0; i < 180; i++) StepBody(b, up, 1.0f / 60.0f, lm);
    CHECK(b.swimming);
    CHECK(b.pos.y > kWaterLevel - 1.45f); // risen to treading height

    MoveInput dive;
    dive.crouch = true;
    for (int i = 0; i < 120; i++) StepBody(b, dive, 1.0f / 60.0f, lm);
    CHECK(b.pos.y < -2.0f); // crouch dives deep

    // Swim west onto the shore plateau: climb out and stand on land.
    MoveInput west;
    west.wishDir = {-1, 0, 0};
    west.jump = true;
    for (int i = 0; i < 300 && (b.swimming || !b.grounded); i++)
        StepBody(b, west, 1.0f / 60.0f, lm);
    CHECK(!b.swimming);
    CHECK(b.grounded);
    CHECK_NEAR(b.pos.y, 0.0f, 0.01f);
    CHECK(b.pos.x < 0.4f);
}

static void TestVehicles() {
    GameMap arena = BuildArenaMap();
    Vehicle v;
    v.id = 0;
    v.pos = {24, 0, 28}; // perimeter lane (verified clear), facing -Z
    v.yaw = 0.0f;
    VehicleInput full; full.throttle = 1.0f;
    for (int i = 0; i < 120; i++) StepVehicle(v, full, 1.0f / 60.0f, arena);
    CHECK(v.speed > 8.0f);          // accelerates
    CHECK(v.pos.z < 10.0f);         // moved north
    // Keeps driving until the perimeter wall stops it (no tunnelling).
    for (int i = 0; i < 600; i++) StepVehicle(v, full, 1.0f / 60.0f, arena);
    CHECK(v.pos.z > -31.5f);
    // Steering turns the vehicle.
    Vehicle v2;
    v2.pos = {24, 0, 28};
    v2.speed = 10.0f;
    VehicleInput steer; steer.throttle = 1.0f; steer.steer = 1.0f;
    for (int i = 0; i < 60; i++) StepVehicle(v2, steer, 1.0f / 60.0f, arena);
    CHECK(v2.yaw > 0.3f);
    // Water edge blocks a car on the ocean map.
    GameMap city = BuildCityMap();
    Vehicle boat = Vehicle{};
    boat.pos = {0, 0, -500};
    boat.yaw = 0.0f; // north, toward the bridge gap... central edge at -512
    boat.speed = 12.0f;
    VehicleInput cruise; cruise.throttle = 1.0f;
    for (int i = 0; i < 600; i++) StepVehicle(boat, cruise, 1.0f / 60.0f, city);
    // The bridge at x=0 is driveable: the car crosses the channel on its deck
    // (it must never sink into the water).
    CHECK(boat.pos.y > -1.0f);
}

static void TestNoclip() {
    GameMap map = BuildCityMap();
    // Noclip flies through the perimeter wall and vertically.
    {
        PlayerBody b;
        b.pos = {0, 0, -2040};
        b.noclip = true;
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 1.0f, map);
        CHECK(b.pos.z < -2050.0f); // through the north seawall (inner face z=-2047)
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
        b.pos = {0, 0, -2040};
        MoveInput in;
        in.wishDir = {0, 0, -1};
        StepSeconds(b, in, 1.0f, map);
        CHECK(b.pos.z > -2046.8f);
    }
}

int main() {
    TestMath();
    TestArenaMap();
    TestMap();
    TestPhysics();
    TestSnapDown();
    TestSwimming();
    TestVehicles();
    TestNoclip();
    TestBhop();
    TestWeapons();
    TestRecoilAndSkills();
    TestBotVision();
    TestProtocol();
    TestAudio();
    TestSettings();
    TestFbxModels();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) std::printf("ALL CORE TESTS PASSED\n");
    return g_failures == 0 ? 0 : 1;
}
