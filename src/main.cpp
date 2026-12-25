// main.cpp -- BLOCKYARD 3D: a small raylib first-person shooter.
//  * 3D arena with cover blocks (core/map + player_physics)
//  * Procedurally generated gunshot etc. (core/audio_synth + assets/sfx/*.wav)
//  * raygui menus + custom HUD (ui/ui.cpp)
//  * Multiplayer: Steamworks (NetworkingSockets P2P + matchmaking lobbies)
//    with an automatic LAN-UDP fallback when Steam is unavailable.
// Host is authoritative for damage/death/respawn; shooting prediction is local.
#if defined(_WIN32) && !defined(NOMINMAX)
    #define NOMINMAX // must precede any windows.h/windef.h pull-in (winsock chain)
#endif
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <deque>
#include <fstream>
#include <map>
#include <unordered_map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "raylib.h"
#include "raymath.h"
#include "rlgl.h"

#include "core/audio_synth.h"
#include "core/map.h"
#include "core/math3d.h"
#include "core/bot_skill.h"
#include "core/vehicles.h"
#include "core/bot_vision.h"
#include "core/player_physics.h"
#include "core/fbx_model.h"
#include "core/protocol.h"
#include "core/weapons.h"
#include "fbx_bridge.h" // FBX viewmodel weapons (ufbx) - raylib bridge
#include "net/transport.h"
#include "net/transport_factory.h"
#include "settings.h"
#include "ui/ui.h"

using namespace rc;

namespace {

// ---- Tunables ------------------------------------------------------------------
constexpr float kRespawnDelay = 3.0f;
// Bot vision cone: 130-degree field of view + point-blank proximity sense.
constexpr float kBotHalfFovRad = 1.13446f; // 65 degrees
constexpr float kBotProximitySense = 5.5f;
constexpr float kStateSendInterval = 0.05f; // 20 Hz
constexpr float kPredStep = 1.0f / 60.0f;      // fixed timestep for predicted movement
constexpr float kLookSens = 0.0022f;

const std::array<Color, 8> kPalette = {{
    {214, 90, 80, 255},  // red
    {80, 140, 220, 255}, // blue
    {96, 180, 100, 255}, // green
    {230, 180, 70, 255}, // amber
    {170, 110, 210, 255},// purple
    {90, 200, 195, 255}, // teal
    {230, 130, 170, 255},// pink
    {150, 160, 170, 255},// grey
}};
Color ColorForId(uint32_t id) { return kPalette[id % kPalette.size()]; }

Vector3 ToRay(const Vec3 &v) { return {v.x, v.y, v.z}; }
Vec3 ToRc(const Vector3 &v) { return {v.x, v.y, v.z}; }

void DrawTitleCenteredHud(const char *text, float cx, float y, int size, Color color) {
    int tw = MeasureText(text, size);
    DrawText(text, static_cast<int>(cx - tw * 0.5f), static_cast<int>(y), size, color);
}

std::string SanitiseName(std::string name, const std::string &fallback) {
    name.erase(std::remove_if(name.begin(), name.end(),
                              [](unsigned char c) { return c < 32 || c == 127; }),
               name.end());
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.size() > 24) name.resize(24);
    if (name.empty()) name = fallback;
    return name;
}

// Project a world point to screen space with our own camera basis
// (avoids depending on version-specific projection helpers).
bool ProjectPoint(const Vec3 &world, const Vec3 &camPos, const Vec3 &right, const Vec3 &upTrue,
                  const Vec3 &fwd, float fovYRad, float screenW, float screenH, Vector2 &out) {
    Vec3 d = world - camPos;
    float cz = Dot(d, fwd);
    if (cz < 0.15f) return false;
    float cx = Dot(d, right);
    float cy = Dot(d, upTrue);
    float f = 1.0f / std::tan(fovYRad * 0.5f);
    float aspect = screenW / screenH;
    float ndcX = (cx * f / aspect) / cz;
    float ndcY = (cy * f) / cz;
    out.x = (ndcX * 0.5f + 0.5f) * screenW;
    out.y = (0.5f - ndcY * 0.5f) * screenH;
    return true;
}

// Oriented box via rlgl: local +Z is "forward" for yaw/pitch (see math3d).
void DrawBoxOriented(const Vec3 &center, float yaw, float pitch, const Vec3 &size, Color color) {
    rlPushMatrix();
    rlTranslatef(center.x, center.y, center.z);
    rlRotatef(-yaw * kRad2Deg, 0.0f, 1.0f, 0.0f);
    rlRotatef(pitch * kRad2Deg, 1.0f, 0.0f, 0.0f);
    DrawCube({0, 0, 0}, size.x, size.y, size.z, color);
    rlPopMatrix();
}

// Depth-only render texture used as the shadow map (adapted from the raylib
// shaders_shadowmap example: an FBO with a depth texture attachment).
RenderTexture2D LoadShadowmapRT(int width, int height) {
    RenderTexture2D target{};
    target.id = rlLoadFramebuffer();
    target.texture.width = width;
    target.texture.height = height;
    if (target.id > 0) {
        rlEnableFramebuffer(target.id);
        target.depth.id = rlLoadTextureDepth(width, height, false);
        target.depth.width = width;
        target.depth.height = height;
        target.depth.format = 19; // DEPTH_COMPONENT_24BIT
        target.depth.mipmaps = 1;
        rlFramebufferAttach(target.id, target.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
        if (!rlFramebufferComplete(target.id)) {
            rlUnloadFramebuffer(target.id);
            return RenderTexture2D{};
        }
        rlDisableFramebuffer();
    }
    return target;
}

void UnloadShadowmapRT(RenderTexture2D target) {
    if (target.id > 0) rlUnloadFramebuffer(target.id);
}

// ---- Realistic graphics assets (procedural, generated at startup) -------------
// Grayscale detail maps: the renderer tints them with each surface's base
// colour, so one texture per surface family covers the whole arena.
struct RealisticAssets {
    bool ready = false;
    Texture2D concreteTex{};
    Texture2D wallTex{};
    Texture2D crateTex{};
    Texture2D asphaltTex{};
    Texture2D vignette{};
    Model concreteModel{}; // 2x2x2 textured cubes, scaled per box at draw time
    Model wallModel{};
    Model crateModel{};
    Model groundModel{};
};

float DetailHash01(int x, int y, uint32_t seed) {
    uint32_t h = seed ^ (static_cast<uint32_t>(x) * 374761393u) ^
                 (static_cast<uint32_t>(y) * 668265263u);
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h >> 8) & 0xffu) / 255.0f;
}

// kind: 0 concrete, 1 block wall, 2 wood crate, 3 asphalt
Texture2D MakeDetailTexture(int kind, uint32_t seed) {
    const int S = 256;
    Image img = GenImageColor(S, S, WHITE);
    for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
            float n = DetailHash01(x, y, seed);
            float mid = DetailHash01(x / 5, y / 5, seed * 3u + 1u);
            float coarse = DetailHash01(x / 31, y / 31, seed * 7u + 2u);
            float shade = 0.80f + 0.09f * n + 0.07f * mid + 0.06f * (coarse - 0.5f);
            if (kind == 1) { // concrete blocks: per-block value shift
                int row = y / 32;
                int col = (x + ((row & 1) * 32)) / 64;
                shade *= 0.90f + 0.15f * DetailHash01(col, row, seed + 99u);
            } else if (kind == 2) { // wood planks with grain streaks
                int plank = y / 36;
                shade *= 0.86f + 0.20f * DetailHash01(plank, 7, seed + 5u);
                shade += 0.025f * std::sin(static_cast<float>(y) * 1.35f + n * 5.0f);
            } else if (kind == 3) { // asphalt: broad tar patches
                shade *= 0.84f + 0.22f * coarse;
                shade += 0.03f * std::sin(static_cast<float>(x + y) * 0.11f);
            } else { // poured concrete
                shade *= 0.92f + 0.12f * mid;
            }
            shade = ClampF(shade, 0.25f, 1.0f);
            uint8_t v = static_cast<uint8_t>(shade * 255.0f);
            ImageDrawPixel(&img, x, y, Color{v, v, v, 255});
        }
    }
    const Color seam{88, 88, 88, 255};
    if (kind == 1) { // block courses
        for (int y = 0; y < S; y += 32) {
            ImageDrawLine(&img, 0, y, S - 1, y, seam);
            int off = ((y / 32) & 1) * 32;
            for (int vx = off; vx < S; vx += 64) ImageDrawLine(&img, vx, y, vx, y + 31, seam);
        }
    } else if (kind == 2) { // plank gaps, battens and nails
        for (int y = 0; y < S; y += 36) ImageDrawLine(&img, 0, y, S - 1, y, seam);
        ImageDrawRectangleRec(&img, {6, 0, 14, S}, Color{150, 150, 150, 255});
        ImageDrawRectangleRec(&img, {236, 0, 14, S}, Color{150, 150, 150, 255});
        for (int y = 16; y < S; y += 36) {
            ImageDrawRectangleRec(&img, {11, static_cast<float>(y), 4, 4}, seam);
            ImageDrawRectangleRec(&img, {241, static_cast<float>(y), 4, 4}, seam);
        }
    } else { // slab seams (tile edges + mid cross) and cracks
        ImageDrawLine(&img, 0, 0, S - 1, 0, seam);
        ImageDrawLine(&img, 0, 0, 0, S - 1, seam);
        const Color soft{150, 150, 150, 255};
        ImageDrawLine(&img, 128, 0, 128, S - 1, soft);
        ImageDrawLine(&img, 0, 128, S - 1, 128, soft);
        std::mt19937 crng(seed);
        for (int c = 0; c < 5; c++) {
            int px = static_cast<int>(crng() % S);
            int py = static_cast<int>(crng() % S);
            for (int s = 0; s < 24; s++) {
                int nx = px + static_cast<int>(crng() % 17) - 8;
                int ny = py + static_cast<int>(crng() % 17) - 8;
                ImageDrawLine(&img, px, py, nx, ny, seam);
                px = nx;
                py = ny;
            }
        }
    }
    Texture2D tex = LoadTextureFromImage(img);
    UnloadImage(img);
    if (tex.id != 0) {
        GenTextureMipmaps(&tex);
        SetTextureFilter(tex, TEXTURE_FILTER_ANISOTROPIC_16X);
        SetTextureWrap(tex, TEXTURE_WRAP_REPEAT);
    }
    return tex;
}

Model MakeTexturedCubeModel(Texture2D tex, float uvRepeat) {
    Mesh mesh = GenMeshCube(2.0f, 2.0f, 2.0f);
    if (mesh.texcoords && mesh.vertexCount > 0) {
        for (int i = 0; i < mesh.vertexCount * 2; i++) mesh.texcoords[i] *= uvRepeat;
    }
    if (mesh.vertexCount > 0) { // white vertex colours so the shadow shader tints by material
        mesh.colors = static_cast<unsigned char *>(RL_MALLOC(static_cast<size_t>(mesh.vertexCount) * 4));
        if (mesh.colors) std::memset(mesh.colors, 255, static_cast<size_t>(mesh.vertexCount) * 4);
    }
    UploadMesh(&mesh, false);
    Model model = LoadModelFromMesh(mesh);
    if (model.materialCount > 0) SetMaterialTexture(&model.materials[0], MATERIAL_MAP_DIFFUSE, tex);
    return model;
}

Texture2D MakeVignetteTexture() {
    const int S = 256;
    Image img = GenImageColor(S, S, Color{0, 0, 0, 0});
    for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
            float dx = (static_cast<float>(x) - S * 0.5f) / (S * 0.5f);
            float dy = (static_cast<float>(y) - S * 0.5f) / (S * 0.5f);
            float d = std::sqrt(dx * dx + dy * dy) * 0.7071f; // 0 centre -> 1 corner
            float a = ClampF((d - 0.42f) / 0.58f, 0.0f, 1.0f);
            a = a * a * (3.0f - 2.0f * a);
            ImageDrawPixel(&img, x, y, Color{0, 0, 0, static_cast<uint8_t>(175.0f * a)});
        }
    }
    Texture2D tex = LoadTextureFromImage(img);
    UnloadImage(img);
    if (tex.id != 0) {
        GenTextureMipmaps(&tex);
        SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
    }
    return tex;
}

RealisticAssets LoadRealisticAssets() {
    RealisticAssets g;
    g.concreteTex = MakeDetailTexture(0, 0xC0A5u);
    g.wallTex = MakeDetailTexture(1, 0xB10Cu);
    g.crateTex = MakeDetailTexture(2, 0xC241u);
    g.asphaltTex = MakeDetailTexture(3, 0xA5F1u);
    g.vignette = MakeVignetteTexture();
    g.concreteModel = MakeTexturedCubeModel(g.concreteTex, 2.5f);
    g.wallModel = MakeTexturedCubeModel(g.wallTex, 4.0f);
    g.crateModel = MakeTexturedCubeModel(g.crateTex, 1.0f);
    g.groundModel = MakeTexturedCubeModel(g.asphaltTex, 28.0f);
    g.ready = g.concreteTex.id != 0 && g.wallTex.id != 0 && g.crateTex.id != 0 &&
              g.asphaltTex.id != 0 && g.vignette.id != 0 && g.concreteModel.meshCount > 0 &&
              g.wallModel.meshCount > 0 && g.crateModel.meshCount > 0 && g.groundModel.meshCount > 0;
    return g;
}

void UnloadRealisticAssets(RealisticAssets &g) {
    if (!g.ready) return;
    UnloadModel(g.concreteModel);
    UnloadModel(g.wallModel);
    UnloadModel(g.crateModel);
    UnloadModel(g.groundModel);
    UnloadTexture(g.concreteTex);
    UnloadTexture(g.wallTex);
    UnloadTexture(g.crateTex);
    UnloadTexture(g.asphaltTex);
    UnloadTexture(g.vignette);
    g = RealisticAssets{};
}

// ---- Sound bank ---------------------------------------------------------------
struct SfxBank {
    Sound shoot{};
    Sound m4[3]{};      // M4 shot + bolt-cycle variants (cycled per shot)
    Sound step[2]{};    // footsteps: [0] left [1] right
    Sound hit{};
    Sound kill{};
    Sound reload{};
    Sound empty{};
    Sound spawn{};
    Sound pistol{};
    Sound knife{};
    Sound sniper{};
    Sound grenadeThrow{};
    Sound explosion{};
    Sound pickup{};
    Sound headshot{};
    Sound dodge{};
    bool ready = false;

    void Play(Sound s, float volume, float pitch) {
        if (!ready) return;
        SetSoundVolume(s, std::max(0.0f, std::min(1.0f, volume)));
        SetSoundPitch(s, pitch);
        PlaySound(s);
    }
    void PlayM4(float volume, uint32_t seed) {
        if (!ready) return;
        float pitch = 0.985f + static_cast<float>(rand() % 30) / 1000.0f;
        Play(m4[seed % 3], volume, pitch);
    }
    void PlayShoot(float distance, WeaponId weapon = WeaponId::M4, uint32_t seed = 0) {
        float vol = distance <= 0.01f ? 1.0f : ClampF(9.0f / (9.0f + distance), 0.06f, 1.0f);
        float pitch = 0.95f + static_cast<float>(rand()) / RAND_MAX * 0.1f;
        if (weapon == WeaponId::Pistol) Play(pistol, vol, pitch);
        else if (weapon == WeaponId::Knife) Play(knife, vol * 0.7f, pitch);
        else if (weapon == WeaponId::Sniper) Play(sniper, vol, pitch);
        else if (weapon == WeaponId::M4) PlayM4(vol, seed);
        else Play(shoot, vol, pitch);
    }
    void PlayFootstep(bool leftFoot, float volume, float pitch, float pan) {
        if (!ready) return;
        Sound s = step[leftFoot ? 0 : 1];
        SetSoundVolume(s, std::max(0.0f, std::min(1.0f, volume)));
        SetSoundPitch(s, pitch);
        SetSoundPan(s, std::max(0.0f, std::min(1.0f, pan)));
        PlaySound(s);
    }
};

Sound SoundFromPcm(const PcmSfx &pcm) {
    std::vector<int16_t> data(pcm.samples.size());
    for (size_t i = 0; i < pcm.samples.size(); i++) {
        float s = ClampF(pcm.samples[i], -1.0f, 1.0f);
        data[i] = static_cast<int16_t>(s * 32767.0f);
    }
    Wave wave{};
    wave.frameCount = static_cast<unsigned int>(data.size());
    wave.sampleRate = static_cast<unsigned int>(pcm.sampleRate);
    wave.sampleSize = 16;
    wave.channels = 1;
    wave.data = data.data();
    Sound sound = LoadSoundFromWave(wave);
    return sound;
}

std::string AssetPath(const char *relative) {
    const char *exeDir = GetApplicationDirectory();
    if (exeDir && *exeDir) {
        std::string p = std::string(exeDir) + relative;
        if (FileExists(p.c_str())) return p;
        if (p.size() > 1 && p[p.size() - 1] == '/') {}
    }
    if (FileExists(relative)) return relative;
    return "";
}

SfxBank LoadSfxBank(Settings &settings) {
    SfxBank bank;
    auto loadOrSynth = [&](const char *file, const PcmSfx &synth) -> Sound {
        std::string path = AssetPath(file);
        if (!path.empty()) {
            Sound s = LoadSound(path.c_str());
            return s;
        }
        return SoundFromPcm(synth);
    };
    bank.shoot = loadOrSynth("assets/sfx/shoot.wav", GenerateShot());
    bank.m4[0] = loadOrSynth("assets/sfx/m4_1.wav", GenerateM4Shot(0));
    bank.m4[1] = loadOrSynth("assets/sfx/m4_2.wav", GenerateM4Shot(1));
    bank.m4[2] = loadOrSynth("assets/sfx/m4_3.wav", GenerateM4Shot(2));
    bank.step[0] = loadOrSynth("assets/sfx/step_left.wav", GenerateFootstep(true));
    bank.step[1] = loadOrSynth("assets/sfx/step_right.wav", GenerateFootstep(false));
    bank.hit = loadOrSynth("assets/sfx/hit.wav", GenerateHitTick());
    bank.kill = loadOrSynth("assets/sfx/kill.wav", GenerateKillConfirm());
    bank.reload = loadOrSynth("assets/sfx/reload.wav", GenerateReload());
    bank.empty = loadOrSynth("assets/sfx/empty.wav", GenerateEmptyClick());
    bank.spawn = loadOrSynth("assets/sfx/spawn.wav", GenerateSpawnBlip());
    bank.pistol = loadOrSynth("assets/sfx/pistol.wav", GeneratePistolShot());
    bank.knife = loadOrSynth("assets/sfx/knife.wav", GenerateKatanaSwing());
    bank.sniper = loadOrSynth("assets/sfx/sniper.wav", GenerateSniperShot());
    bank.grenadeThrow = loadOrSynth("assets/sfx/throw.wav", GenerateGrenadeThrow());
    bank.explosion = loadOrSynth("assets/sfx/explosion.wav", GenerateExplosionBoom());
    bank.pickup = loadOrSynth("assets/sfx/pickup.wav", GeneratePickupChime());
    bank.headshot = loadOrSynth("assets/sfx/headshot.wav", GenerateHeadshot());
    bank.dodge = loadOrSynth("assets/sfx/dodge.wav", GenerateDodgeWhoosh());
    bank.ready = IsAudioDeviceReady();
    (void)settings;
    return bank;
}

// ---- Entities / FX --------------------------------------------------------------
struct PlayerEnt {
    uint32_t id = 0;
    std::string name = "Player";
    uint64_t peer = 0; // transport peer key (host side)
    bool isBot = false;
    PlayerBody body;   // authoritative/target state
    Vec3 renderPos;    // smoothed render position (remote players)
    float renderYaw = 0.0f;
    float walkPhase = 0.0f;
    uint32_t health = 100;
    uint32_t armor = 0; // vest points (absorbs damage before health)
    uint32_t kills = 0;
    uint32_t deaths = 0;
    bool alive = true;
    double lastSeen = 0.0;
    int pingMs = -1;
    double respawnAt = -1.0;
    float hitFlash = 0.0f;
    float muzzle = 0.0f;
    bool posKnown = false; // true after first PlayerState (snap, don't glide)
    WeaponId weapon = WeaponId::M4;
    int grenades = kGrenadesOnSpawn; // authoritative grenade count (host)
    double grenadeGateUntil = 0.0; // host rate-limit for grenade throws
    bool god = false;              // console cheat: host ignores damage to this ent
    float leanVal = 0.0f;          // rendered lean (-1..1), smoothed (remote players)
    float crouchAmt = 0.0f;        // smoothed crouch (0..1) for the generated character pose
    float dodgeT = 0.0f;           // remaining dodge-roll time (remote pose)
    int8_t netLean = 0;            // last lean received from network/host sim
    // Footstep audio (per-ent stride accumulator, driven by rendered movement)
    Vec3 stepAnchor{};
    float stepAccum = 0.0f;
    bool stepInit = false;
    bool stepLeft = true;
};

struct BotBrain {
    uint32_t id = 0;
    uint32_t targetId = 0;   // cached scan target (scans are staggered)
    float aimErrMul = 1.0f, reactionMul = 1.0f, fireMul = 1.0f, burstPauseMul = 1.0f;
    float skillJitter = 1.0f;
    int burstShots = 1, burstLeft = 0;
    bool seesTarget = false; // last scan had line of sight on targetId
    float scanTimer = 0.0f;  // vision scan countdown (staggered per bot)
    float simDt = 0.0f;      // batched physics dt for far-away bots
    Vec3 waypoint;
    float fireTimer = 1.0f;
    float thinkTimer = 0.0f;
    float strafeTimer = 0.0f;
    float strafeDir = 1.0f;
    uint32_t seq = 0;
    Vec3 lastTargetPos;       // last seen enemy position (hunt memory)
    float memoryTimer = 0.0f; // seconds the bot remembers lastTargetPos
    bool awake = false;       // near a real player (else fully asleep: no AI/physics)
    float distToPlayerSq = 1e18f; // nearest real-player distance (activation pass)
};

struct TracerFx {
    Vec3 from, to;
    uint32_t shooter = 0;
    float life = 0.09f;
    float maxLife = 0.09f;
    Color color{255, 220, 120, 255};
};
struct Particle {
    Vec3 pos, vel;
    float life = 0.4f, maxLife = 0.4f;
    Color color{255, 255, 255, 255};
    float size = 0.06f;
};
struct FeedItem {
    std::string text; float age = 0.0f; Color color{255, 255, 255, 255};
    std::string killer, victim; int weapon = -1; // >=0: structured killfeed entry
};
struct ChatItem { std::string from, text; float age = 0.0f; };
struct Toast { std::string text; int kind = 0; float age = 0.0f; float life = 4.0f; };

enum class AppState { Menu, Connecting, InGame, Paused };

struct CliOpts {
    bool offline = false;
    bool host = false;
    std::string connect;
    std::string name;
    int bots = -1;
    int map = -1; // 0 arena, 1 erangel
};

CliOpts ParseCli(int argc, char **argv) {
    CliOpts o;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--offline") o.offline = true;
        else if (a == "--host") o.host = true;
        else if (a == "--connect" && i + 1 < argc) o.connect = argv[++i];
        else if (a == "--name" && i + 1 < argc) o.name = argv[++i];
        else if (a == "--bots" && i + 1 < argc) o.bots = std::atoi(argv[++i]);
        else if (a == "--map" && i + 1 < argc) {
            std::string mv = argv[++i];
            o.map = (mv == "city" || mv == "erangel" || mv == "1") ? 1 : 0;
        }
    }
    return o;
}

} // namespace

int main(int argc, char **argv) {
    CliOpts cli = ParseCli(argc, argv);
    Settings settings;
    settings.Load();
    if (!cli.name.empty()) settings.playerName = cli.name;
    if (cli.bots >= 0) settings.bots = std::clamp(cli.bots, 0, 100000);
    if (cli.map >= 0) settings.mapId = cli.map;

    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_MSAA_4X_HINT);
    if (settings.vsync) SetConfigFlags(FLAG_VSYNC_HINT);
    InitWindow(1280, 720, "BLOCKYARD 3D - raylib Steamworks FPS");
    SetWindowMinSize(800, 500);
    SetExitKey(KEY_NULL); // we handle Esc ourselves
    SetTargetFPS(60);
    UiInitStyles();

    InitAudioDevice();
    SetMasterVolume(settings.volume);
    SfxBank sfx = LoadSfxBank(settings);

    // ---- Directional shadow mapping (custom shader + PCF, example-based) -------
    // If anything fails (old GPU/driver), shadowsReady stays false and the game
    // renders exactly as before (flat colours + blob shadows).
    Vec3 lightDirV = Normalize(Vec3{0.35f, -1.0f, -0.35f});
    Shader shadowShader{};
    RenderTexture2D shadowMapRT{};
    bool shadowsReady = false;
    int shadowMapLoc = -1;
    int lightVPLoc = -1;
    int pcfRadiusLoc = -1;
    int fogColorLoc = -1;
    int fogDensityLoc = -1;
    int fogEnabledLoc = -1;
    {
        static const char *kShadowVs = R"GLSL(#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
in vec3 vertexNormal;
in vec4 vertexColor;
uniform mat4 mvp;
uniform mat4 matModel;
uniform mat4 matNormal;
out vec3 fragPosition;
out vec2 fragTexCoord;
out vec4 fragColor;
out vec3 fragNormal;
void main()
{
    fragPosition = vec3(matModel * vec4(vertexPosition, 1.0));
    fragTexCoord = vertexTexCoord;
    fragColor = vertexColor;
    fragNormal = normalize(vec3(matNormal * vec4(vertexNormal, 1.0)));
    gl_Position = mvp * vec4(vertexPosition, 1.0);
}
)GLSL";
        static const char *kShadowFs = R"GLSL(#version 330
in vec3 fragPosition;
in vec2 fragTexCoord;
in vec4 fragColor;
in vec3 fragNormal;
uniform vec4 colDiffuse;
out vec4 finalColor;
uniform vec3 lightDir;
uniform vec4 lightColor;
uniform vec4 ambient;
uniform vec3 viewPos;
uniform mat4 lightVP;
uniform sampler2D shadowMap;
uniform sampler2D texture0;
uniform sampler2D textureSpec;
uniform int shadowMapResolution;
uniform int pcfRadius;
uniform vec4 fogColor;
uniform float fogDensity;
uniform int fogEnabled;
void main()
{
    vec4 texColor = texture(texture0, fragTexCoord);
    vec3 base = fragColor.rgb * colDiffuse.rgb * texColor.rgb;
    vec3 normal = normalize(fragNormal);
    vec3 l = -lightDir;
    float ndl = max(dot(normal, l), 0.0);
    vec3 viewD = normalize(viewPos - fragPosition);
    vec3 specCol = texture(textureSpec, fragTexCoord).rgb;
    float specPow = pow(max(0.0, dot(viewD, reflect(-l, normal))), 28.0);
    vec3 spec = specCol * (specPow * ndl * 1.5);
    vec3 lit = base * (ambient.rgb + lightColor.rgb * ndl) + spec;
    vec4 lp = lightVP * vec4(fragPosition, 1.0);
    lp.xyz /= lp.w;
    lp.xyz = (lp.xyz + 1.0) / 2.0;
    float bias = max(0.0006 * (1.0 - dot(normal, l)), 0.00006) + 0.00003; // stronger: kills ground shadow-acne flicker
    int sc = 0;
    int samples = 0;
    vec2 texel = vec2(1.0 / float(shadowMapResolution));
    for (int x = -pcfRadius; x <= pcfRadius; x++)
    {
        for (int y = -pcfRadius; y <= pcfRadius; y++)
        {
            float sd = texture(shadowMap, lp.xy + texel * vec2(x, y)).r;
            if (lp.z - bias > sd) sc++;
            samples++;
        }
    }
    float shf = float(sc) / float(max(samples, 1));
    vec3 col = mix(lit, base * ambient.rgb, shf);
    if (fogEnabled != 0)
    {
        float dist = length(fragPosition - viewPos);
        float f = clamp(1.0 - exp(-fogDensity * dist), 0.0, 0.85);
        col = mix(col, fogColor.rgb, f);
    }
    finalColor = vec4(col, fragColor.a * colDiffuse.a * texColor.a);
}
)GLSL";
        shadowShader = LoadShaderFromMemory(kShadowVs, kShadowFs);
        shadowShader.locs[SHADER_LOC_VECTOR_VIEW] = GetShaderLocation(shadowShader, "viewPos");
        // Bind MATERIAL_MAP_SPECULAR textures to the textureSpec sampler.
        shadowShader.locs[SHADER_LOC_MAP_METALNESS] = GetShaderLocation(shadowShader, "textureSpec");
        float ld[3] = {lightDirV.x, lightDirV.y, lightDirV.z};
        float lc[4] = {1.0f, 0.98f, 0.92f, 1.0f};
        float amb[4] = {0.42f, 0.42f, 0.45f, 1.0f};
        int shadowRes = 2048;
        int lightDirLoc = GetShaderLocation(shadowShader, "lightDir");
        int lightColLoc = GetShaderLocation(shadowShader, "lightColor");
        int ambientLoc = GetShaderLocation(shadowShader, "ambient");
        lightVPLoc = GetShaderLocation(shadowShader, "lightVP");
        shadowMapLoc = GetShaderLocation(shadowShader, "shadowMap");
        SetShaderValue(shadowShader, GetShaderLocation(shadowShader, "shadowMapResolution"),
                       &shadowRes, SHADER_UNIFORM_INT);
        pcfRadiusLoc = GetShaderLocation(shadowShader, "pcfRadius");
        fogColorLoc = GetShaderLocation(shadowShader, "fogColor");
        fogDensityLoc = GetShaderLocation(shadowShader, "fogDensity");
        fogEnabledLoc = GetShaderLocation(shadowShader, "fogEnabled");
        // NOTE: on shader failure raylib silently falls back to its default
        // shader, where all custom locations are -1 -- detect it that way.
        bool shaderOk = lightDirLoc >= 0 && lightColLoc >= 0 && ambientLoc >= 0 &&
                        lightVPLoc >= 0 && shadowMapLoc >= 0 && pcfRadiusLoc >= 0 &&
                        fogColorLoc >= 0 && fogDensityLoc >= 0 && fogEnabledLoc >= 0 &&
                        shadowShader.locs[SHADER_LOC_VECTOR_VIEW] >= 0;
        if (shaderOk) {
            SetShaderValue(shadowShader, lightDirLoc, ld, SHADER_UNIFORM_VEC3);
            SetShaderValue(shadowShader, lightColLoc, lc, SHADER_UNIFORM_VEC4);
            SetShaderValue(shadowShader, ambientLoc, amb, SHADER_UNIFORM_VEC4);
            int pcfDefault = 1;
            int fogOff = 0;
            float fogZero = 0.0f;
            float fogCol[4] = {0.70f, 0.80f, 0.89f, 1.0f};
            SetShaderValue(shadowShader, pcfRadiusLoc, &pcfDefault, SHADER_UNIFORM_INT);
            SetShaderValue(shadowShader, fogColorLoc, fogCol, SHADER_UNIFORM_VEC4);
            SetShaderValue(shadowShader, fogDensityLoc, &fogZero, SHADER_UNIFORM_FLOAT);
            SetShaderValue(shadowShader, fogEnabledLoc, &fogOff, SHADER_UNIFORM_INT);
            shadowMapRT = LoadShadowmapRT(2048, 2048);
            shadowsReady = shadowMapRT.id != 0;
        }
        if (!shadowsReady) {
            UnloadShader(shadowShader);
            shadowShader = Shader{};
        }
    }

    // Procedural textures/models for the optional realistic-graphics mode.
    RealisticAssets gfx = LoadRealisticAssets();
    // DrawMesh forces the material's shader, so textured models must carry the
    // shadow shader themselves or they (and everything drawn after them) would
    // lose shadowed lighting. Without shadows they keep the default shader.
    if (shadowsReady) {
        // Flat dim specular for the big textured world models so slot 1
        // (textureSpec) never samples a stale viewmodel map on them.
        Image flatSpecImg = GenImageColor(1, 1, Color{34, 34, 34, 255});
        Texture2D flatSpecTex = LoadTextureFromImage(flatSpecImg);
        UnloadImage(flatSpecImg);
        Model *texModels[4] = {&gfx.concreteModel, &gfx.wallModel, &gfx.crateModel, &gfx.groundModel};
        for (Model *m : texModels) {
            if (m && m->materialCount > 0) {
                m->materials[0].shader = shadowShader;
                m->materials[0].maps[MATERIAL_MAP_SPECULAR].texture = flatSpecTex;
            }
        }
    }

    // ---- FBX first-person viewmodels (ufbx) ----------------------------------
    // Optional per-weapon models replacing the box viewmodels. Loaded from
    // the save.cfg paths when set, otherwise auto-discovered in
    // assets/models/viewmodels/<weapon>.fbx. Index order matches WeaponId.
    const char *vmWeaponNames[5] = {"m4", "pistol", "knife", "sniper", "grenade"};
    const char *vmWeaponLabels[5] = {"M4", "Pistol", "Knife", "Sniper", "Grenade"};
    FbxViewmodel viewmodels[5];
    std::vector<std::pair<std::string, int>> vmStartupLog;
    auto VmSettingsPath = [&](int i) -> std::string {
        switch (i) {
        case 0: return settings.viewmodelM4;
        case 1: return settings.viewmodelPistol;
        case 2: return settings.viewmodelKnife;
        case 3: return settings.viewmodelSniper;
        default: return settings.viewmodelGrenade;
        }
    };
    auto VmSetSettingsPath = [&](int i, const std::string &p) {
        switch (i) {
        case 0: settings.viewmodelM4 = p; break;
        case 1: settings.viewmodelPistol = p; break;
        case 2: settings.viewmodelKnife = p; break;
        case 3: settings.viewmodelSniper = p; break;
        default: settings.viewmodelGrenade = p; break;
        }
    };
    auto VmInfoString = [](const FbxViewmodel &vm) -> std::string {
        return std::to_string(vm.parts.size()) + " parts, " +
               std::to_string(vm.model.TriangleCount()) + " tris, " +
               std::to_string(vm.model.animations.size()) + " anims";
    };
    {
        auto fileExists = [](const std::string &p) {
            std::ifstream in(p, std::ios::binary);
            return in.good();
        };
        for (int i = 0; i < static_cast<int>(WeaponId::Count); i++) {
            std::string cfg = VmSettingsPath(i);
            std::string chosen;
            bool explicitCfg = !cfg.empty();
            if (explicitCfg) {
                chosen = cfg;
            } else {
                const std::string nm = vmWeaponNames[i];
                std::vector<std::string> candidates = {
                    "assets/models/" + nm + ".fbx", "assets/models/" + nm + ".FBX",
                    "assets/models/viewmodels/" + nm + ".fbx",
                    "assets/models/viewmodels/" + nm + ".FBX",
                    "models/" + nm + ".fbx", "models/viewmodels/" + nm + ".fbx",
                    nm + ".fbx"};
                if (i == static_cast<int>(WeaponId::Knife))
                    candidates.insert(candidates.begin() + 2,
                                      "assets/models/viewmodels/katana.fbx"); // legacy name
                if (i == static_cast<int>(WeaponId::Sniper))
                    candidates.insert(candidates.begin() + 2,
                                      "assets/models/viewmodels/rpg.fbx"); // legacy name
                if (i == static_cast<int>(WeaponId::Grenade))
                    candidates.insert(candidates.begin(),
                                      "assets/models/throwable_grenade.fbx"); // pack name
                for (const std::string &cand : candidates)
                    if (fileExists(cand)) { chosen = cand; break; }
            }
            if (chosen.empty()) continue;
            std::string err;
            if (LoadFbxViewmodel(viewmodels[i], chosen, err)) {
                vmStartupLog.push_back({"FBX viewmodel " + std::string(vmWeaponLabels[i]) +
                                            " loaded: " + chosen + " (" +
                                            VmInfoString(viewmodels[i]) + ")",
                                        1});
            } else {
                TraceLog(LOG_WARNING, "FBX viewmodel %s failed (%s): %s", vmWeaponLabels[i],
                         chosen.c_str(), err.c_str());
                if (explicitCfg)
                    vmStartupLog.push_back({"FBX viewmodel " + std::string(vmWeaponLabels[i]) +
                                                " FAILED (" + chosen + "): " + err,
                                            3});
            }
        }
    }

    MapId currentMapId = static_cast<MapId>(settings.mapId);
    GameMap map = BuildMap(currentMapId);
    std::mt19937 rng(static_cast<unsigned>(rand() ^ (static_cast<unsigned>(time(nullptr)))));

    // ---- Transport factory: Steamworks if alive, else LAN fallback ----------
    std::unique_ptr<ITransport> transport;
    bool steamActive = false;
    std::string statusLine;
    {
        bool steamAlive = false;
        auto steam = MakeSteamTransport(steamAlive);
        if (steam) {
            steamActive = true;
            transport = std::move(steam);
            statusLine = "Steam connected as " + transport->PersonaName() + "  (AppID 480 Spacewar)";
        } else {
            transport = MakeLanTransport();
#ifdef RC_USE_STEAM
            statusLine = "Steam unavailable -> LAN fallback (UDP 7777)";
#else
            statusLine = "Steamworks SDK not linked -> LAN fallback (UDP 7777). See README to enable Steam.";
#endif
        }
    }

    std::string displayName;
    if (!settings.playerName.empty()) displayName = SanitiseName(settings.playerName, "Player");
    else if (steamActive) displayName = SanitiseName(transport->PersonaName(), "Player");
    else displayName = "Player" + std::to_string(1000 + (rng() % 9000));

    // ---- Session state ---------------------------------------------------------
    AppState state = AppState::Menu;
    MenuState menu;
    menu.bots = settings.bots;
    {
        std::string defName = displayName + "'s server";
        std::strncpy(menu.serverName, defName.c_str(), sizeof(menu.serverName) - 1);
    }
    bool isHost = false;
    bool offline = false;
    bool welcomeReceived = false;
    uint32_t localId = 0;
    uint32_t nextId = 2;
    double now = 0.0;
    double connectStart = 0.0;
    double lastHostMsgAt = 0.0;

    std::map<uint32_t, PlayerEnt> ents;
    std::map<uint64_t, uint32_t> peerToId;
    std::vector<BotBrain> bots;
    std::vector<uint32_t> activeBotIds;    // awake bots (refreshed by SimulateBots)
    std::vector<BotBrain *> activeBrains; // same bots, brain pointers
    uint32_t nextBotSlot = 0; // monotonic bot-slot allocator (console addbot)
    PlayerBody localBody;
    // ---- Client prediction (remote clients only) ----------------------------
    // Local sim runs at a fixed 60 Hz; every input is remembered so the
    // host's acked state can be rolled back to and replayed (Source-style).
    struct InputRec {
        uint32_t seq = 0;
        MoveInput in;
        float yaw = 0, pitch = 0;
        int8_t lean = 0, vehThr = 0, vehSteer = 0;
        bool vehBrake = false;
    };
    std::deque<InputRec> inputHistory;
    uint32_t inputSeq = 0;
    uint32_t lastAckProcessed = 0;
    double reconcileSnapUntil = -100.0; // suppress big-snap right after (re)spawn
    float predAccum = 0.0f;
    float predHostAccum = 0.0f;
    float leanVal = 0.0f; // local player lean (-1..1), drives peek camera
    struct RemoteInputState {
        uint32_t lastApplied = 0;
        std::map<uint32_t, NetInputMsg> pending;
        NetInputMsg lastInput;
        bool hasLast = false;
        int8_t vehThr = 0, vehSteer = 0;
        bool vehBrake = false;
        bool acceptNextSeq = false; // after respawn: adopt the next input's seq as base
    };
    std::unordered_map<uint32_t, RemoteInputState> remoteInputs;

    // ---- Vehicles (host-authoritative; clients predict the one they drive) --
    std::vector<Vehicle> vehicles;
    int drivingVehicle = -1;   // index into vehicles, -1 = on foot
    double lastVehicleSyncAt = 0.0;
    float vehThrottle = 0.0f, vehSteer = 0.0f; // local driving inputs (this frame)
    bool touchMode = false; // true once touch input is seen (Android on-screen controls)
    bool showFps = false;   // FPS overlay (`showfps` console command)
    float orbitYaw = 0.0f, orbitPitch = 0.0f; // chase-cam orbit while driving
    Vec3 chaseCamPos;       // smoothed third-person camera position
    bool chaseInit = false; // chaseCamPos snapped for current drive
    struct TouchControls {
        int moveId = -1, lookId = -1;
        Vector2 moveOrigin{0, 0}, lookLast{0, 0}, moveVec{0, 0};
        bool fire = false, jump = false, interactQueued = false, reloadQueued = false;
        int prevIds[12] = {};
        int prevCount = 0;
    };
    TouchControls touch;
    bool touchCrouch = false;    // crouch button toggles
#if defined(PLATFORM_ANDROID)
    bool androidAutoStarted = false; // Android boots straight into a bot match
#endif

    auto InitVehiclesFromMap = [&]() {
        vehicles.clear();
        for (size_t i = 0; i < map.vehicles.size(); i++) {
            Vehicle v;
            v.id = static_cast<uint8_t>(i);
            v.pos = map.vehicles[i].pos;
            v.pos.y = GroundTopAt(map, v.pos.x, v.pos.z, kVehicleHalf, v.pos.y);
            v.yaw = map.vehicles[i].yaw;
            v.colorIdx = map.vehicles[i].colorIdx;
            v.renderPos = v.pos;
            v.renderYaw = v.yaw;
            vehicles.push_back(v);
        }
        drivingVehicle = -1;
    };
    auto AckSeqFor = [&](uint32_t id) -> uint32_t {
        auto it = remoteInputs.find(id);
        return it == remoteInputs.end() ? 0 : it->second.lastApplied;
    };
    localBody.pos = map.spawns[0];

    // ---- Weapon inventory (local player) -----------------------------------
    WeaponId localWeapon = WeaponId::M4;
    int weaponAmmo[static_cast<size_t>(WeaponId::Count)] = {30, 12, 0, 5, 0};
    int localGrenades = kGrenadesOnSpawn; // grenades carried (host-authoritative)
    bool hasSniper = false;               // picked up the sniper since last death
    float adsAmount = 0.0f;               // 0 hip .. 1 aiming down sights
    // Viewmodel tuner mode (console `vmtune`): freezes player input, shows a
    // centered preview of the selected weapon's model with sliders/keys.
    bool vmTunerOpen = false;
    WeaponId vmTunerWeapon = WeaponId::M4;
    float tunerOrbitYaw = 0.0f, tunerOrbitPitch = 0.0f, tunerPull = 0.0f;
    float tunerSaveTimer = 0.0f;
    struct TunerWin {
        float x = 0, y = 0, w = 340;
        bool folded = false, dragging = false, inited = false;
        float dragDX = 0, dragDY = 0;
    };
    TunerWin tunerWinPos;   // placement sliders window (draggable, foldable)
    TunerWin tunerAnimWin;  // animation mapping window
    const float kTunerBodyH = 440.0f;
    const float kTunerAnimBodyH = 336.0f;
    float swingTimer = 0.0f;
    double dryToastAt = -100.0;
    float fireCooldown = 0.0f;
    float reloadTimer = 0.0f;
    float reloadDuration = 0.0f; // effective reload length (anim-driven when FBX)
    float drawTimer = 0.0f;      // weapon-draw (equip anim) gate after a switch
    float prevDodgeT = 0.0f;     // local dodge edge detector (whoosh SFX)
    auto CurDef = [&]() -> const WeaponDef & { return WeaponDefOf(localWeapon); };
    auto CurAmmo = [&]() -> int & { return weaponAmmo[static_cast<size_t>(localWeapon)]; };
    auto ResetLocalWeapons = [&]() {
        localWeapon = WeaponId::M4;
        weaponAmmo[static_cast<size_t>(WeaponId::M4)] = WeaponDefOf(WeaponId::M4).magSize;
        weaponAmmo[static_cast<size_t>(WeaponId::Pistol)] = WeaponDefOf(WeaponId::Pistol).magSize;
        weaponAmmo[static_cast<size_t>(WeaponId::Knife)] = 0;
        weaponAmmo[static_cast<size_t>(WeaponId::Sniper)] = WeaponDefOf(WeaponId::Sniper).magSize;
        weaponAmmo[static_cast<size_t>(WeaponId::Grenade)] = 0;
        localGrenades = kGrenadesOnSpawn;
        hasSniper = false;
        adsAmount = 0.0f;
        reloadTimer = 0.0f;
        swingTimer = 0.0f;
    };
    bool emptyClickCool = false;
    uint32_t shotSeq = 0;
    std::map<uint32_t, double> recentOwnShots;

    float recoil = 0.0f;
    float recoilPitchOff = 0.0f, recoilYawOff = 0.0f; // springy camera recoil (rad)
    float bloom = 0.0f;        // current extra spread from sustained fire (rad)
    float gunKick = 0.0f;      // viewmodel kick spring
    int burstShotIdx = 0;
    double lastShotAtTime = -10.0;
    float landDip = 0.0f;      // camera landing dip (m)
    float hintTimer = 14.0f;   // seconds to show the controls hint at match start
    float muzzleTimer = 0.0f;
    // Own-footstep stride state (remote ents carry theirs in PlayerEnt).
    Vec3 localStepAnchor{};
    float localStepAccum = 0.0f;
    bool localStepInit = false;
    bool localStepLeft = true;
    float hitmarkTimer = 0.0f;
    float killmarkTimer = 0.0f;
    float damageFlash = 0.0f;
    float lastDamageAge = 99.0f;
    float lastDamageRelAngle = 0.0f;
    double deathAt = -100.0;
    uint32_t killerOfLocal = 0;

    // ---- Grenade visuals / sniper pickup / toasts ---------------------------------------
    struct GrenadeFx { Vec3 pos, vel; float age = 0.0f; };
    std::map<uint64_t, GrenadeFx> grenadesFx; // visuals (key: ownerId<<32 | seq)
    struct HostGrenade { uint32_t ownerId = 0, seq = 0; Vec3 pos, vel; float age = 0.0f; bool alive = true; };
    std::vector<HostGrenade> hostGrenades; // host-authoritative thrown grenades
    struct HealthPickupItem { uint32_t id = 0; Vec3 pos; double despawnAt = 0.0; };
    struct ArmorPickupItem { uint32_t id = 0; Vec3 pos; bool active = false; double respawnAt = 0.0; };
    std::vector<ArmorPickupItem> armorPickups; // host: random vest spawns
    std::map<uint32_t, Vec3> armorPickupsFx;   // visuals (host-local + clients)
    std::vector<HealthPickupItem> healthPickups; // host-authoritative drops
    uint32_t nextHealthPickupId = 1;
    std::map<uint32_t, Vec3> healthPickupsFx; // visuals (host-local + clients)
    // Dead bodies: topple with splayed limbs (ragdoll-style), sink away
    // after 10 s. Created locally from each death event (host + clients).
    struct Corpse {
        Vec3 pos; float yaw = 0.0f, pitch = 0.0f;
        WeaponId weapon = WeaponId::M4;
        Color team{255, 255, 255, 255};
        double bornAt = 0.0;
        float fallSign = 1.0f;      // rotation sign for the fall
        int fallAxisKind = 0;       // 0 backward, 1 faceplant, 2 right, 3 left
        float fallDur = 0.45f;      // seconds to topple over
        float fallMax = 1.45f;      // final fall angle (rad)
        float slideDist = 0.0f;     // ground slide after landing (m)
        bool dropped = false;       // weapon dropped beside the body
        bool landed = false;        // impact dust already spawned
        float seedA = 0.0f, seedB = 0.0f; // per-corpse limb splay variation
        uint32_t id = 0;
    };
    std::vector<Corpse> corpses;
    bool sniperAvailable = true;
    double sniperRespawnAt = -1.0;
    float shakeAmp = 0.0f;
    std::vector<Toast> toasts;

    // ---- Developer console (backtick key) ---------------------------------------
    struct ConsoleLine { std::string text; int kind = 0; }; // kind: like Toast
    std::vector<ConsoleLine> consoleLog;
    bool consoleOpen = false;
    char consoleBuf[128] = {};
    int consoleLen = 0;
    std::vector<std::string> consoleHistory;
    int consoleHistoryIdx = -1;
    bool godMode = false;       // local mirror of LocalEnt()->god
    bool noTargetCheat = false; // bots ignore the local player (host)
    double offlineChatToastAt = -100.0;

    std::vector<TracerFx> tracers;
    std::vector<Particle> particles;
    std::vector<FeedItem> feed;
    std::vector<ChatItem> chatLog;
    bool chatting = false;
    char chatBuf[96] = {};
    int chatLen = 0;

    double stateTimer = 0.0;
    double helloTimer = 0.0;
    double pingTimer = 0.0;
    double sweepTimer = 0.0;
    double menuTimer = 0.0;
    uint32_t pingTicket = 1;
    double pingSentAt = 0.0;
    float orbitAngle = 0.0f;
    std::vector<DiscoveredServer> serverCache;
    Vec3 pendingSpawnPos;
    uint32_t pendingSpawnId = 0;
    bool wantQuit = false;

    auto EntOf = [&](uint32_t id) -> PlayerEnt * {
        auto it = ents.find(id);
        return it == ents.end() ? nullptr : &it->second;
    };
    auto LocalEnt = [&]() -> PlayerEnt * { return EntOf(localId); };
    // Advertised/admission counts cover real players only; bots are extra.
    auto RealPlayerCount = [&]() -> uint32_t {
        uint32_t n = 0;
        for (auto &kv : ents)
            if (!kv.second.isBot) n++;
        return n;
    };

    // (Re)build the world when the selected map changes, and tell discovery
    // what map we host. Called from menus (live preview) and at game start.
    auto EnsureMap = [&](MapId id) {
        if (id != currentMapId) {
            map = BuildMap(id);
            currentMapId = id;
            InitVehiclesFromMap();
        }
        transport->SetAdvertisedMap(map.name);
    };

    auto ResetSession = [&]() {
        ents.clear();
        peerToId.clear();
        bots.clear();
        tracers.clear();
        particles.clear();
        feed.clear();
        chatLog.clear();
        chatting = false;
        chatLen = 0;
        chatBuf[0] = '\0';
        recentOwnShots.clear();
        shotSeq = 0;
        nextId = 2;
        ResetLocalWeapons();
        fireCooldown = 0.0f;
        grenadesFx.clear();
        hostGrenades.clear();
        healthPickups.clear();
        healthPickupsFx.clear();
        armorPickups.clear();
        armorPickupsFx.clear();
        corpses.clear();
        nextHealthPickupId = 1;
        sniperAvailable = true;
        sniperRespawnAt = -1.0;
        toasts.clear();
        consoleOpen = false;
        consoleLog.clear();
        for (const auto &entry : vmStartupLog) consoleLog.push_back({entry.first, entry.second});
        consoleBuf[0] = '\0';
        consoleLen = 0;
        godMode = false;
        noTargetCheat = false;
        localBody.noclip = false;
        localStepInit = false;
        localStepAccum = 0.0f;
        localStepLeft = true;
        shakeAmp = 0.0f;
        recoil = 0.0f;
        recoilPitchOff = 0.0f;
        recoilYawOff = 0.0f;
        bloom = 0.0f;
        gunKick = 0.0f;
        burstShotIdx = 0;
        lastShotAtTime = -10.0;
        landDip = 0.0f;
        hintTimer = 14.0f;
        muzzleTimer = 0.0f;
        hitmarkTimer = 0.0f;
        killmarkTimer = 0.0f;
        damageFlash = 0.0f;
        lastDamageAge = 99.0f;
        deathAt = -100.0;
        welcomeReceived = false;
        pendingSpawnId = 0;
        nextBotSlot = 0;
        inputHistory.clear();
        inputSeq = 0;
        lastAckProcessed = 0;
        predAccum = 0.0f;
        drivingVehicle = -1;
        chaseInit = false;
        orbitYaw = 0.0f;
        orbitPitch = 0.0f;
        predHostAccum = 0.0f;
        leanVal = 0.0f;
        remoteInputs.clear();
    };

    auto EnemyPositions = [&](uint32_t exceptId) {
        std::vector<Vec3> out;
        const bool manyEnts = ents.size() > 4096;
        for (auto &kv : ents) {
            if (kv.first == exceptId || !kv.second.alive) continue;
            if (manyEnts && kv.second.isBot) continue; // players only at scale
            out.push_back(kv.second.id == localId ? localBody.pos : kv.second.body.pos);
        }
        return out;
    };

    // Safe-spawn probe: free at the centre and at four side offsets (so the
    // player doesn't materialise inside a wall edge), inside the world
    // bounds, standing on the support surface below the spawn point.
    auto SafeSpawnNear = [&](const Vec3 &base, float jitter) -> Vec3 {
        const float lim = std::max(1.0f, map.halfSize - 2.5f);
        std::uniform_real_distribution<float> jit(-jitter, jitter);
        for (int t = 0; t < 10; t++) {
            Vec3 cand{ClampF(base.x + (t == 0 ? 0.0f : jit(rng)), -lim, lim), 0.0f,
                      ClampF(base.z + (t == 0 ? 0.0f : jit(rng)), -lim, lim)};
            cand.y = GroundTopAt(map, cand.x, cand.z, kPlayerHalf, base.y);
            if (BodyCollides(map, cand, kPlayerHeight)) continue;
            if (BodyCollides(map, {cand.x + 0.8f, cand.y, cand.z}, kPlayerHeight)) continue;
            if (BodyCollides(map, {cand.x - 0.8f, cand.y, cand.z}, kPlayerHeight)) continue;
            if (BodyCollides(map, {cand.x, cand.y, cand.z + 0.8f}, kPlayerHeight)) continue;
            if (BodyCollides(map, {cand.x, cand.y, cand.z - 0.8f}, kPlayerHeight)) continue;
            return cand;
        }
        Vec3 safe = base;
        safe.y = GroundTopAt(map, safe.x, safe.z, kPlayerHalf, base.y);
        return safe;
    };

    auto PickSpawnFor = [&](uint32_t selfId) -> Vec3 {
        int idx = PickSpawn(map, EnemyPositions(selfId));
        return SafeSpawnNear(map.spawns[static_cast<size_t>(idx)], 6.0f);
    };

    // Bulk bot spawns: round-robin over spawn points (O(1) per bot, unlike the
    // farthest-from-enemies scan) so creating 100k bots stays fast.
    auto DistributedSpawn = [&](int slot) -> Vec3 {
        if (map.spawns.empty()) return {0, 0, 0};
        const Vec3 &base = map.spawns[static_cast<size_t>(slot) % map.spawns.size()];
        return SafeSpawnNear(base, 8.0f);
    };

    auto SpawnParticles = [&](const Vec3 &point, Color color, int count, float speed, float size) {
        std::uniform_real_distribution<float> dirDist(-1.0f, 1.0f);
        for (int i = 0; i < count; i++) {
            if (particles.size() > 400) break;
            Particle p;
            p.pos = point;
            p.vel = {dirDist(rng), dirDist(rng) * 0.9f + 0.3f, dirDist(rng)};
            p.vel = Normalize(p.vel) * speed * (0.4f + 0.6f * (dirDist(rng) * 0.5f + 0.5f));
            p.life = p.maxLife = 0.25f + 0.3f * static_cast<float>(rng() % 100) / 100.0f;
            p.color = color;
            p.size = size;
            particles.push_back(p);
        }
    };

    auto AddFeedKill = [&](const std::string &killerName, const std::string &victimName,
                           int weapon, Color color) {
        FeedItem f;
        f.killer = killerName;
        f.victim = victimName;
        f.weapon = weapon;
        f.color = color;
        feed.push_back(f);
        if (feed.size() > 6) feed.erase(feed.begin());
    };
    auto AddFeed = [&](const std::string &text, Color color) {
        feed.push_back({text, 0.0f, color});
        if (feed.size() > 6) feed.erase(feed.begin());
    };

    auto AddChat = [&](const std::string &from, const std::string &text) {
        chatLog.push_back({from, text, 0.0f});
        if (chatLog.size() > 32) chatLog.erase(chatLog.begin());
    };

    // Toast notifications: kind 0 info, 1 success, 2 warning, 3 error.
    auto AddToast = [&](const std::string &text, int kind) {
        Toast t;
        t.text = text;
        t.kind = kind;
        t.life = kind == 3 ? 5.0f : 4.0f;
        toasts.push_back(std::move(t));
        if (toasts.size() > 4) toasts.erase(toasts.begin());
    };

    auto AddConsoleLine = [&](const std::string &text, int kind = 0) {
        consoleLog.push_back({text, kind});
        if (consoleLog.size() > 60) consoleLog.erase(consoleLog.begin());
    };
    for (const auto &entry : vmStartupLog) AddConsoleLine(entry.first, entry.second);

    // ---- FBX viewmodel helpers ------------------------------------------------
    struct VmAnimAction { const char *key; const char *label; FbxAnimKind kind; };
    const VmAnimAction kVmAnimActions[12] = {
        {"idle", "Idle", FbxAnimKind::Idle},
        {"shoot", "Shoot / Fire", FbxAnimKind::Shoot},
        {"ads", "Aim Down Sight", FbxAnimKind::Ads},
        {"adsfire", "ADS Fire", FbxAnimKind::AdsShoot},
        {"reload", "Reload", FbxAnimKind::Reload},
        {"equip", "Draw Weapon", FbxAnimKind::Equip},
        {"holster", "Holster", FbxAnimKind::Holster},
        {"melee", "Melee Attack", FbxAnimKind::Swing},
        {"throw", "Throw Grenade", FbxAnimKind::Throw},
        {"walk", "Walk", FbxAnimKind::Walk},
        {"run", "Run", FbxAnimKind::Run},
        {"jump", "Jump", FbxAnimKind::Jump}};
    // Resolve each action slot: user override (by stack name) when set and
    // found, otherwise auto-detect by name classification.
    auto ApplyVmAnimOverrides = [&](WeaponId w) {
        FbxViewmodel &vm = viewmodels[static_cast<size_t>(w)];
        if (!vm.ready) return;
        for (int a = 0; a < 12; a++) {
            const std::string &ov = settings.vmAnim[static_cast<size_t>(w)][a];
            int idx = ov.empty() ? -1 : FbxFindAnimationByName(vm.model, ov);
            if (idx < 0) idx = FbxFindAnimation(vm.model, kVmAnimActions[a].kind);
            vm.player.SetAnim(kVmAnimActions[a].kind, idx);
        }
        vm.player.poseDirty = true;
    };
    for (int i = 0; i < static_cast<int>(WeaponId::Count); i++)
        ApplyVmAnimOverrides(static_cast<WeaponId>(i)); // startup-loaded models

    auto VmLoadFor = [&](WeaponId w, const std::string &path, bool savePath) -> bool {
        const int idx = static_cast<int>(w);
        std::string err;
        if (!LoadFbxViewmodel(viewmodels[idx], path, err)) {
            AddConsoleLine("FBX viewmodel " + std::string(vmWeaponLabels[idx]) + " failed: " + err, 3);
            return false;
        }
        if (savePath) {
            VmSetSettingsPath(idx, path);
            settings.Save();
        }
        ApplyVmAnimOverrides(w);
        if (shadowsReady)
            for (FbxViewmodelPart &part : viewmodels[idx].parts)
                part.material.shader = shadowShader;
        AddConsoleLine("FBX viewmodel " + std::string(vmWeaponLabels[idx]) + " loaded: " + path +
                           " (" + VmInfoString(viewmodels[idx]) + ").",
                       1);
        return true;
    };
    auto VmOnShoot = [&](WeaponId w) {
        FbxViewmodel &vm = viewmodels[static_cast<size_t>(w)];
        if (vm.ready) vm.player.TriggerShoot(vm.model, w == WeaponId::Knife, adsAmount > 0.5f);
    };
    auto VmOnReload = [&]() {
        FbxViewmodel &vm = viewmodels[static_cast<size_t>(localWeapon)];
        if (vm.ready) vm.player.TriggerReload(vm.model);
    };
    auto VmOnEquip = [&](WeaponId w) {
        FbxViewmodel &vm = viewmodels[static_cast<size_t>(w)];
        if (vm.ready) vm.player.TriggerEquip(vm.model);
    };
    // Seconds of the stack currently assigned to an action (0 when the
    // weapon has no FBX model or no such clip). Action pacing (reload,
    // swing, throw, draw, and the minimum shot interval) follows these
    // durations when present, falling back to the weapon table.
    auto VmAnimDuration = [&](WeaponId w, FbxAnimKind kind) -> float {
        const FbxViewmodel &vm = viewmodels[static_cast<size_t>(w)];
        if (!vm.ready) return 0.0f;
        const int idx = vm.player.AnimFor(kind);
        if (idx < 0 || idx >= static_cast<int>(vm.model.animations.size())) return 0.0f;
        const FbxAnimation &a = vm.model.animations[static_cast<size_t>(idx)];
        float d = (a.framerate > 0.0f && a.numFrames > 1)
                      ? (a.numFrames - 1) / a.framerate
                      : static_cast<float>(a.timeEnd - a.timeBegin);
        return d > 0.04f ? d : 0.0f;
    };
    auto ReloadTimeFor = [&](WeaponId w) -> float {
        const float d = VmAnimDuration(w, FbxAnimKind::Reload);
        return d > 0.0f ? ClampF(d, 0.35f, 5.0f) : WeaponDefOf(w).reloadTime;
    };
    auto VmTuneFor = [&](WeaponId w) -> FbxViewmodelTune {
        const size_t i = static_cast<size_t>(w);
        FbxViewmodelTune t;
        t.yawDeg = settings.vmYaw[i];
        t.pitchDeg = settings.vmPitch[i];
        t.rollDeg = settings.vmRoll[i];
        t.scale = settings.vmScale[i];
        return t;
    };
    auto CloseVmTuner = [&]() {
        if (!vmTunerOpen) return;
        vmTunerOpen = false;
        settings.Save();
        if (state == AppState::InGame) DisableCursor();
    };

    auto SetConsoleOpen = [&](bool open) {
        if (consoleOpen == open) return;
        consoleOpen = open;
        if (open) {
            consoleLen = 0;
            consoleBuf[0] = '\0';
            consoleHistoryIdx = static_cast<int>(consoleHistory.size());
            if (state == AppState::InGame) EnableCursor();
        } else if (state == AppState::InGame) {
            DisableCursor();
        }
    };

    auto OpenVmTuner = [&](WeaponId w) {
        vmTunerWeapon = w;
        vmTunerOpen = true;
        tunerOrbitYaw = 0.0f;
        tunerOrbitPitch = 0.0f;
        tunerPull = 0.0f;
        if (!tunerWinPos.inited) {
            tunerWinPos.x = static_cast<float>(GetScreenWidth()) - tunerWinPos.w - 18.0f;
            tunerWinPos.y = 60.0f;
            tunerWinPos.inited = true;
            tunerAnimWin.w = 380.0f;
            tunerAnimWin.x = 16.0f;
            tunerAnimWin.y = 60.0f;
            tunerAnimWin.inited = true;
        }
        SetConsoleOpen(false);
        EnableCursor();
        FbxViewmodel &tvm = viewmodels[static_cast<size_t>(w)];
        if (tvm.ready) tvm.player.TriggerEquip(tvm.model);
    };

    // ---- Footstep audio -------------------------------------------------------
    // Stride accumulator over travelled horizontal distance: returns true once
    // a full stride has been walked since the last step. Airborne movement and
    // teleports/respawns reset it so steps never burst on landing/spawn.
    auto AccumulateFootstep = [&](const Vec3 &prevPos, const Vec3 &pos, bool grounded, Vec3 &anchor,
                                  float &accum, bool &init, float stride) -> bool {
        if (!init) {
            anchor = pos;
            init = true;
            accum = 0.0f;
            return false;
        }
        if (!grounded) {
            anchor = pos;
            accum = 0.0f;
            return false;
        }
        Vec3 seg = pos - prevPos;
        seg.y = 0.0f;
        float segLen = Length(seg);
        Vec3 fromAnchor = pos - anchor;
        fromAnchor.y = 0.0f;
        if (segLen > 2.5f || Length(fromAnchor) > 4.0f) { // teleport / respawn snap
            anchor = pos;
            accum = 0.0f;
            return false;
        }
        accum += segLen;
        anchor = pos;
        if (accum >= stride) {
            accum = std::fmod(accum, stride);
            return true;
        }
        return false;
    };

    // Pitch by the surface under the feet: wood crates brighter, concrete lower.
    auto FootstepPitchFor = [&](const Vec3 &feet, bool leftFoot) -> float {
        float pitch = leftFoot ? 0.96f : 1.02f;
        RayHit under = RaycastMap(map, feet + Vec3{0, 0.3f, 0}, {0, -1, 0}, 0.6f);
        if (under.hit && under.boxIndex >= 0) {
            BoxKind kind = map.boxes[static_cast<size_t>(under.boxIndex)].kind;
            if (kind == BoxKind::Crate) pitch *= 1.10f;
            else if (kind == BoxKind::Concrete || kind == BoxKind::Platform || kind == BoxKind::Wall)
                pitch *= 0.92f;
            else if (kind == BoxKind::Barrier) pitch *= 0.98f;
        }
        return pitch;
    };

    // Bots literally hear a loud (sprinting/standing) local player: nearby bots
    // outside their vision cone investigate the sound position briefly.
    // Crouching is quiet -- that is the stealth tool.
    auto BotsHearLocalFootstep = [&](float hSpeed) {
        if (!isHost || noTargetCheat || localBody.crouch) return;
        float hearRange = hSpeed > 6.5f ? 12.0f : 8.0f;
        for (BotBrain *brainPtr : activeBrains) {
            BotBrain &brain = *brainPtr;
            PlayerEnt *b = EntOf(brain.id);
            if (!b || !b->alive) continue;
            if (Length(b->body.pos - localBody.pos) < hearRange) {
                brain.lastTargetPos = localBody.pos;
                brain.memoryTimer = std::max(brain.memoryTimer, 1.6f);
            }
        }
    };

    auto SwitchWeapon = [&](WeaponId w) {
        if (w == localWeapon) return;
        if (w == WeaponId::Sniper && !hasSniper) return;
        localWeapon = w;
        adsAmount = 0.0f;
        VmOnEquip(w);
        drawTimer = ClampF(VmAnimDuration(w, FbxAnimKind::Equip), 0.0f, 1.2f);
        reloadDuration = 0.0f;
        reloadTimer = 0.0f;
        swingTimer = 0.0f;
        if (isHost) {
            if (PlayerEnt *me = LocalEnt()) {
                me->weapon = w;
                if (!offline)
                    transport->Broadcast(MakeWeaponSync(
                        localId, static_cast<uint8_t>(w),
                        static_cast<uint8_t>(std::min(me->grenades, 255))));
            }
        } else if (!offline) {
            transport->SendToHost(MakeWeaponSync(
                localId, static_cast<uint8_t>(w),
                static_cast<uint8_t>(std::min(localGrenades, 255))));
        }
    };

    // Forward declarations via std::function for mutually recursive host logic.
    struct ShotResult {
        Vec3 endPoint;
        uint32_t victimId = 0;
        bool hitPlayer = false;
        bool headshot = false;
    };
    // Iterate only "relevant" ents: real players + awake bots. Sleeping far
    // bots are beyond every weapon/render/broadcast range (sleep radius
    // 450 m), so scanning them is pure waste at 100k counts. On clients
    // (which never simulate bots) fall back to all streamed ents.
    auto ForEachActiveEnt = [&](auto &&fn) {
        if (bots.empty()) {
            for (auto &kv : ents)
                if (!fn(kv.second)) return;
            return;
        }
        for (auto &kv : ents)
            if (!kv.second.isBot && !fn(kv.second)) return;
        for (uint32_t bid : activeBotIds) {
            PlayerEnt *e = EntOf(bid);
            if (e && !fn(*e)) return;
        }
    };

    std::function<ShotResult(uint32_t, const Vec3 &, const Vec3 &, uint32_t, WeaponId)> hostValidateShot;
    std::function<void(PlayerEnt *, uint32_t, uint32_t, uint32_t, uint8_t, uint8_t)> applyDamageHost;
    std::function<void(uint32_t, const Vec3 &)> hostRespawnEnt;

    auto BroadcastHealthSync = [&](const PlayerEnt &e) {
        if (offline) return;
        transport->Broadcast(MakeHealthSync(e.id, e.name, e.health, e.kills, e.deaths, e.alive));
    };

    hostRespawnEnt = [&](uint32_t id, const Vec3 &pos) {
        PlayerEnt *e = EntOf(id);
        if (!e) return;
        for (Vehicle &v : vehicles)
            if (v.driverId == id) v.driverId = 0;
        e->body.pos = pos;
        e->body.vel = {0, 0, 0};
        e->health = 100;
        e->armor = 0;
        e->alive = true;
        e->respawnAt = -1.0;
        // Death costs you the sniper (it goes back to the centre pickup cycle).
        e->grenades = kGrenadesOnSpawn;
        if (e->weapon == WeaponId::Sniper) e->weapon = WeaponId::M4;
        if (id == localId) {
            localBody.pos = pos;
            localBody.vel = {0, 0, 0};
            ResetLocalWeapons();
            deathAt = -100.0;
            if (IsAudioDeviceReady()) sfx.Play(sfx.spawn, settings.volume, 1.0f);
        }
        if (!offline) {
            transport->Broadcast(MakeRespawn(id, pos, 100, AckSeqFor(id)));
            transport->Broadcast(MakeArmorSync(id, 0));
            if (auto itr = remoteInputs.find(id); itr != remoteInputs.end()) {
                itr->second.pending.clear();
                // Respawn snap-back fix: the client sent no inputs while dead,
                // so the host's expected seq (lastApplied+1) may never arrive
                // (pre-death packets were cleared above). Without this the
                // host would repeat the stale pre-death input forever and
                // drag the respawned player back to the spawn point. Adopt
                // the next arriving input's seq as the new base instead.
                itr->second.hasLast = false;
                itr->second.acceptNextSeq = true;
            }
            BroadcastHealthSync(*e);
            transport->Broadcast(MakeWeaponSync(id, static_cast<uint8_t>(e->weapon), 0));
        }
    };

    auto AddCorpse = [&](const PlayerEnt &e, const Vec3 &pos) {
        if (e.id == localId) return; // the local player is first-person
        Corpse c;
        c.pos = pos;
        c.yaw = e.body.yaw;
        c.pitch = e.body.pitch;
        c.weapon = e.weapon;
        c.team = ColorForId(e.id);
        c.bornAt = now;
        c.id = e.id;
        uint32_t h = e.id * 2654435761u + e.deaths * 40503u +
                     static_cast<uint32_t>(now * 1000.0) % 100000u;
        const uint32_t pick = h % 10u;
        c.fallAxisKind = pick < 5 ? 0 : (pick < 8 ? 1 : (pick == 8 ? 2 : 3));
        c.fallSign = (c.fallAxisKind == 1 || c.fallAxisKind == 3) ? -1.0f : 1.0f;
        c.fallDur = 0.34f + std::fmod(static_cast<float>(h) * 0.000000317f, 1.0f) * 0.32f;
        c.fallMax = 1.32f + std::fmod(static_cast<float>(h) * 0.000000529f, 1.0f) * 0.38f;
        c.slideDist = std::fmod(static_cast<float>(h) * 0.000000711f, 1.0f) * 0.35f;
        c.dropped = (h % 5u) < 2u;
        c.seedA = std::fmod(static_cast<float>(h) * 0.000000618f, 1.0f);
        c.seedB = std::fmod(static_cast<float>(h) * 0.0000007548f, 1.0f);
        corpses.push_back(c);
        if (corpses.size() > 64) corpses.erase(corpses.begin());
    };
    auto BroadcastHealthTaken = [&](uint32_t id) {
        healthPickupsFx.erase(id);
        if (!offline) transport->Broadcast(MakeHealthPickup(1, id, {0, 0, 0}));
    };
    // A health pack drops where a player/bot died (host-authoritative;
    // mirrored into the local FX map so the host sees it too).
    auto SpawnHealthPack = [&](const Vec3 &dropPos) {
        // Kits always rest on the ground surface below the death spot.
        Vec3 pos = dropPos;
        RayHit gh = RaycastMap(map, dropPos + Vec3{0, 5.0f, 0}, Vec3{0, -1, 0}, 60.0f);
        if (gh.hit) pos.y = gh.point.y;
        // Nudge clear of armor vests / existing kits if it landed on one.
        for (int tries = 0; tries < 3; tries++) {
            bool clash = false;
            for (const ArmorPickupItem &ap : armorPickups) {
                if (!ap.active) continue;
                float dx = pos.x - ap.pos.x, dz = pos.z - ap.pos.z;
                if (dx * dx + dz * dz < 1.2f * 1.2f) clash = true;
            }
            for (const HealthPickupItem &o : healthPickups) {
                float dx = pos.x - o.pos.x, dz = pos.z - o.pos.z;
                if (dx * dx + dz * dz < 1.0f) clash = true;
            }
            if (!clash) break;
            pos.x += 1.4f;
            RayHit rg = RaycastMap(map, pos + Vec3{0, 5.0f, 0}, Vec3{0, -1, 0}, 60.0f);
            if (rg.hit) pos.y = rg.point.y;
        }
        if (static_cast<int>(healthPickups.size()) >= kMaxHealthPacks) {
            BroadcastHealthTaken(healthPickups.front().id);
            healthPickups.erase(healthPickups.begin());
        }
        const uint32_t id = nextHealthPickupId++;
        healthPickups.push_back({id, pos, now + kHealthPackLifetimeSeconds});
        healthPickupsFx[id] = pos;
        if (!offline) transport->Broadcast(MakeHealthPickup(0, id, pos));
    };

    applyDamageHost = [&](PlayerEnt *victim, uint32_t attackerId, uint32_t damage, uint32_t seq,
                          uint8_t srcWeapon, uint8_t dmgFlags) {
        if (!victim || !victim->alive) return;
        if (victim->god) return; // console god cheat
        // Armor vest absorbs most of the blow while it lasts.
        uint32_t healthDmg = damage;
        if (victim->armor > 0) {
            float wantAbsorb = static_cast<float>(damage) * kArmorAbsorbFrac;
            float absorbed = std::min<float>(static_cast<float>(victim->armor), wantAbsorb);
            victim->armor -= static_cast<uint32_t>(absorbed);
            uint32_t blocked = static_cast<uint32_t>(absorbed / kArmorAbsorbFrac);
            healthDmg = damage > blocked ? damage - blocked : 0;
            if (!offline)
                transport->Broadcast(MakeArmorSync(
                    victim->id, static_cast<uint8_t>(std::min<uint32_t>(victim->armor, 255))));
        }
        victim->health = healthDmg >= victim->health ? 0 : victim->health - healthDmg;
        victim->hitFlash = 0.18f;
        if (!offline) {
            transport->Broadcast(MakeDamage(victim->id, attackerId, healthDmg, victim->health, seq,
                                            dmgFlags));
        }
        bool died = victim->health == 0;
        if (died) {
            victim->alive = false;
            if (victim->armor > 0) {
                victim->armor = 0;
                if (!offline)
                    transport->Broadcast(MakeArmorSync(victim->id, 0));
            }
            victim->deaths++;
            victim->respawnAt = now + kRespawnDelay;
            SpawnHealthPack(victim->id == localId ? localBody.pos : victim->body.pos);
            AddCorpse(*victim, victim->id == localId ? localBody.pos : victim->body.pos);
            PlayerEnt *killer = EntOf(attackerId);
            if (killer && killer->id != victim->id) killer->kills++;
            if (!offline) {
                transport->Broadcast(MakeDeath(victim->id, attackerId, victim->deaths,
                                               killer ? killer->kills : 0, srcWeapon));
                BroadcastHealthSync(*victim);
                if (killer) BroadcastHealthSync(*killer);
            }
            std::string kName = killer ? killer->name : "?";
            AddFeedKill(kName, victim->name, static_cast<int>(srcWeapon), Color{255, 190, 120, 255});
            if (victim->id == localId) {
                deathAt = now;
                if (hasSniper) AddToast("You dropped the sniper - grab it again at the centre.", 2);
            }
        } else if (!offline) {
            BroadcastHealthSync(*victim);
        }
        // Host-local feedback for the host player.
        if (attackerId == localId && victim->id != localId) {
            hitmarkTimer = 0.28f;
            if (died) killmarkTimer = 0.6f;
            if (IsAudioDeviceReady()) {
                if (dmgFlags & 1) sfx.Play(sfx.headshot, settings.volume, 1.0f);
                if (died) sfx.Play(sfx.kill, settings.volume, 1.0f);
                else if (!(dmgFlags & 1)) sfx.Play(sfx.hit, settings.volume, 1.0f);
            }
        }
        if (victim->id == localId && attackerId != localId) {
            damageFlash = 1.0f;
            PlayerEnt *att = EntOf(attackerId);
            if (att) {
                Vec3 from = att->id == localId ? localBody.pos : att->body.pos;
                float worldYawTo = std::atan2(from.x - localBody.pos.x, -(from.z - localBody.pos.z));
                lastDamageRelAngle = WrapAngle(worldYawTo - localBody.yaw);
                lastDamageAge = 0.0f;
            }
        }
    };

    hostValidateShot = [&](uint32_t shooterId, const Vec3 &originIn, const Vec3 &dirIn,
                           uint32_t seq, WeaponId weaponIn) -> ShotResult {
        ShotResult result;
        const WeaponDef &def = WeaponDefOf(weaponIn);
        PlayerEnt *shooter = EntOf(shooterId);
        if (!shooter || !shooter->alive) return result;
        Vec3 eye = shooterId == localId ? localBody.Eye() : shooter->body.Eye();
        Vec3 origin = originIn;
        if (Length(origin - eye) > 4.0f) origin = eye; // light anti-cheat clamp
        Vec3 dir = Normalize(dirIn);
        if (LengthSq(dir) < 0.5f) return result;

        RayHit worldHit = RaycastMap(map, origin, dir, def.range);
        float bestT = worldHit.hit ? worldHit.t : def.range;
        PlayerEnt *victim = nullptr;
        bool headshot = false;
        Vec3 hitPoint = origin + dir * bestT;

        ForEachActiveEnt([&](PlayerEnt &e) {
            if (e.id == shooterId || !e.alive) return true;
            Vec3 feet = e.id == localId ? localBody.pos : e.body.pos;
            Aabb box = PlayerAabb(feet, e.body.crouch ? kCrouchHeight : kPlayerHeight);
            const float forg = weaponIn == WeaponId::Sniper ? 0.20f : 0.06f; // sniper shots are forgiving
            box.min = box.min - Vec3{forg, weaponIn == WeaponId::Sniper ? 0.03f : 0.0f, forg};
            box.max = box.max + Vec3{forg, weaponIn == WeaponId::Sniper ? 0.06f : 0.0f, forg};
            float t = RayAabbT(origin, dir, box, bestT);
            if (t >= 0.0f && t < bestT) {
                bestT = t;
                victim = &e;
                hitPoint = origin + dir * t;
                headshot = hitPoint.y > feet.y + 1.45f;
            }
            return true;
        });
        Vec3 endPoint = victim ? hitPoint
                               : (worldHit.hit ? worldHit.point : origin + dir * 60.0f);
        result.endPoint = endPoint;
        result.victimId = victim ? victim->id : 0;
        result.hitPlayer = victim != nullptr;
        result.headshot = headshot;

        if (!offline && def.hitscan) {
            Vec3 from = origin + dir * 0.7f;
            transport->Broadcast(MakeTracer(shooterId, seq, from, endPoint, victim != nullptr));
        }
        // The host hears other players'/bots' shots positionally (its own shot
        // already sounded locally in FireShot; clients hear tracers).
        if (shooterId != localId && IsAudioDeviceReady() &&
            (def.hitscan || weaponIn == WeaponId::Knife)) {
            Vec3 sp = shooter ? shooter->body.pos : origin;
            sfx.PlayShoot(Length(sp - localBody.pos), weaponIn, seq + shooterId);
        }
        if (victim) {
            uint32_t dmg = headshot ? def.headshotDamage : def.damage;
            if (dmg > 0)
                applyDamageHost(victim, shooterId, dmg, seq, static_cast<uint8_t>(weaponIn),
                                result.headshot ? 1 : 0);
        }
        return result;
    };

    // ---- Grenades (host-authoritative) ------------------------------------
    auto EraseNearestGrenadeVisual = [&](const Vec3 &at, float maxDist) {
        uint64_t bestKey = 0;
        float bestD = maxDist;
        bool found = false;
        for (auto &kv : grenadesFx) {
            float d = Length(kv.second.pos - at);
            if (d < bestD) { bestD = d; bestKey = kv.first; found = true; }
        }
        if (found) grenadesFx.erase(bestKey);
        return found;
    };

    auto ClientExplodeFx = [&](const Vec3 &at) {
        SpawnParticles(at, Color{255, 150, 60, 255}, 26, 7.0f, 0.16f);
        SpawnParticles(at, Color{255, 220, 140, 255}, 14, 4.0f, 0.12f);
        SpawnParticles(at, Color{90, 88, 84, 255}, 12, 2.5f, 0.2f);
    };

    // Host-authoritative explosion: splash damage (+self-damage and
    // knockback, so grenade jumps work), then broadcast so remote clients
    // play FX/sound.
    auto ExplodeGrenadeAt = [&](const Vec3 &at, uint32_t ownerId) {
        ClientExplodeFx(at);
        EraseNearestGrenadeVisual(at, 3.0f);
        float localD = Length((localBody.pos + Vec3{0, 1.1f, 0}) - at);
        if (IsAudioDeviceReady()) {
            float vol = ClampF(16.0f / (16.0f + localD), 0.04f, 1.0f);
            sfx.Play(sfx.explosion, settings.volume * vol, 1.0f);
        }
        if (localD < 13.0f) shakeAmp = std::max(shakeAmp, (1.0f - localD / 13.0f) * 0.5f);
        if (!offline) transport->Broadcast(MakeExplosion(at));
        ForEachActiveEnt([&](PlayerEnt &victim) {
            if (!victim.alive) return true;
            Vec3 feet = victim.id == localId ? localBody.pos : victim.body.pos;
            Vec3 chest = feet + Vec3{0, 1.1f, 0};
            float d = Length(chest - at);
            if (d >= kGrenadeSplashRadius) return true;
            float fall = 1.0f - d / kGrenadeSplashRadius;
            float dmgF = kGrenadeMaxDamage * fall;
            Vec3 toV = chest - at;
            if (d > 0.01f) {
                RayHit wall = RaycastMap(map, at, toV / d, d);
                if (wall.hit && wall.t < d - 0.6f) dmgF *= 0.3f; // cover absorbs blast
            }
            Vec3 push = d > 0.01f ? (toV / d) : Vec3{0, 1, 0};
            Vec3 kb = push * (16.0f * fall) + Vec3{0, 9.0f * fall, 0};
            victim.body.vel += kb;
            if (victim.id == localId) localBody.vel += kb;
            uint32_t dmg = static_cast<uint32_t>(std::max(1.0f, dmgF));
            applyDamageHost(&victim, ownerId, dmg, 0, static_cast<uint8_t>(WeaponId::Grenade), 0);
            return true;
        });
    };

    // Thrown grenades: gravity, bounce off floors/walls, timed fuse.
    auto StepHostGrenades = [&](float dt) {
        for (HostGrenade &g : hostGrenades) {
            if (!g.alive) continue;
            g.age += dt;
            g.vel.y -= kGrenadeGravity * dt;
            Vec3 prev = g.pos;
            g.pos += g.vel * dt;
            Vec3 step = g.pos - prev;
            float stepLen = Length(step);
            if (stepLen > 0.001f) {
                RayHit wh = RaycastMap(map, prev, step / stepLen, stepLen + 0.02f);
                if (wh.hit) {
                    g.pos = wh.point;
                    if (g.vel.y < 0.0f && wh.point.y <= prev.y + 0.02f) {
                        // floor: bounce and scrub horizontal speed
                        g.vel.y = -g.vel.y * kGrenadeBounce;
                        g.vel.x *= 0.72f;
                        g.vel.z *= 0.72f;
                        if (std::abs(g.vel.y) < 1.2f) g.vel.y = 0.0f;
                        g.pos = wh.point + Vec3{0, 0.03f, 0};
                    } else {
                        g.vel = g.vel * -0.35f; // wall: bounce back, damped
                        g.pos = prev + step * 0.25f;
                    }
                }
            }
            if (g.age >= kGrenadeFuseSeconds) {
                g.alive = false;
                ExplodeGrenadeAt(g.pos, g.ownerId);
            }
        }
    };

    auto SpawnHostGrenade = [&](uint32_t ownerId, uint32_t seq) {
        PlayerEnt *owner = EntOf(ownerId);
        if (!owner || !owner->alive) return;
        if (owner->grenades <= 0) return;
        if (now < owner->grenadeGateUntil) return;
        owner->grenadeGateUntil = now + kGrenadeFireGateSeconds;
        owner->grenades--;
        Vec3 dir = ForwardFromYawPitch(owner->body.yaw, owner->body.pitch);
        Vec3 right = RightFromYaw(owner->body.yaw);
        HostGrenade g;
        g.ownerId = ownerId;
        g.seq = seq;
        g.pos = owner->body.Eye() + dir * 0.7f + right * 0.2f;
        g.vel = dir * kGrenadeThrowSpeed + Vec3{0, kGrenadeUpBias, 0};
        g.age = 0.0f;
        g.alive = true;
        hostGrenades.push_back(g);
        if (!offline) {
            transport->Broadcast(MakeGrenadeState(ownerId, seq, g.pos, g.vel, true));
            transport->Broadcast(MakeWeaponSync(
                ownerId, static_cast<uint8_t>(owner->weapon),
                static_cast<uint8_t>(std::min(owner->grenades, 255))));
        }
        if (ownerId == localId) localGrenades = owner->grenades;
    };

    // Sniper pickup at the centre platform: first living player to touch it
    // gets the sniper; it respawns 20 s later.
    auto HostSniperPickupCheck = [&]() {
        if (sniperAvailable) {
            ForEachActiveEnt([&](PlayerEnt &e) {
                if (!e.alive) return true;
                Vec3 feet = e.id == localId ? localBody.pos : e.body.pos;
                float dx = feet.x - kSniperPickupPos.x;
                float dz = feet.z - kSniperPickupPos.z;
                float dy = std::abs(feet.y - kSniperPickupPos.y);
                if (dx * dx + dz * dz < 1.7f * 1.7f && dy < 2.2f) {
                    e.weapon = WeaponId::Sniper;
                    sniperAvailable = false;
                    sniperRespawnAt = now + kSniperPickupRespawnSeconds;
                    if (!offline) {
                        transport->Broadcast(MakePickupSync(false));
                        transport->Broadcast(MakeWeaponSync(
                            e.id, static_cast<uint8_t>(WeaponId::Sniper),
                            static_cast<uint8_t>(std::min(e.grenades, 255))));
                    }
                    if (e.id == localId) {
                        hasSniper = true;
                        SwitchWeapon(WeaponId::Sniper);
                        AddToast("Sniper acquired! Right-click to scope.", 1);
                        if (IsAudioDeviceReady()) sfx.Play(sfx.pickup, settings.volume, 1.0f);
                    }
                    return false; // picked up: stop scanning
                }
                return true;
            });
        } else if (sniperRespawnAt > 0.0 && now >= sniperRespawnAt) {
            sniperAvailable = true;
            sniperRespawnAt = -1.0;
            if (!offline) transport->Broadcast(MakePickupSync(true));
            if (!hasSniper) AddToast("The sniper is back at the centre!", 0);
        }
    };

    // Health packs: despawn after their lifetime; first hurt living player
    // to touch one heals (host-authoritative).
    // Armor vests spawn at random dry-ground spots (3 at a time); walking
    // over one fills the vest. Taken vests respawn at a new spot after 20 s.
    auto ArmorGroundPos = [&]() -> Vec3 {
        const float H = map.halfSize;
        for (int tries = 0; tries < 10; tries++) {
            float x = std::uniform_real_distribution<float>(-H * 0.85f, H * 0.85f)(rng);
            float z = std::uniform_real_distribution<float>(-H * 0.85f, H * 0.85f)(rng);
            RayHit gh = RaycastMap(map, {x, 80.0f, z}, {0, -1, 0}, 160.0f);
            if (gh.hit && gh.point.y > 0.2f) {
                // Never spawn on top of another item: find a clear spot.
                const Vec3 p = gh.point;
                auto farEnough = [&](const Vec3 &q, float d) {
                    float dx = p.x - q.x, dz = p.z - q.z;
                    return dx * dx + dz * dz >= d * d;
                };
                bool clear = farEnough(kSniperPickupPos, 2.5f);
                for (const ArmorPickupItem &o : armorPickups)
                    if (o.active && !farEnough(o.pos, 2.2f)) clear = false;
                for (const HealthPickupItem &o : healthPickups)
                    if (!farEnough(o.pos, 1.8f)) clear = false;
                if (clear) return p;
            }
        }
        return Vec3{0.0f, 1.5f, 0.0f};
    };
    auto HostArmorCheck = [&]() {
        if (armorPickups.empty()) {
            for (int i = 0; i < kArmorPickupCount; i++) {
                ArmorPickupItem pk;
                pk.id = static_cast<uint32_t>(i + 1);
                pk.pos = ArmorGroundPos();
                pk.active = true;
                armorPickups.push_back(pk);
                armorPickupsFx[pk.id] = pk.pos;
                if (!offline) transport->Broadcast(MakeArmorPickup(0, pk.id, pk.pos));
            }
        }
        for (ArmorPickupItem &pk : armorPickups) {
            if (!pk.active) {
                if (now >= pk.respawnAt) {
                    pk.pos = ArmorGroundPos();
                    pk.active = true;
                    armorPickupsFx[pk.id] = pk.pos;
                    if (!offline) transport->Broadcast(MakeArmorPickup(0, pk.id, pk.pos));
                }
                continue;
            }
            bool taken = false;
            ForEachActiveEnt([&](PlayerEnt &e) {
                if (taken || !e.alive || e.armor >= static_cast<uint32_t>(kArmorMax)) return true;
                Vec3 feet = e.id == localId ? localBody.pos : e.body.pos;
                float dx = feet.x - pk.pos.x, dz = feet.z - pk.pos.z;
                float dy = std::abs(feet.y - pk.pos.y);
                if (dx * dx + dz * dz < 1.4f * 1.4f && dy < 2.2f) {
                    e.armor = static_cast<uint32_t>(kArmorMax);
                    if (!offline) {
                        transport->Broadcast(MakeArmorSync(e.id, static_cast<uint8_t>(kArmorMax)));
                        transport->Broadcast(MakeArmorPickup(1, pk.id, pk.pos));
                    }
                    if (e.id == localId && IsAudioDeviceReady())
                        sfx.Play(sfx.pickup, settings.volume, 1.0f);
                    armorPickupsFx.erase(pk.id);
                    taken = true;
                    return false;
                }
                return true;
            });
            if (taken) {
                pk.active = false;
                pk.respawnAt = now + kArmorPickupRespawnSeconds;
            }
        }
    };
    auto HostHealthCheck = [&]() {
        for (size_t i = 0; i < healthPickups.size();) {
            HealthPickupItem &pk = healthPickups[i];
            if (now >= pk.despawnAt) {
                BroadcastHealthTaken(pk.id);
                healthPickups.erase(healthPickups.begin() + static_cast<long>(i));
                continue;
            }
            bool taken = false;
            ForEachActiveEnt([&](PlayerEnt &e) {
                if (taken || !e.alive || e.health >= 100) return true;
                Vec3 feet = e.id == localId ? localBody.pos : e.body.pos;
                float dx = feet.x - pk.pos.x, dz = feet.z - pk.pos.z;
                float dy = std::abs(feet.y - pk.pos.y);
                if (dx * dx + dz * dz < 1.3f * 1.3f && dy < 2.2f) {
                    int nh = static_cast<int>(e.health) + kHealthPackHeal;
                    if (nh > 100) nh = 100;
                    e.health = static_cast<decltype(e.health)>(nh);
                    if (!offline) BroadcastHealthSync(e);
                    if (e.id == localId && IsAudioDeviceReady())
                        sfx.Play(sfx.pickup, settings.volume, 1.0f);
                    taken = true;
                    return false;
                }
                return true;
            });
            if (taken) {
                BroadcastHealthTaken(pk.id);
                healthPickups.erase(healthPickups.begin() + static_cast<long>(i));
                continue;
            }
            ++i;
        }
    };

    auto ApplyBotSkill = [&](BotBrain &brain, int level) {
        const BotSkillPreset &pr = BotSkillPresetOf(level);
        brain.reactionMul = pr.reactionMul * brain.skillJitter;
        brain.aimErrMul = pr.aimErrMul * brain.skillJitter;
        brain.fireMul = pr.fireMul;
        brain.burstPauseMul = pr.burstPauseMul;
        brain.burstShots = pr.burstShots;
        brain.burstLeft = pr.burstShots;
    };

    auto CreateBot = [&](int i) {
        static const char *botNames[] = {"BOT-Alpha", "BOT-Bravo", "BOT-Charlie", "BOT-Delta", "BOT-Echo"};
        PlayerEnt e;
        e.id = kBotIdBase + static_cast<uint32_t>(i);
        e.name = (i < 5) ? botNames[i] : "BOT-" + std::to_string(i + 1);
        e.isBot = true;
        e.body.pos = DistributedSpawn(i);
        e.renderPos = e.body.pos;
        e.body.yaw = std::atan2(-e.body.pos.x, e.body.pos.z);
        e.renderYaw = e.body.yaw;
        e.lastSeen = now;
        e.posKnown = true;
        ents[e.id] = e;
        BotBrain b;
        b.id = e.id;
        b.waypoint = e.body.pos;
        b.skillJitter = 0.85f + 0.30f * static_cast<float>(rng() % 100) / 100.0f;
        ApplyBotSkill(b, settings.botSkill);
        bots.push_back(b);
    };

    auto StartOffline = [&](int botCount) {
        EnsureMap(static_cast<MapId>(settings.mapId));
        ResetSession();
        transport->Disconnect(); // leave any network session behind
        isHost = true;
        offline = true;
        welcomeReceived = true;
        localId = 1;
        PlayerEnt self;
        self.id = localId;
        self.name = displayName;
        self.body.pos = map.spawns[0];
        self.renderPos = self.body.pos;
        ents[localId] = self;
        localBody = PlayerEnt{}.body;
        localBody.pos = map.spawns[0];
        localBody.yaw = 0.0f;
        for (int i = 0; i < botCount && i < static_cast<int>(kMaxBots); i++) CreateBot(i);
        state = AppState::InGame;
        DisableCursor();
        AddFeed("Offline match - " + std::to_string(botCount) + " bots", Color{180, 220, 255, 255});
    };

    auto StartHostGame = [&](const std::string &serverName, int botCount, std::string &err) -> bool {
        EnsureMap(static_cast<MapId>(settings.mapId));
        ResetSession();
        if (!transport->StartHost(serverName, kMaxPlayers, err)) return false;
        isHost = true;
        offline = false;
        welcomeReceived = true;
        localId = 1;
        PlayerEnt self;
        self.id = localId;
        self.name = displayName;
        self.body.pos = map.spawns[0];
        self.renderPos = self.body.pos;
        ents[localId] = self;
        localBody = PlayerEnt{}.body;
        localBody.pos = map.spawns[0];
        localBody.yaw = 0.0f;
        for (int i = 0; i < botCount && i < static_cast<int>(kMaxBots); i++) CreateBot(i);
        transport->SetAdvertisedPlayers(RealPlayerCount(), kMaxPlayers);
        state = AppState::InGame;
        DisableCursor();
        AddFeed("Hosting '" + serverName + "'", Color{180, 220, 255, 255});
        return true;
    };

    auto StartClientGame = [&](const DiscoveredServer &server, std::string &err) -> bool {
        // Start on the server's advertised map; the host's Welcome packet
        // (below) corrects this if discovery didn't know it.
        EnsureMap(MapIdFromName(server.mapName));
        ResetSession();
        if (!transport->StartClientTo(server, err)) return false;
        isHost = false;
        offline = false;
        localId = 0;
        localBody.pos = map.spawns[0];
        localBody.yaw = 0.0f;
        connectStart = now;
        lastHostMsgAt = now;
        state = AppState::Connecting;
        EnableCursor();
        return true;
    };

    auto DisconnectToMenu = [&](const std::string &reason) {
        if (!offline && state != AppState::Menu) {
            PlayerEnt *me = LocalEnt();
            if (!isHost && me) transport->SendToHost(MakeLeave(localId, me->name));
        }
        transport->Disconnect();
        ResetSession();
        isHost = false;
        offline = false;
        state = AppState::Menu;
        EnableCursor();
        if (!reason.empty()) {
            statusLine = reason;
            AddToast(reason, 2);
        }
    };

    auto BroadcastVehicle = [&](const Vehicle &v) {
        if (!isHost) return;
        auto pkt = MakeVehicleSync(v.id, v.pos, v.yaw, v.speed, v.driverId);
        for (auto &kv : peerToId) transport->SendToPeer(kv.first, pkt);
    };

    // Place a player on foot beside a vehicle (used on exit/respawn).
    auto ExitVehicleAt = [&](PlayerBody &body, const Vehicle &v) {
        Vec3 right = VehicleRight(v.yaw);
        Vec3 spot = v.pos + right * 2.4f;
        spot.y = GroundTopAt(map, spot.x, spot.z, kPlayerHalf, v.pos.y);
        body.pos = spot;
        body.vel = {0, 0, 0};
        body.yaw = v.yaw;
        body.grounded = true;
    };

    auto HandleHostLeave = [&](uint32_t id) {
        for (Vehicle &v : vehicles)
            if (v.driverId == id) v.driverId = 0;
        remoteInputs.erase(id);
        PlayerEnt *e = EntOf(id);
        if (!e) return;
        std::string name = e->name;
        uint64_t peer = e->peer;
        ents.erase(id);
        if (peer) peerToId.erase(peer);
        if (!offline) {
            transport->Broadcast(MakeLeave(id, name));
            transport->SetAdvertisedPlayers(RealPlayerCount(), kMaxPlayers);
        }
        AddFeed(name + " left", Color{170, 180, 200, 255});
    };

    // ---- Shooting ---------------------------------------------------------------
    auto FireShot = [&]() {
        const WeaponDef &def = CurDef();
        shotSeq++;
        if (def.magSize > 0) CurAmmo()--;
        {
            // Shot pacing follows the shoot clip when the pack has one.
            float gate = VmAnimDuration(localWeapon, adsAmount > 0.5f ? FbxAnimKind::AdsShoot
                                                                     : FbxAnimKind::Shoot);
            fireCooldown = std::max(def.fireInterval, std::min(gate * 0.9f, 1.2f));
        }
        recoil = std::min(1.0f, recoil + (localWeapon == WeaponId::Pistol ? 0.75f : 1.0f));
        muzzleTimer = def.hitscan ? 0.055f : 0.0f;
        VmOnShoot(localWeapon);
        if (localWeapon == WeaponId::Knife)
            swingTimer = std::max(def.fireInterval, VmAnimDuration(WeaponId::Knife, FbxAnimKind::Swing));
        if (IsAudioDeviceReady()) {
            if (localWeapon == WeaponId::Pistol) sfx.Play(sfx.pistol, settings.volume, 1.0f);
            else if (localWeapon == WeaponId::Knife) sfx.Play(sfx.knife, settings.volume, 1.0f);
            else if (localWeapon == WeaponId::Sniper) sfx.Play(sfx.sniper, settings.volume, 1.0f);
            else if (localWeapon == WeaponId::M4) sfx.PlayM4(settings.volume, shotSeq);
            else sfx.Play(sfx.shoot, settings.volume, 1.0f);
        }
        recentOwnShots[shotSeq] = now;

        // Realistic recoil: pattern climb (part permanent, part springy
        // camera offset) + bloom. Only hitscan guns use the pattern.
        if (def.hitscan && def.recoilPitch > 0.0f) {
            const double ft = GetTime();
            if (ft - lastShotAtTime > 0.35) burstShotIdx = 0;
            std::uniform_real_distribution<float> rd(-1.0f, 1.0f);
            RecoilImpulse ri = RecoilForShot(def, burstShotIdx++, rd(rng));
            const float retain = 0.35f;
            localBody.pitch = ClampF(localBody.pitch + ri.pitch * retain, -1.45f, 1.45f);
            localBody.yaw = WrapAngle(localBody.yaw + ri.yaw * retain);
            recoilPitchOff += ri.pitch * (1.0f - retain);
            recoilYawOff += ri.yaw * (1.0f - retain);
            bloom = std::min(def.bloomMax, bloom + def.bloomPerShot);
            gunKick = std::min(1.5f, gunKick + 0.10f + ri.pitch * 30.0f);
            lastShotAtTime = ft;
        }
        Vec3 eye = localBody.Eye();
        Vec3 dir = ForwardFromYawPitch(localBody.yaw + recoilYawOff,
                                       localBody.pitch + recoilPitchOff);
        if (localWeapon == WeaponId::Sniper && adsAmount > 0.5f) {
            // Gentle scoped aim assist: bend the shot toward the chest of
            // the enemy nearest the crosshair (the host still validates).
            PlayerEnt *bestEnt = nullptr;
            float bestAng = 0.05f;
            ForEachActiveEnt([&](PlayerEnt &e) {
                if (e.id == localId || !e.alive) return true;
                Vec3 feet = e.id == localId ? localBody.pos : e.body.pos;
                Vec3 to = (feet + Vec3{0, 1.25f, 0}) - eye;
                float dist = Length(to);
                if (dist < 1.0f || dist > def.range) return true;
                float ang = std::acos(ClampF(Dot(dir, to / dist), -1.0f, 1.0f));
                if (ang < bestAng) { bestAng = ang; bestEnt = &e; }
                return true;
            });
            if (bestEnt) {
                Vec3 feet = bestEnt->id == localId ? localBody.pos : bestEnt->body.pos;
                Vec3 toTarget = Normalize((feet + Vec3{0, 1.25f, 0}) - eye);
                dir = Normalize(dir * 0.25f + toTarget * 0.75f);
            }
        }
        float hSpeed = std::sqrt(localBody.vel.x * localBody.vel.x + localBody.vel.z * localBody.vel.z);
        float spread = def.baseSpread + bloom + hSpeed * 0.0012f + (!localBody.grounded ? 0.012f : 0.0f) -
                       (localBody.crouch ? 0.002f : 0.0f);
        if (localWeapon == WeaponId::Sniper && adsAmount < 0.45f) spread *= 14.0f; // hip-fire wild
        spread *= 1.0f - 0.85f * adsAmount; // aiming down sights tightens the cone
        if (localWeapon == WeaponId::Sniper)
            spread *= 1.0f - (1.0f - def.adsSpreadScale) * adsAmount; // scoped = laser
        if (spread < 0.0f) spread = 0.0f;
        std::uniform_real_distribution<float> sd(-1.0f, 1.0f);
        Vec3 right = RightFromYaw(localBody.yaw);
        Vec3 upTrue = Normalize(Cross(right, dir));
        dir = Normalize(dir + right * (sd(rng) * spread) + upTrue * (sd(rng) * spread));

        if (def.hitscan) {
            Vec3 muzzle = eye + dir * 0.55f + right * 0.16f - upTrue * 0.14f;
            RayHit predicted = RaycastMap(map, eye, dir, def.range);
            Vec3 predEnd = predicted.hit ? predicted.point : eye + dir * 60.0f;
            tracers.push_back({muzzle, predEnd, localId, 0.09f, 0.09f, Color{255, 225, 140, 255}});
        }

        if (isHost) {
            ShotResult r = hostValidateShot(localId, eye, dir, shotSeq, localWeapon);
            if (r.hitPlayer) {
                SpawnParticles(r.endPoint, Color{220, 60, 50, 255}, 10, 3.0f, 0.07f);
            } else if (def.hitscan) {
                SpawnParticles(r.endPoint, Color{210, 200, 170, 255}, 5, 1.6f, 0.05f);
            }
        } else if (!offline) {
            transport->SendToHost(MakeShot(localId, shotSeq, eye, dir,
                                           static_cast<uint8_t>(localWeapon)));
        }
        if (def.magSize > 0 && CurAmmo() <= 0) {
            reloadDuration = ReloadTimeFor(localWeapon);
            reloadTimer = reloadDuration;
            VmOnReload();
            if (IsAudioDeviceReady()) sfx.Play(sfx.reload, settings.volume, 1.0f);
        }
    };

    // Grenade: predicted visual locally, authoritative throw on the host.
    auto ThrowGrenade = [&]() {
        shotSeq++;
        {
            float gate = std::max(WeaponDefOf(WeaponId::Grenade).fireInterval,
                                  VmAnimDuration(WeaponId::Grenade, FbxAnimKind::Throw));
            fireCooldown = gate;
            swingTimer = gate;
        }
        if (FbxViewmodel &vm = viewmodels[static_cast<size_t>(WeaponId::Grenade)]; vm.ready)
            vm.player.TriggerThrow(vm.model);
        if (IsAudioDeviceReady()) sfx.Play(sfx.grenadeThrow, settings.volume, 1.0f);
        recentOwnShots[shotSeq] = now;
        Vec3 eye = localBody.Eye();
        Vec3 dir = ForwardFromYawPitch(localBody.yaw, localBody.pitch);
        Vec3 right = RightFromYaw(localBody.yaw);
        GrenadeFx fx;
        fx.pos = eye + dir * 0.7f + right * 0.2f;
        fx.vel = dir * kGrenadeThrowSpeed + Vec3{0, kGrenadeUpBias, 0};
        fx.age = 0.0f;
        grenadesFx[((static_cast<uint64_t>(localId) << 32) | shotSeq)] = fx;
        if (isHost) {
            SpawnHostGrenade(localId, shotSeq); // decrements + mirrors localGrenades
        } else if (!offline) {
            localGrenades = std::max(0, localGrenades - 1); // prediction; host syncs back
            transport->SendToHost(MakeGrenadeFire(localId, shotSeq));
        }
    };

    // ---- Message handling ---------------------------------------------------------
    auto HandleMessage = [&](const NetMessage &msg) {
        if (msg.data.empty()) return;
        lastHostMsgAt = now;
        Pkt type = static_cast<Pkt>(msg.data[0]);

        if (isHost) {
            // ---- Host side ----
            switch (type) {
            case Pkt::Hello: {
                Reader r(msg.data.data(), msg.data.size());
                r.U8();
                uint32_t ver = r.U32();
                std::string name = SanitiseName(r.Str(), "Player");
                if (!r.ok || ver != kProtocolVersion) {
                    AddFeed("Rejected old/incompatible client", Color{255, 150, 150, 255});
                    break;
                }
                if (peerToId.count(msg.peer)) break; // duplicate hello
                if (RealPlayerCount() >= kMaxPlayers) {
                    transport->SendToPeer(msg.peer, MakeChat(0, "SERVER", "Server is full"));
                    break;
                }
                uint32_t id = nextId++;
                PlayerEnt e;
                e.id = id;
                e.name = name;
                e.peer = msg.peer;
                e.body.pos = PickSpawnFor(id);
                e.renderPos = e.body.pos;
                e.body.yaw = std::atan2(-e.body.pos.x, e.body.pos.z);
                e.renderYaw = e.body.yaw;
                e.lastSeen = now;
                ents[id] = e;
                peerToId[msg.peer] = id;
                transport->SendToPeer(msg.peer, MakeWelcome(id, static_cast<uint8_t>(currentMapId)));
                transport->SendToPeer(msg.peer, MakeRespawn(id, e.body.pos, 100));
                // Roster for the new client, then announce the newcomer to everyone.
                for (auto &kv : ents) {
                    const PlayerEnt &o = kv.second;
                    transport->SendToPeer(msg.peer, MakeHealthSync(o.id, o.name, o.health, o.kills,
                                                                   o.deaths, o.alive));
                }
                transport->SendToPeer(msg.peer, MakePickupSync(sniperAvailable));
                for (const HealthPickupItem &pk : healthPickups)
                    transport->SendToPeer(msg.peer, MakeHealthPickup(0, pk.id, pk.pos));
                for (const ArmorPickupItem &pk : armorPickups)
                    if (pk.active)
                        transport->SendToPeer(msg.peer, MakeArmorPickup(0, pk.id, pk.pos));
                for (auto &kv3 : ents) {
                    const PlayerEnt &o = kv3.second;
                    if (o.armor > 0)
                        transport->SendToPeer(msg.peer, MakeArmorSync(
                            o.id, static_cast<uint8_t>(std::min<uint32_t>(o.armor, 255))));
                }
                for (auto &kv2 : ents) {
                    const PlayerEnt &o = kv2.second;
                    if (o.weapon != WeaponId::M4 || o.grenades > 0)
                        transport->SendToPeer(msg.peer, MakeWeaponSync(
                            o.id, static_cast<uint8_t>(o.weapon),
                            static_cast<uint8_t>(std::min(o.grenades, 255))));
                }
                BroadcastHealthSync(e);
                transport->SetAdvertisedPlayers(RealPlayerCount(), kMaxPlayers);
                AddFeed(name + " joined", Color{170, 230, 170, 255});
                break;
            }
            case Pkt::VehicleAction: {
                if (!isHost) break;
                VehicleActionMsg va;
                if (ParseVehicleAction(msg.data, va)) {
                    Vehicle *v = va.vehicleId < vehicles.size()
                                     ? &vehicles[va.vehicleId] : nullptr;
                    auto pit = peerToId.find(msg.peer);
                    PlayerEnt *actor = pit != peerToId.end() ? EntOf(pit->second) : nullptr;
                    if (v && actor && actor->alive) {
                        if (va.action == 0) { // enter
                            if (v->driverId == 0 &&
                                Length(actor->body.pos - v->pos) < 4.5f) {
                                v->driverId = pit->second;
                                actor->body.vel = {0, 0, 0};
                                BroadcastVehicle(*v);
                            }
                        } else { // exit
                            if (v->driverId == pit->second) {
                                v->driverId = 0;
                                ExitVehicleAt(actor->body, *v);
                                BroadcastVehicle(*v);
                            }
                        }
                    }
                }
                break;
            }
            case Pkt::VehicleSync: {
                if (isHost) break;
                VehicleSyncMsg vs;
                if (ParseVehicleSync(msg.data, vs)) {
                    const bool freshVeh = vs.id >= vehicles.size();
                    if (freshVeh)
                        vehicles.resize(static_cast<size_t>(vs.id) + 1);
                    Vehicle &v = vehicles[vs.id];
                    v.id = vs.id;
                    if (vs.driverId == localId) {
                        drivingVehicle = vs.id;
                        float err = Length(v.pos - vs.pos);
                        if (err > 3.0f) v.pos = vs.pos;
                        else v.pos = LerpVec(v.pos, vs.pos, 0.5f);
                        v.yaw = std::abs(WrapAngle(vs.yaw - v.yaw)) > 0.3f
                                    ? vs.yaw : AngleDamp(v.yaw, vs.yaw, 10.0f, 0.1f);
                        v.speed = vs.speed;
                    } else {
                        if (drivingVehicle == static_cast<int>(vs.id)) drivingVehicle = -1;
                        v.pos = vs.pos;
                        v.yaw = vs.yaw;
                        v.speed = vs.speed;
                    }
                    v.driverId = vs.driverId;
                    if (freshVeh) { v.renderPos = v.pos; v.renderYaw = v.yaw; }
                }
                break;
            }
            case Pkt::Input: {
                // Client-predicted movement: the host queues inputs and
                // simulates remote players itself (fixed-step), acking the
                // last applied seq in PlayerState for client rollback.
                auto it = peerToId.find(msg.peer);
                if (it == peerToId.end()) break;
                NetInputMsg ni;
                if (!ParseInput(msg.data, ni)) break;
                RemoteInputState &rst = remoteInputs[it->second];
                if (ni.seq > rst.lastApplied && rst.pending.count(ni.seq) == 0) {
                    rst.pending[ni.seq] = ni;
                    if (rst.pending.size() > 240) rst.pending.erase(rst.pending.begin());
                }
                if (PlayerEnt *e = EntOf(it->second)) e->lastSeen = now;
                break;
            }
            case Pkt::Shot: {
                auto it = peerToId.find(msg.peer);
                if (it == peerToId.end()) break;
                ShotMsg shot;
                if (!ParseShot(msg.data, shot)) break;
                WeaponId w = shot.weapon < static_cast<uint8_t>(WeaponId::Count)
                                 ? static_cast<WeaponId>(shot.weapon)
                                 : WeaponId::M4;
                hostValidateShot(it->second, shot.origin, shot.dir, shot.seq, w);
                break;
            }
            case Pkt::GrenadeFire: {
                auto it = peerToId.find(msg.peer);
                if (it == peerToId.end()) break;
                GrenadeFireMsg gf;
                if (!ParseGrenadeFire(msg.data, gf)) break;
                SpawnHostGrenade(it->second, gf.seq);
                break;
            }
            case Pkt::WeaponSync: {
                // Client reports its current weapon (cosmetic sync for others).
                auto it = peerToId.find(msg.peer);
                if (it == peerToId.end()) break;
                WeaponSyncMsg ws;
                if (!ParseWeaponSync(msg.data, ws)) break;
                PlayerEnt *e = EntOf(it->second);
                if (e && ws.weapon < static_cast<uint8_t>(WeaponId::Count)) {
                    e->weapon = static_cast<WeaponId>(ws.weapon);
                    e->grenades = ws.specialAmmo;
                    if (!offline)
                        transport->Broadcast(MakeWeaponSync(e->id, ws.weapon, ws.specialAmmo), msg.peer);
                }
                break;
            }
            case Pkt::Chat: {
                auto it = peerToId.find(msg.peer);
                if (it == peerToId.end()) break;
                ChatMsg chat;
                if (!ParseChat(msg.data, chat) || chat.text.empty()) break;
                PlayerEnt *e = EntOf(it->second);
                if (!e || e->isBot) break; // chat is for real players only
                std::string fromName = e->name;
                transport->Broadcast(MakeChat(it->second, fromName, chat.text.substr(0, 96)),
                                     msg.peer);
                AddChat(fromName, chat.text.substr(0, 96));
                break;
            }
            case Pkt::Ping: {
                Reader r(msg.data.data(), msg.data.size());
                r.U8();
                uint32_t ticket = r.U32();
                transport->SendToPeer(msg.peer, MakePong(ticket));
                break;
            }
            case Pkt::Leave: {
                auto it = peerToId.find(msg.peer);
                if (it != peerToId.end()) HandleHostLeave(it->second);
                break;
            }
            default:
                break;
            }
            return;
        }

        // ---- Client side ----
        switch (type) {
        case Pkt::Welcome: {
            Reader r(msg.data.data(), msg.data.size());
            r.U8();
            localId = r.U32();
            if (!r.AtEnd()) EnsureMap(static_cast<MapId>(r.U8() & 1)); // host's map
            welcomeReceived = true;
            PlayerEnt self;
            self.id = localId;
            self.name = displayName;
            self.body.pos = localBody.pos;
            self.renderPos = self.body.pos;
            ents[localId] = self;
            if (pendingSpawnId == localId) {
                localBody.pos = pendingSpawnPos;
                pendingSpawnId = 0;
            }
            state = AppState::InGame;
            DisableCursor();
            AddFeed("Connected! Good luck.", Color{170, 230, 170, 255});
            AddToast("Connected! Good luck.", 1);
            break;
        }
        case Pkt::PlayerState: {
            PlayerStateMsg st;
            if (!ParsePlayerState(msg.data, st)) break;
            if (st.id == localId) {
                // Prediction reconciliation: roll back to the authoritative
                // state the host acked, replay newer inputs (identical
                // fixed-step sim), then blend any residual error.
                if (welcomeReceived && st.ackSeq != 0 && st.ackSeq > lastAckProcessed) {
                    int foundAt = -1;
                    for (int i = 0; i < static_cast<int>(inputHistory.size()); i++)
                        if (inputHistory[static_cast<size_t>(i)].seq == st.ackSeq) { foundAt = i; break; }
                    if (foundAt >= 0) {
                        Vec3 predicted = localBody.pos;
                        localBody.pos = st.pos;
                        localBody.vel = st.vel;
                        localBody.yaw = st.yaw;
                        localBody.pitch = st.pitch;
                        localBody.grounded = (st.flags & kStateGrounded) != 0;
                        localBody.crouch = (st.flags & kStateCrouch) != 0;
                        localBody.swimming = (st.flags & kStateSwimming) != 0;
                        for (int i = foundAt + 1; i < static_cast<int>(inputHistory.size()); i++) {
                            const InputRec &rec = inputHistory[static_cast<size_t>(i)];
                            localBody.yaw = rec.yaw;
                            localBody.pitch = rec.pitch;
                            StepBody(localBody, rec.in, kPredStep, map);
                        }
                        Vec3 corr = localBody.pos - predicted;
                        if (LengthSq(corr) > 4.0f) {
                            // large divergence: accept the replayed state
                        } else {
                            localBody.pos = predicted + corr * 0.5f;
                        }
                        while (!inputHistory.empty() && inputHistory.front().seq <= st.ackSeq)
                            inputHistory.pop_front();
                        lastAckProcessed = st.ackSeq;
                    } else if (now > reconcileSnapUntil && Length(st.pos - localBody.pos) > 4.0f) {
                        localBody.pos = st.pos;
                        localBody.vel = st.vel;
                        lastAckProcessed = st.ackSeq;
                    }
                }
                break;
            }
            PlayerEnt *e = EntOf(st.id);
            if (!e) {
                PlayerEnt ne;
                ne.id = st.id;
                ne.name = "Player" + std::to_string(st.id);
                ne.body.pos = st.pos;
                ne.renderPos = st.pos;
                ne.renderYaw = st.yaw;
                ne.posKnown = true;
                ents[st.id] = ne;
                e = EntOf(st.id);
            }
            if (!e->posKnown) { // first sighting: snap instead of gliding across the map
                e->renderPos = st.pos;
                e->renderYaw = st.yaw;
                e->posKnown = true;
            }
            e->body.pos = st.pos;
            e->body.vel = st.vel;
            e->body.yaw = st.yaw;
            e->body.pitch = st.pitch;
            e->body.grounded = (st.flags & kStateGrounded) != 0;
            e->body.crouch = (st.flags & kStateCrouch) != 0;
            e->body.swimming = (st.flags & kStateSwimming) != 0;
            if ((st.flags & kStateDodge) && e->dodgeT <= 0.0f) {
                e->dodgeT = kDodgeDuration;
                if (e->id != localId && IsAudioDeviceReady()) {
                    float dd = Length(e->renderPos - localBody.pos);
                    if (dd < 30.0f)
                        sfx.Play(sfx.dodge, settings.volume * ClampF(9.0f / (9.0f + dd), 0.05f, 1.0f), 1.0f);
                }
            }
            e->netLean = (st.flags & kStateLeanL) ? -100 : ((st.flags & kStateLeanR) ? 100 : 0);
            e->alive = (st.flags & kStateAlive) != 0;
            e->lastSeen = now;
            break;
        }
        case Pkt::Tracer: {
            TracerMsg tr;
            if (!ParseTracer(msg.data, tr)) break;
            auto recent = recentOwnShots.find(tr.seq);
            if (tr.shooterId == localId && recent != recentOwnShots.end()) {
                SpawnParticles(tr.to, tr.hitPlayer ? Color{220, 60, 50, 255}
                                                   : Color{210, 200, 170, 255},
                               tr.hitPlayer ? 10 : 5, 2.2f, 0.06f);
                break;
            }
            tracers.push_back({tr.from, tr.to, tr.shooterId, 0.09f, 0.09f,
                               tr.hitPlayer ? Color{255, 150, 90, 255} : Color{255, 225, 140, 255}});
            PlayerEnt *shooter = EntOf(tr.shooterId);
            if (shooter) {
                shooter->muzzle = 0.06f;
                float dist = Length(shooter->body.pos - localBody.pos);
                if (IsAudioDeviceReady()) sfx.PlayShoot(dist, shooter->weapon, tr.seq + tr.shooterId);
            }
            break;
        }
        case Pkt::Damage: {
            DamageMsg dmg;
            if (!ParseDamage(msg.data, dmg)) break;
            PlayerEnt *victim = EntOf(dmg.victimId);
            if (victim) {
                victim->health = dmg.victimHealth;
                victim->hitFlash = 0.18f;
            }
            if (dmg.victimId == localId) {
                damageFlash = 1.0f;
                PlayerEnt *att = EntOf(dmg.attackerId);
                if (att) {
                    float wy = std::atan2(att->body.pos.x - localBody.pos.x,
                                          -(att->body.pos.z - localBody.pos.z));
                    lastDamageRelAngle = WrapAngle(wy - localBody.yaw);
                    lastDamageAge = 0.0f;
                    killerOfLocal = dmg.attackerId;
                }
            }
            if (dmg.attackerId == localId && dmg.victimId != localId) {
                hitmarkTimer = 0.28f;
                if (IsAudioDeviceReady())
                    sfx.Play((dmg.flags & 1) ? sfx.headshot : sfx.hit, settings.volume, 1.0f);
            }
            break;
        }
        case Pkt::Death: {
            DeathMsg d;
            if (!ParseDeath(msg.data, d)) break;
            PlayerEnt *victim = EntOf(d.victimId);
            PlayerEnt *killer = EntOf(d.killerId);
            if (victim) { victim->deaths = d.victimDeaths; victim->alive = false; }
            if (victim && d.victimId != localId)
                AddCorpse(*victim, victim->posKnown ? victim->renderPos : victim->body.pos);
            if (killer) killer->kills = d.killerKills;
            AddFeedKill(killer ? killer->name : std::string("?"),
                        victim ? victim->name : std::string("?"), static_cast<int>(d.weapon),
                        Color{255, 190, 120, 255});
            if (d.victimId == localId) {
                deathAt = now;
                if (hasSniper) AddToast("You dropped the sniper - grab it again at the centre.", 2);
            }
            if (d.killerId == localId && d.victimId != localId) {
                killmarkTimer = 0.6f;
                if (IsAudioDeviceReady()) sfx.Play(sfx.kill, settings.volume, 1.0f);
            }
            break;
        }
        case Pkt::Respawn: {
            RespawnMsg rs;
            if (!ParseRespawn(msg.data, rs)) break;
            if (rs.id == localId) {
                if (!welcomeReceived) {
                    pendingSpawnPos = rs.pos;
                    pendingSpawnId = rs.id;
                    break;
                }
                localBody.pos = rs.pos;
                localBody.vel = {0, 0, 0};
                inputHistory.clear();
                lastAckProcessed = rs.ackSeq;
                reconcileSnapUntil = now + 0.75; // ignore stale pre-respawn states briefly
                predAccum = 0.0f;
                drivingVehicle = -1;
                chaseInit = false;
                ResetLocalWeapons();
                deathAt = -100.0;
                if (PlayerEnt *me = EntOf(localId)) {
                    me->health = rs.health;
                    me->alive = true;
                }
                if (IsAudioDeviceReady()) sfx.Play(sfx.spawn, settings.volume, 1.0f);
            } else if (PlayerEnt *e = EntOf(rs.id)) {
                e->body.pos = rs.pos;
                e->renderPos = rs.pos;
                e->health = rs.health;
                e->alive = true;
            } else {
                pendingSpawnPos = rs.pos;
                pendingSpawnId = rs.id;
            }
            break;
        }
        case Pkt::HealthSync: {
            HealthSyncMsg hs;
            if (!ParseHealthSync(msg.data, hs)) break;
            PlayerEnt *e = EntOf(hs.id);
            if (!e) {
                PlayerEnt ne;
                ne.id = hs.id;
                ne.name = hs.name;
                ents[hs.id] = ne;
                e = EntOf(hs.id);
            }
            e->name = hs.name;
            e->health = hs.health;
            e->kills = hs.kills;
            e->deaths = hs.deaths;
            e->alive = hs.alive;
            e->isBot = hs.name.rfind("BOT-", 0) == 0;
            break;
        }
        case Pkt::Chat: {
            ChatMsg chat;
            if (!ParseChat(msg.data, chat)) break;
            PlayerEnt *sender = EntOf(chat.fromId);
            if (chat.fromId >= kBotIdBase || (sender && sender->isBot)) break; // bots don't chat
            AddChat(chat.fromName, chat.text);
            break;
        }
        case Pkt::Leave: {
            Reader r(msg.data.data(), msg.data.size());
            r.U8();
            uint32_t id = r.U32();
            std::string name = r.Str();
            if (ents.erase(id)) AddFeed(name + " left", Color{170, 180, 200, 255});
            break;
        }
        case Pkt::Pong: {
            Reader r(msg.data.data(), msg.data.size());
            r.U8();
            r.U32();
            if (PlayerEnt *me = LocalEnt())
                me->pingMs = static_cast<int>((now - pingSentAt) * 1000.0);
            break;
        }
        case Pkt::GrenadeState: {
            GrenadeStateMsg gs;
            if (!ParseGrenadeState(msg.data, gs)) break;
            uint64_t key = (static_cast<uint64_t>(gs.ownerId) << 32) | gs.seq;
            if (gs.alive) {
                auto git = grenadesFx.find(key);
                if (git == grenadesFx.end()) {
                    GrenadeFx &fx = grenadesFx[key];
                    fx.pos = gs.pos;
                    fx.vel = gs.vel;
                    fx.age = 0.0f;
                    if (gs.ownerId != localId && IsAudioDeviceReady()) {
                        float d = Length(gs.pos - localBody.pos);
                        if (d < 45.0f)
                            sfx.Play(sfx.grenadeThrow,
                                     settings.volume * ClampF(10.0f / (10.0f + d), 0.1f, 1.0f), 1.0f);
                    }
                } else {
                    git->second.pos = gs.pos;
                    git->second.vel = gs.vel;
                }
            } else {
                grenadesFx.erase(key); // Explosion packet plays the FX
            }
            break;
        }
        case Pkt::Explosion: {
            ExplosionMsg ex;
            if (!ParseExplosion(msg.data, ex)) break;
            ClientExplodeFx(ex.pos);
            EraseNearestGrenadeVisual(ex.pos, 3.0f);
            Vec3 chest = localBody.pos + Vec3{0, 1.1f, 0};
            float d = Length(chest - ex.pos);
            if (IsAudioDeviceReady()) {
                float vol = ClampF(16.0f / (16.0f + d), 0.04f, 1.0f);
                sfx.Play(sfx.explosion, settings.volume * vol, 1.0f);
            }
            if (d < 13.0f) shakeAmp = std::max(shakeAmp, (1.0f - d / 13.0f) * 0.5f);
            PlayerEnt *me = LocalEnt();
            if (me && me->alive && d < kGrenadeSplashRadius && d > 0.01f) {
                float fall = 1.0f - d / kGrenadeSplashRadius;
                Vec3 push = (chest - ex.pos) / d;
                localBody.vel += push * (16.0f * fall) + Vec3{0, 9.0f * fall, 0};
            }
            break;
        }
        case Pkt::PickupSync: {
            PickupSyncMsg ps;
            if (!ParsePickupSync(msg.data, ps)) break;
            if (ps.available && !sniperAvailable && !hasSniper)
                AddToast("The sniper is back at the centre!", 0);
            sniperAvailable = ps.available;
            break;
        }
        case Pkt::HealthPickup: {
            HealthPickupMsg hp;
            if (!ParseHealthPickup(msg.data, hp)) break;
            if (hp.action == 0) healthPickupsFx[hp.id] = hp.pos;
            else healthPickupsFx.erase(hp.id);
            break;
        }
        case Pkt::ArmorPickup: {
            ArmorPickupMsg ap;
            if (!ParseArmorPickup(msg.data, ap)) break;
            if (ap.action == 0) armorPickupsFx[ap.id] = ap.pos;
            else armorPickupsFx.erase(ap.id);
            break;
        }
        case Pkt::ArmorSync: {
            ArmorMsg am;
            if (!ParseArmorSync(msg.data, am)) break;
            if (PlayerEnt *e = EntOf(am.id)) {
                bool gained = am.armor > e->armor;
                e->armor = am.armor;
                if (am.id == localId && gained && am.armor > 0)
                    AddToast("Armor picked up!", 1);
            }
            break;
        }
        case Pkt::WeaponSync: {
            WeaponSyncMsg ws;
            if (!ParseWeaponSync(msg.data, ws)) break;
            if (ws.weapon >= static_cast<uint8_t>(WeaponId::Count)) break;
            PlayerEnt *e = EntOf(ws.playerId);
            if (e) {
                e->weapon = static_cast<WeaponId>(ws.weapon);
                e->grenades = ws.specialAmmo;
            }
            if (ws.playerId == localId) {
                localGrenades = ws.specialAmmo;
                if (ws.weapon == static_cast<uint8_t>(WeaponId::Sniper) && !hasSniper) {
                    hasSniper = true;
                    SwitchWeapon(WeaponId::Sniper);
                    AddToast("Sniper acquired! Right-click to scope.", 1);
                    if (IsAudioDeviceReady()) sfx.Play(sfx.pickup, settings.volume, 1.0f);
                }
            }
            break;
        }
        default:
            break;
        }
    };

    // ---- Bot simulation (host only) ---------------------------------------------
    // Host: step remote clients from their queued inputs at a fixed 60 Hz
    // (the same cadence clients predict with), repeating the last input
    // across packet loss. Acked seq is reported back in PlayerState.
    auto SimulateRemoteClients = [&](float dt) {
        predHostAccum += dt;
        int steps = 0;
        while (predHostAccum >= kPredStep && steps < 5) {
            predHostAccum -= kPredStep;
            steps++;
            for (auto &kv : remoteInputs) {
                PlayerEnt *e = EntOf(kv.first);
                if (!e || !e->alive) continue;
                RemoteInputState &rst = kv.second;
                while (!rst.pending.empty() && rst.pending.begin()->first <= rst.lastApplied)
                    rst.pending.erase(rst.pending.begin());
                NetInputMsg cur;
                auto it0 = rst.acceptNextSeq ? rst.pending.begin() : rst.pending.end();
                auto it = rst.pending.find(rst.lastApplied + 1);
                if (rst.acceptNextSeq && it0 != rst.pending.end()) {
                    // First input after a respawn: adopt its seq as the base
                    // (the in-between seqs were never sent while dead).
                    cur = it0->second;
                    rst.pending.erase(it0);
                    rst.lastApplied = cur.seq;
                    rst.lastInput = cur;
                    rst.hasLast = true;
                    rst.acceptNextSeq = false;
                } else if (it != rst.pending.end()) {
                    cur = it->second;
                    rst.pending.erase(it);
                    rst.lastApplied = cur.seq;
                    rst.lastInput = cur;
                    rst.hasLast = true;
                } else if (rst.hasLast) {
                    cur = rst.lastInput; // loss: repeat (ack does not advance)
                } else {
                    continue;
                }
                e->body.yaw = cur.yaw;
                e->body.pitch = cur.pitch;
                e->netLean = cur.lean;
                rst.vehThr = cur.vehThr;
                rst.vehSteer = cur.vehSteer;
                rst.vehBrake = (cur.buttons & kInBrake) != 0;
                MoveInput mi;
                mi.wishDir = {cur.wishX, 0, cur.wishZ};
                mi.jump = (cur.buttons & kInJump) != 0;
                mi.crouch = (cur.buttons & kInCrouch) != 0;
                mi.speedMul = (cur.buttons & kInSprint) ? kSprintMul : 1.0f;
                mi.dodge = (cur.buttons & kInDodge) != 0;
                StepBody(e->body, mi, kPredStep, map);
            }
        }
        if (steps >= 5) predHostAccum = 0.0f;
    };

    // Client: send one predicted input (plus redundancy of the previous one).
    auto SendInput = [&](const InputRec &rec) {
        uint8_t buttons = 0;
        if (rec.in.jump) buttons |= kInJump;
        if (rec.in.crouch) buttons |= kInCrouch;
        if (rec.in.speedMul > 1.05f) buttons |= kInSprint;
        if (rec.in.dodge) buttons |= kInDodge;
        if (rec.vehBrake) buttons |= kInBrake;
        transport->SendToHost(MakeInput(rec.seq, rec.yaw, rec.pitch, rec.in.wishDir.x,
                                        rec.in.wishDir.z, buttons, rec.lean, rec.vehThr,
                                        rec.vehSteer));
    };

    auto SimulateBots = [&](float dt) {
        const float W = std::max(0.0f, map.halfSize - 24.0f);
        std::uniform_real_distribution<float> posDist(-W, W);
        std::uniform_real_distribution<float> coneDist(-1.0f, 1.0f);
        // Spatial hash of living ents (20 m cells) rebuilt each tick: vision
        // scans only visit neighbourhood cells instead of every ent, which is
        // what keeps 1024 bots affordable. Scans are also staggered (each bot
        // rescans ~every 0.18 s, phase-offset by id) and far-away bots batch
        // their physics at 1/3 rate with accumulated dt.
        const float cell = 20.0f;
        auto cellKey = [&](float px, float pz) -> long long {
            int cx = static_cast<int>(std::floor(px / cell));
            int cz = static_cast<int>(std::floor(pz / cell));
            return (static_cast<long long>(cx + 2048) << 32) |
                   static_cast<long long>(static_cast<uint32_t>(cz + 2048));
        };
        // --- Activation pass -----------------------------------------------
        // Real players go on a coarse 512 m grid. A bot whose nearest real
        // player is beyond kBotSleepRadius sleeps completely: no brain, no
        // physics, and it is not even inserted into the spatial hash below.
        // Any player within 512 m lies in the 3x3 cell neighbourhood (cells
        // are 512 m, sleep radius 450 m), so the test is exact. On the City
        // map with one player this skips >95% of 100k bots every tick.
        constexpr float kBotSleepRadius = 450.0f;
        constexpr float kPlayerCell = 512.0f;
        auto playerCellOf = [&](float px, float pz, int &cx, int &cz) {
            cx = static_cast<int>(std::floor(px / kPlayerCell));
            cz = static_cast<int>(std::floor(pz / kPlayerCell));
        };
        auto playerKeyOf = [&](int cx, int cz) -> long long {
            return (static_cast<long long>(cx + 8192) << 32) |
                   static_cast<long long>(static_cast<uint32_t>(cz + 8192));
        };
        std::unordered_map<long long, std::vector<Vec3>> playerCells;
        playerCells.reserve(64);
        for (auto &kv : ents) {
            PlayerEnt &e = kv.second;
            if (!e.isBot && e.alive) {
                Vec3 pp = e.id == localId ? localBody.pos : e.body.pos;
                int pcx, pcz;
                playerCellOf(pp.x, pp.z, pcx, pcz);
                playerCells[playerKeyOf(pcx, pcz)].push_back(pp);
            }
        }
        activeBotIds.clear();
        activeBrains.clear();
        for (BotBrain &brain : bots) {
            brain.awake = false;
            PlayerEnt *ent = EntOf(brain.id);
            if (!ent || !ent->alive) continue;
            int pcx, pcz;
            playerCellOf(ent->body.pos.x, ent->body.pos.z, pcx, pcz);
            float bestSq = 1e18f;
            for (int ox = -1; ox <= 1; ox++)
                for (int oz = -1; oz <= 1; oz++) {
                    auto pit = playerCells.find(playerKeyOf(pcx + ox, pcz + oz));
                    if (pit == playerCells.end()) continue;
                    for (const Vec3 &pp : pit->second)
                        bestSq = std::min(bestSq, LengthSq(ent->body.pos - pp));
                }
            brain.distToPlayerSq = bestSq;
            if (bestSq > kBotSleepRadius * kBotSleepRadius) {
                brain.simDt = 0.0f;   // wake up fresh (no giant dt jump)
                brain.scanTimer = 0.0f;
                continue;
            }
            brain.awake = true;
            activeBotIds.push_back(brain.id);
            activeBrains.push_back(&brain);
        }
        // Spatial hash: real players + awake bots only.
        std::unordered_map<long long, std::vector<PlayerEnt *>> cells;
        cells.reserve(activeBotIds.size() * 2 + 64);
        for (auto &kv : ents) {
            PlayerEnt &e = kv.second;
            if (!e.alive || e.isBot) continue;
            Vec3 ep = e.id == localId ? localBody.pos : e.body.pos;
            cells[cellKey(ep.x, ep.z)].push_back(&e);
        }
        for (uint32_t bid : activeBotIds) {
            PlayerEnt *e = EntOf(bid);
            if (e && e->alive) cells[cellKey(e->body.pos.x, e->body.pos.z)].push_back(e);
        }
        static int simFrame = 0;
        simFrame++;
        for (BotBrain &brain : bots) {
            if (!brain.awake) continue; // asleep: skipped entirely
            PlayerEnt *ent = EntOf(brain.id);
            if (!ent || !ent->alive) continue;
            brain.thinkTimer -= dt;
            brain.strafeTimer -= dt;
            brain.simDt += dt;
            if (brain.strafeTimer <= 0.0f) {
                brain.strafeTimer = 0.7f + static_cast<float>(rng() % 100) / 80.0f;
                brain.strafeDir = (rng() % 2) ? 1.0f : -1.0f;
            }
            // Distance tiers from the nearest real player (activation
            // pass): near bots tick every frame, mid-range every 3rd frame
            // with batched dt. Beyond the sleep radius bots never get here.
            {
                const int period = brain.distToPlayerSq > 300.0f * 300.0f ? 3 : 1;
                if (period > 1 && ((simFrame + static_cast<int>(brain.id % 7u)) % period) != 0) {
                    brain.scanTimer -= dt;
                    continue;
                }
            }
            float stepDt = brain.simDt;
            brain.simDt = 0.0f;

            // Staggered vision scan: nearest living opponent inside the cone
            // with line of sight, searched only in nearby cells (<= ~110 m).
            brain.scanTimer -= dt;
            if (brain.scanTimer <= 0.0f) {
                brain.scanTimer =
                    (0.16f + static_cast<float>(brain.id % 5u) * 0.008f) * brain.reactionMul;
                PlayerEnt *best = nullptr;
                float bestDist = 1e9f;
                Vec3 bp = ent->body.pos;
                int bcx = static_cast<int>(std::floor(bp.x / cell));
                int bcz = static_cast<int>(std::floor(bp.z / cell));
                for (int cx = bcx - 4; cx <= bcx + 4; cx++) {
                    for (int cz = bcz - 4; cz <= bcz + 4; cz++) {
                        auto it = cells.find(cellKey(cx * cell + cell * 0.5f, cz * cell + cell * 0.5f));
                        if (it == cells.end()) continue;
                        for (PlayerEnt *o : it->second) {
                            if (o->id == ent->id || !o->alive) continue;
                            if (o->id == localId && noTargetCheat) continue; // console cheat
                            Vec3 oPos = o->id == localId ? localBody.pos : o->body.pos;
                            float d = Length(oPos - bp);
                            if (d >= bestDist || d > 110.0f) continue;
                            if (!InFieldOfView(bp, ent->body.yaw, oPos, kBotHalfFovRad,
                                               kBotProximitySense))
                                continue;
                            Vec3 eye = ent->body.Eye();
                            Vec3 chest = oPos + Vec3{0, 1.25f, 0};
                            Vec3 to = chest - eye;
                            float dist = Length(to);
                            if (dist <= 0.001f) continue;
                            RayHit wh = RaycastMap(map, eye, Normalize(to), dist);
                            if (!wh.hit || wh.t > dist - 0.6f) {
                                best = o;
                                bestDist = d;
                            }
                        }
                    }
                }
                brain.targetId = best ? best->id : 0;
                brain.seesTarget = best != nullptr;
                if (best) {
                    brain.lastTargetPos = best->id == localId ? localBody.pos : best->body.pos;
                    brain.memoryTimer = 2.0f;
                }
            }
            if (!brain.seesTarget) brain.memoryTimer = std::max(0.0f, brain.memoryTimer - dt);
            PlayerEnt *target = brain.targetId ? EntOf(brain.targetId) : nullptr;
            if (target && !target->alive) {
                target = nullptr;
                brain.targetId = 0;
                brain.seesTarget = false;
            }
            bool visible = target != nullptr && brain.seesTarget;
            if (!visible) brain.burstLeft = brain.burstShots;

            MoveInput input;
            input.speedMul = 0.92f;
            if (visible) {
                Vec3 oPos = target->id == localId ? localBody.pos : target->body.pos;
                Vec3 toTarget = oPos - ent->body.pos;
                toTarget.y = 0.0f;
                float dist = Length(toTarget);
                Vec3 fwd = dist > 0.01f ? toTarget / dist : ForwardFromYawPitch(ent->body.yaw, 0);
                float desiredYaw = std::atan2(fwd.x, -fwd.z);
                ent->body.yaw = AngleDamp(ent->body.yaw, desiredYaw, 9.0f, dt);
                ent->body.pitch = AngleDamp(ent->body.pitch, 0.0f, 6.0f, dt);
                Vec3 right = RightFromYaw(ent->body.yaw);
                Vec3 wish = right * brain.strafeDir * 0.75f;
                if (dist > 11.0f) wish += fwd * 0.7f;
                else if (dist < 4.0f) wish -= fwd * 0.5f;
                input.wishDir = wish;
                brain.fireTimer -= dt;
                if (brain.fireTimer <= 0.0f && dist < 42.0f) {
                    if (--brain.burstLeft <= 0) {
                        brain.burstLeft = brain.burstShots;
                        brain.fireTimer = (0.55f + static_cast<float>(rng() % 100) / 140.0f) *
                                          brain.fireMul * brain.burstPauseMul;
                    } else {
                        brain.fireTimer = 0.115f; // intra-burst (M4 cyclic)
                    }
                    brain.seq++;
                    Vec3 eye = ent->body.Eye();
                    Vec3 chest = oPos + Vec3{0, 1.25f, 0};
                    Vec3 aim = Normalize(chest - eye);
                    float err = ClampF(dist * 0.0016f, 0.010f, 0.055f) * brain.aimErrMul;
                    aim = Normalize(aim + Vec3{coneDist(rng) * err, coneDist(rng) * err * 0.6f,
                                               coneDist(rng) * err});
                    hostValidateShot(ent->id, eye, aim, brain.seq, WeaponId::M4);
                }
            } else {
                if (brain.memoryTimer > 0.0f) brain.waypoint = brain.lastTargetPos; // hunt last seen/heard
                Vec3 delta = brain.waypoint - ent->body.pos;
                float wpDist = std::sqrt(delta.x * delta.x + delta.z * delta.z);
                if (brain.thinkTimer <= 0.0f || wpDist < 2.0f) {
                    brain.thinkTimer = 3.0f + static_cast<float>(rng() % 100) / 25.0f;
                    brain.waypoint = {posDist(rng), 0.0f, posDist(rng)};
                }
                Vec3 to = brain.waypoint - ent->body.pos;
                to.y = 0.0f;
                if (Length(to) > 0.05f) {
                    input.wishDir = Normalize(to);
                    float desiredYaw = std::atan2(input.wishDir.x, -input.wishDir.z);
                    ent->body.yaw = AngleDamp(ent->body.yaw, desiredYaw, 6.0f, dt);
                }
                float hSpeed = std::sqrt(ent->body.vel.x * ent->body.vel.x +
                                         ent->body.vel.z * ent->body.vel.z);
                if (ent->body.grounded && hSpeed < 0.6f && Length(input.wishDir) > 0.1f &&
                    (rng() % 10) == 0) {
                    input.jump = true;
                }
            }
            StepBody(ent->body, input, stepDt, map);
        }
    };

    // ---- Developer console commands (toggle with `) ----------------------------
    auto ExecConsole = [&](const std::string &input) {
        auto trim = [](const std::string &s) {
            size_t b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return std::string();
            size_t e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        };
        std::string line = trim(input);
        if (line.empty()) return;
        std::string cmd = line, arg;
        size_t sp = line.find(' ');
        if (sp != std::string::npos) {
            cmd = line.substr(0, sp);
            arg = trim(line.substr(sp + 1));
        }
        for (char &ch : cmd) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        auto parseOnOff = [&](bool cur) {
            if (arg.empty()) return !cur;
            if (arg == "on" || arg == "1" || arg == "true" || arg == "enable") return true;
            if (arg == "off" || arg == "0" || arg == "false" || arg == "disable") return false;
            return !cur;
        };
        // Weapon token for the viewmodel commands ("m4", "pistol", ...); -1 = bad.
        auto parseVmWeapon = [&](const std::string &tok) -> int {
            std::string t = tok;
            for (char &ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            for (int i = 0; i < static_cast<int>(WeaponId::Count); i++)
                if (t == vmWeaponNames[i]) return i;
            return -1;
        };
        auto parseFloats = [&](const std::string &s, float *out, int max) -> int {
            const char *p = s.c_str();
            int n = 0;
            while (*p && n < max) {
                char *end = nullptr;
                float v = std::strtof(p, &end);
                if (end == p) break;
                out[n++] = v;
                p = end;
            }
            return n;
        };
        auto vmTuneLine = [&]() {
            const size_t i = static_cast<size_t>(localWeapon);
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "%s vm tune: offset (%.2f %.2f %.2f) yaw %.1f pitch %.1f roll %.1f scale %.2f",
                          vmWeaponLabels[i], settings.vmOffX[i], settings.vmOffY[i],
                          settings.vmOffZ[i], settings.vmYaw[i], settings.vmPitch[i],
                          settings.vmRoll[i], settings.vmScale[i]);
            AddConsoleLine(buf, 1);
        };
        auto hostOnly = [&]() {
            AddConsoleLine("'" + cmd + "' requires host/offline (you are a client).", 3);
        };

        if (cmd == "help") {
            AddConsoleLine("Commands (` or Esc closes, Up/Down = history):");
            AddConsoleLine("  noclip [on|off]   fly through walls (Space up, Ctrl down)");
            AddConsoleLine("  god [on|off]      invulnerable (host/offline)");
            AddConsoleLine("  notarget [on|off] bots ignore you (host/offline)");
            AddConsoleLine("  give sniper       sniper (auto-equipped, host/offline)");
            AddConsoleLine("  give ammo         refill all weapons + 3 grenades (host/offline)");
            AddConsoleLine("  heal              full health / respawn if dead (host/offline)");
            AddConsoleLine("  kill              suicide (host/offline)");
            AddConsoleLine("  addbot [n]        add n bots (host/offline)");
            AddConsoleLine("  spawnvehicle      spawn a car behind you (host/offline)");
            AddConsoleLine("  showfps [on|off]  toggle the FPS overlay");
            AddConsoleLine("  vsync [on|off]    vertical sync (restart to apply)");
            AddConsoleLine("  viewmodel         FBX viewmodel status (ufbx)");
            AddConsoleLine("  loadviewmodel <m4|pistol|knife|sniper|grenade> <path.fbx>");
            AddConsoleLine("  unloadviewmodel <weapon|all>  back to box viewmodel");
            AddConsoleLine("  vm_anim / vm_play <name>      list / play FBX animations");
            AddConsoleLine("  vm_offset/vm_rotate/vm_scale/vm_reset  tune FBX placement (current weapon)");
            AddConsoleLine("  vmtune [weapon]     interactive viewmodel tuner (windows, sliders, anims)");
            AddConsoleLine("  vm_setanim <action> <stack|auto>  set the animation for an action");
            AddConsoleLine("  vmdumpanim          dump FBX animation names/durations to anim_dump.txt");
          AddConsoleLine("  botskill <level>  novice|average|veteran|elite (host)");
            AddConsoleLine("  map / version / echo <text> / clear");
        } else if (cmd == "clear") {
            consoleLog.clear();
        } else if (cmd == "echo") {
            AddConsoleLine(arg);
        } else if (cmd == "noclip") {
            localBody.noclip = parseOnOff(localBody.noclip);
            AddConsoleLine(std::string("Noclip ") + (localBody.noclip ? "ON" : "OFF"),
                           localBody.noclip ? 1 : 0);
        } else if (cmd == "god") {
            if (!isHost) { hostOnly(); }
            else if (PlayerEnt *me = LocalEnt()) {
                godMode = parseOnOff(godMode);
                me->god = godMode;
                AddConsoleLine(std::string("God mode ") + (godMode ? "ON - invulnerable" : "OFF"),
                               godMode ? 1 : 0);
            } else AddConsoleLine("No local player yet.", 3);
        } else if (cmd == "notarget") {
            if (!isHost) { hostOnly(); }
            else {
                noTargetCheat = parseOnOff(noTargetCheat);
                AddConsoleLine(std::string("Bots ignore you: ") + (noTargetCheat ? "ON" : "OFF"),
                               noTargetCheat ? 1 : 0);
            }
        } else if (cmd == "give") {
            if (!isHost) { hostOnly(); }
            else if (PlayerEnt *me = LocalEnt()) {
                if (arg == "sniper") {
                    hasSniper = true;
                    SwitchWeapon(WeaponId::Sniper);
                    AddConsoleLine("Sniper acquired (right-click to scope).", 1);
                } else if (arg == "ammo") {
                    weaponAmmo[static_cast<size_t>(WeaponId::M4)] = WeaponDefOf(WeaponId::M4).magSize;
                    weaponAmmo[static_cast<size_t>(WeaponId::Pistol)] =
                        WeaponDefOf(WeaponId::Pistol).magSize;
                    weaponAmmo[static_cast<size_t>(WeaponId::Sniper)] =
                        WeaponDefOf(WeaponId::Sniper).magSize;
                    me->grenades = std::min(99, me->grenades + 3);
                    localGrenades = me->grenades;
                    reloadTimer = 0.0f;
                    if (!offline)
                        transport->Broadcast(MakeWeaponSync(
                            localId, static_cast<uint8_t>(me->weapon),
                            static_cast<uint8_t>(std::min(me->grenades, 255))));
                    AddConsoleLine("Ammo refilled.", 1);
                } else {
                    AddConsoleLine("Usage: give sniper | give ammo", 2);
                }
            } else AddConsoleLine("No local player yet.", 3);
        } else if (cmd == "heal") {
            if (!isHost) { hostOnly(); }
            else if (PlayerEnt *me = LocalEnt()) {
                if (!me->alive) {
                    hostRespawnEnt(localId, PickSpawnFor(localId));
                    AddConsoleLine("Respawned.", 1);
                } else {
                    me->health = 100;
                    if (!offline) BroadcastHealthSync(*me);
                    AddConsoleLine("Healed to full.", 1);
                }
            } else AddConsoleLine("No local player yet.", 3);
        } else if (cmd == "kill") {
            if (!isHost) { hostOnly(); }
            else if (PlayerEnt *me = LocalEnt()) {
                if (me->god) AddConsoleLine("God mode blocks suicide - turn god off first.", 2);
                else {
                    applyDamageHost(me, localId, 100000, 0, 255, 0);
                    AddConsoleLine("RIP.", 2);
                }
            } else AddConsoleLine("No local player yet.", 3);
        } else if (cmd == "botskill") {
            if (!isHost) { hostOnly(); }
            else {
                int level = -1;
                if (arg == "novice") level = 0;
                else if (arg == "average") level = 1;
                else if (arg == "veteran") level = 2;
                else if (arg == "elite") level = 3;
                else if (!arg.empty() && std::isdigit(static_cast<unsigned char>(arg[0])))
                    level = std::atoi(arg.c_str());
                if (level < 0 || level >= kBotSkillCount) {
                    AddConsoleLine(std::string("Bot skill: ") +
                                       BotSkillPresetOf(settings.botSkill).name +
                                       " (usage: botskill novice|average|veteran|elite)",
                                   1);
                } else {
                    settings.botSkill = level;
                    settings.Save();
                    for (BotBrain &b : bots) ApplyBotSkill(b, level);
                    AddConsoleLine(std::string("Bot skill set to ") +
                                       BotSkillPresetOf(level).name + ".",
                                   1);
                }
            }
        } else if (cmd == "addbot") {
            if (!isHost) { hostOnly(); }
            else {
                int n = 1;
                if (!arg.empty()) {
                    int v = std::atoi(arg.c_str());
                    if (v >= 1) n = v;
                }
                n = std::min(n, static_cast<int>(kMaxBots));
                int added = 0;
                while (added < n && bots.size() < kMaxBots) {
                    uint32_t slot = nextBotSlot++;
                    while (EntOf(kBotIdBase + slot)) slot = nextBotSlot++;
                    CreateBot(static_cast<int>(slot));
                    added++;
                    if (!offline) {
                        if (PlayerEnt *b = EntOf(kBotIdBase + slot)) BroadcastHealthSync(*b);
                    }
                }
                if (added > 0 && !offline)
                    transport->SetAdvertisedPlayers(RealPlayerCount(), kMaxPlayers);
                AddConsoleLine("Added " + std::to_string(added) + " bot(s). Bots: " +
                                   std::to_string(bots.size()) + "/" +
                                   std::to_string(kMaxBots) + ".",
                               added > 0 ? 1 : 2);
            }
        } else if (cmd == "spawnvehicle" || cmd == "vehicle") {
            if (!isHost) { hostOnly(); }
            else if (!LocalEnt() || !LocalEnt()->alive) {
                AddConsoleLine("You must be alive to spawn a vehicle.", 3);
            } else if (vehicles.size() >= 250) {
                AddConsoleLine("Vehicle limit reached (250).", 3);
            } else {
                Vec3 fwd{std::sin(localBody.yaw), 0.0f, -std::cos(localBody.yaw)};
                Vec3 right = RightFromYaw(localBody.yaw);
                Vehicle v;
                v.id = static_cast<uint8_t>(vehicles.size());
                v.yaw = localBody.yaw;
                v.colorIdx = static_cast<uint8_t>(rng() % 6);
                bool placed = false;
                const float lateral[3] = {0.0f, -3.0f, 3.0f};
                for (float lat : lateral) {
                    Vec3 cand = localBody.pos - fwd * 5.0f + right * lat;
                    cand.y = GroundTopAt(map, cand.x, cand.z, kVehicleHalf, localBody.pos.y);
                    if (!BodyCollides(map, {cand.x, cand.y + 0.1f, cand.z}, 1.4f)) {
                        v.pos = cand;
                        placed = true;
                        break;
                    }
                }
                if (!placed) {
                    AddConsoleLine("No room behind you for a vehicle.", 3);
                } else {
                    v.renderPos = v.pos;
                    v.renderYaw = v.yaw;
                    vehicles.push_back(v);
                    if (!offline) BroadcastVehicle(vehicles.back());
                    AddConsoleLine("Vehicle spawned behind you (id " +
                                       std::to_string(static_cast<int>(v.id)) + ").", 1);
                }
            }
        } else if (cmd == "showfps") {
            showFps = parseOnOff(showFps);
            AddConsoleLine(std::string("FPS overlay ") + (showFps ? "on." : "off."), 1);
        } else if (cmd == "vsync") {
            settings.vsync = parseOnOff(settings.vsync);
            settings.Save();
            AddConsoleLine(std::string("VSync ") + (settings.vsync ? "on" : "off") +
                               " saved - restart the game to apply.", 1);
        } else if (cmd == "viewmodel" || cmd == "viewmodels") {
            bool any = false;
            for (int i = 0; i < static_cast<int>(WeaponId::Count); i++) {
                FbxViewmodel &vm = viewmodels[i];
                if (vm.ready) {
                    any = true;
                    std::string line = std::string(vmWeaponLabels[i]) + ": " + vm.path + " (" +
                                       VmInfoString(vm) + ", " + vm.player.StateName();
                    if (vm.player.anim >= 0 &&
                        vm.player.anim < static_cast<int>(vm.model.animations.size()))
                        line += ", '" + vm.model.animations[static_cast<size_t>(vm.player.anim)].name + "'";
                    line += ")";
                    AddConsoleLine(line, 1);
                } else {
                    AddConsoleLine(std::string(vmWeaponLabels[i]) + ": box viewmodel (no FBX)", 0);
                }
            }
            if (!any)
                AddConsoleLine("Drop .fbx files in assets/models/viewmodels/ or use: loadviewmodel <weapon> <path.fbx>", 2);
            vmTuneLine();
        } else if (cmd == "loadviewmodel") {
            size_t sp2 = arg.find(' ');
            int wi = sp2 == std::string::npos ? -1 : parseVmWeapon(arg.substr(0, sp2));
            if (wi < 0 || sp2 + 1 >= arg.size()) {
                AddConsoleLine("Usage: loadviewmodel <m4|pistol|katana|rpg> <path.fbx>", 2);
            } else {
                std::string p = arg.substr(sp2 + 1);
                size_t b = p.find_first_not_of(" \t");
                if (b != std::string::npos) p = p.substr(b);
                VmLoadFor(static_cast<WeaponId>(wi), p, true);
            }
        } else if (cmd == "unloadviewmodel") {
            if (arg == "all") {
                for (int i = 0; i < static_cast<int>(WeaponId::Count); i++) {
                    UnloadFbxViewmodel(viewmodels[i]);
                                VmSetSettingsPath(i, "");
                }
                settings.Save();
                AddConsoleLine("All FBX viewmodels unloaded (built-in boxes restored).", 1);
            } else {
                int wi = parseVmWeapon(arg);
                if (wi < 0) {
                    AddConsoleLine("Usage: unloadviewmodel <m4|pistol|katana|rpg|all>", 2);
                } else {
                    UnloadFbxViewmodel(viewmodels[wi]);
                    VmSetSettingsPath(wi, "");
                    settings.Save();
                    AddConsoleLine(std::string("FBX viewmodel ") + vmWeaponLabels[wi] +
                                       " unloaded (built-in box restored; restart does not reload it).",
                                   1);
                }
            }
        } else if (cmd == "vm_anim") {
            FbxViewmodel &vm = viewmodels[static_cast<size_t>(localWeapon)];
            if (!vm.ready) {
                AddConsoleLine(std::string("No FBX loaded for ") + vmWeaponLabels[static_cast<int>(localWeapon)] +
                                   ". Use loadviewmodel first.",
                               2);
            } else if (vm.model.animations.empty()) {
                AddConsoleLine("That model has no animation stacks (bind pose only).", 2);
            } else {
                AddConsoleLine(std::string("Animations for ") + vmWeaponLabels[static_cast<int>(localWeapon)] + ":");
                for (size_t i = 0; i < vm.model.animations.size(); i++) {
                    const FbxAnimation &a = vm.model.animations[i];
                    FbxAnimKind kind = ClassifyFbxAnim(a.name);
                    const char *kindName = kind == FbxAnimKind::Idle    ? "idle"
                                           : kind == FbxAnimKind::Shoot   ? "shoot"
                                           : kind == FbxAnimKind::Reload  ? "reload"
                                           : kind == FbxAnimKind::Equip   ? "equip"
                                           : kind == FbxAnimKind::Swing   ? "swing"
                                           : kind == FbxAnimKind::Inspect ? "inspect"
                                                                          : "-";
                    char buf[256];
                    std::snprintf(buf, sizeof(buf), "  [%d] %s (%s, %.2fs)", static_cast<int>(i),
                                  a.name.c_str(), kindName,
                                  static_cast<float>(a.timeEnd - a.timeBegin));
                    AddConsoleLine(buf, 0);
                }
            }
        } else if (cmd == "vm_play") {
            FbxViewmodel &vm = viewmodels[static_cast<size_t>(localWeapon)];
            if (!vm.ready) {
                AddConsoleLine("No FBX loaded for the current weapon. Use loadviewmodel first.", 2);
            } else if (arg.empty()) {
                AddConsoleLine("Usage: vm_play <substring of animation name>", 2);
            } else {
                std::string needle = arg;
                for (char &ch : needle) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                int found = -1;
                for (size_t i = 0; i < vm.model.animations.size(); i++) {
                    std::string nm = vm.model.animations[i].name;
                    for (char &ch : nm) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    if (nm.find(needle) != std::string::npos) { found = static_cast<int>(i); break; }
                }
                if (found < 0) {
                    AddConsoleLine("No animation matching '" + arg + "'. Try vm_anim.", 3);
                } else {
                    vm.player.PlayOnce(vm.model, found);
                    AddConsoleLine("Playing '" + vm.model.animations[static_cast<size_t>(found)].name +
                                       "' once (then back to idle).",
                                   1);
                }
            }
        } else if (cmd == "vm_offset") {
            float v[3] = {0, 0, 0};
            int n = parseFloats(arg, v, 3);
            const size_t i = static_cast<size_t>(localWeapon);
            if (n == 3) {
                auto cl = [](float x) { return std::max(-2.0f, std::min(2.0f, x)); };
                settings.vmOffX[i] = cl(v[0]);
                settings.vmOffY[i] = cl(v[1]);
                settings.vmOffZ[i] = cl(v[2]);
                settings.Save();
            }
            vmTuneLine();
        } else if (cmd == "vm_rotate") {
            float v[3] = {0, 0, 0};
            int n = parseFloats(arg, v, 3);
            const size_t i = static_cast<size_t>(localWeapon);
            if (n == 3) {
                auto cl = [](float x) { return std::max(-360.0f, std::min(360.0f, x)); };
                settings.vmYaw[i] = cl(v[0]);
                settings.vmPitch[i] = cl(v[1]);
                settings.vmRoll[i] = cl(v[2]);
                settings.Save();
            }
            vmTuneLine();
        } else if (cmd == "vm_scale") {
            float v[1] = {0};
            int n = parseFloats(arg, v, 1);
            const size_t i = static_cast<size_t>(localWeapon);
            if (n == 1 && v[0] > 0.0f) {
                settings.vmScale[i] = std::max(0.01f, std::min(10.0f, v[0]));
                settings.Save();
            }
            vmTuneLine();
        } else if (cmd == "vm_reset") {
            const size_t i = static_cast<size_t>(localWeapon);
            settings.vmOffX[i] = settings.vmOffY[i] = settings.vmOffZ[i] = 0.0f;
            settings.vmYaw[i] = settings.vmPitch[i] = settings.vmRoll[i] = 0.0f;
            settings.vmScale[i] = 1.0f;
            settings.Save();
            AddConsoleLine(std::string("Viewmodel tune reset for ") + vmWeaponLabels[i] + ".", 1);
            vmTuneLine();
        } else if (cmd == "vmdumpanim") {
            // Dump every loaded stack: name, duration and action assignment.
            // Written to anim_dump.txt so timings can be reviewed/uploaded.
            auto KindName = [](FbxAnimKind k) -> const char * {
                switch (k) {
                case FbxAnimKind::Idle: return "idle";
                case FbxAnimKind::Shoot: return "shoot";
                case FbxAnimKind::Ads: return "ads";
                case FbxAnimKind::AdsShoot: return "adsfire";
                case FbxAnimKind::Reload: return "reload";
                case FbxAnimKind::Equip: return "equip";
                case FbxAnimKind::Holster: return "holster";
                case FbxAnimKind::Swing: return "melee";
                case FbxAnimKind::Throw: return "throw";
                case FbxAnimKind::Walk: return "walk";
                case FbxAnimKind::Run: return "run";
                case FbxAnimKind::Jump: return "jump";
                default: return "-";
                }
            };
            std::string out;
            char line[320];
            int totalStacks = 0;
            for (int wi = 0; wi < 5; wi++) {
                WeaponId w = static_cast<WeaponId>(wi);
                const FbxViewmodel &vm = viewmodels[wi];
                if (!vm.ready) {
                    out += std::string(vmWeaponLabels[wi]) + ": no FBX model\n";
                    continue;
                }
                std::snprintf(line, sizeof(line),
                              "== %s (%s) %zu stacks | reload %.2fs shoot %.2fs equip %.2fs swing %.2fs throw %.2fs ==\n",
                              vmWeaponLabels[wi], vm.path.c_str(), vm.model.animations.size(),
                              ReloadTimeFor(w), VmAnimDuration(w, FbxAnimKind::Shoot),
                              VmAnimDuration(w, FbxAnimKind::Equip),
                              VmAnimDuration(w, FbxAnimKind::Swing),
                              VmAnimDuration(w, FbxAnimKind::Throw));
                out += line;
                for (size_t si = 0; si < vm.model.animations.size(); si++) {
                    const FbxAnimation &a = vm.model.animations[si];
                    float d = (a.framerate > 0.0f && a.numFrames > 1)
                                  ? (a.numFrames - 1) / a.framerate
                                  : static_cast<float>(a.timeEnd - a.timeBegin);
                    std::string assigned;
                    for (int ai = 0; ai < 12; ai++) {
                        if (vm.player.AnimFor(kVmAnimActions[ai].kind) == static_cast<int>(si)) {
                            if (!assigned.empty()) assigned += ",";
                            assigned += kVmAnimActions[ai].key;
                            if (!settings.vmAnim[wi][ai].empty()) assigned += "*";
                        }
                    }
                    std::snprintf(line, sizeof(line),
                                  "  [%2d] %-28s %5.2fs frames=%d fps=%.1f class=%-8s usedBy=%s\n",
                                  static_cast<int>(si), a.name.c_str(), d, a.numFrames, a.framerate,
                                  KindName(ClassifyFbxAnim(a.name)),
                                  assigned.empty() ? "-" : assigned.c_str());
                    out += line;
                    totalStacks++;
                    if (totalStacks <= 40) AddConsoleLine(line, 0);
                }
            }
            {
                std::ofstream dumpFile("anim_dump.txt");
                if (dumpFile) dumpFile << out;
            }
            AddConsoleLine("Wrote anim_dump.txt (" + std::to_string(totalStacks) +
                               " stacks). Upload that file to tune timings! (* = manual override)",
                           1);
        } else if (cmd == "vm_setanim") {
            // vm_setanim <action> <stack name...> | auto   (current weapon)
            const size_t sp = arg.find(' ');
            std::string actTok = sp == std::string::npos ? arg : arg.substr(0, sp);
            std::string stack = sp == std::string::npos ? "" : arg.substr(sp + 1);
            while (!stack.empty() && stack[0] == ' ') stack.erase(stack.begin());
            for (char &c : actTok) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            int act = -1;
            for (int a = 0; a < 12 && act < 0; a++)
                if (actTok == kVmAnimActions[a].key) act = a;
            if (act < 0 && actTok == "fire") act = 1;
            if (act < 0 && actTok == "draw") act = 5;
            if (act < 0 && (actTok == "swing" || actTok == "attack")) act = 7;
            if (act < 0) {
                AddConsoleLine("Usage: vm_setanim <idle|shoot|ads|adsfire|reload|equip|"
                               "holster|melee|throw|walk|run|jump> <stack name|auto>", 2);
            } else {
                const size_t wi = static_cast<size_t>(localWeapon);
                settings.vmAnim[wi][act] = (stack == "auto") ? "" : stack;
                settings.Save();
                ApplyVmAnimOverrides(localWeapon);
                FbxViewmodel &vm = viewmodels[wi];
                int cur = vm.ready ? vm.player.AnimFor(kVmAnimActions[act].kind) : -1;
                AddConsoleLine(std::string(vmWeaponLabels[wi]) + " " + kVmAnimActions[act].label +
                                   " -> " +
                                   (cur >= 0 ? vm.model.animations[static_cast<size_t>(cur)].name
                                             : "(none - no such stack?)"),
                               1);
                if (act == 0 && vm.ready) vm.player.PlayIdle(vm.model);
            }
        } else if (cmd == "vmtune") {
            if (arg == "off") {
                CloseVmTuner();
                AddConsoleLine("Viewmodel tuner closed (tune saved).", 1);
            } else {
                WeaponId w = localWeapon;
                bool okarg = true;
                if (!arg.empty()) {
                    int wi = parseVmWeapon(arg);
                    if (wi >= 0) w = static_cast<WeaponId>(wi);
                    else okarg = false;
                }
                if (okarg) {
                    OpenVmTuner(w);
                    AddConsoleLine(std::string("Viewmodel tuner open for ") +
                                       vmWeaponLabels[static_cast<size_t>(w)] +
                                       " (Esc or Done saves + closes).",
                                   1);
                } else {
                    AddConsoleLine("Usage: vmtune [m4|pistol|knife|sniper|grenade|off]", 2);
                }
            }
        } else if (cmd == "map") {
            AddConsoleLine(std::string("Map: ") + map.name + " (" +
                               std::to_string(static_cast<int>(map.halfSize * 2.0f)) + "x" +
                               std::to_string(static_cast<int>(map.halfSize * 2.0f)) + " m island).");
        } else if (cmd == "version") {
            AddConsoleLine("BLOCKYARD 3D - protocol v" + std::to_string(kProtocolVersion) +
                           ", backend " + transport->BackendName() +
                           (isHost ? ", host" : ", client") + (offline ? " (offline)" : ""));
        } else {
            AddConsoleLine("Unknown command '" + cmd + "'. Type 'help'.", 3);
        }
    };

    // ---- CLI convenience starts ---------------------------------------------------
    if (cli.offline) {
        StartOffline(settings.bots);
#if defined(PLATFORM_ANDROID)
    } else if (!androidAutoStarted) {
        // Android build: offline with bots and on-screen controls.
        androidAutoStarted = true;
        touchMode = true;
        StartOffline(settings.bots);
#endif
    } else if (cli.host) {
        std::string err;
        StartHostGame(displayName + "'s server", settings.bots, err);
        if (!err.empty() && state == AppState::Menu) {
            statusLine = err;
            AddToast(err, 3);
        }
    } else if (!cli.connect.empty()) {
        DiscoveredServer s;
        s.address = cli.connect;
        s.name = "Manual server";
        std::string err;
        if (!StartClientGame(s, err) && !err.empty()) {
            statusLine = err;
            AddToast(err, 3);
        }
    }

    // ---- Main loop ------------------------------------------------------------------
    while (!wantQuit && !WindowShouldClose()) {
        float dtRaw = GetFrameTime();
        float dt = std::min(dtRaw, 0.05f);
        now += dt;
        orbitAngle += dt * 0.07f;

        transport->Poll();

        // Steam rich-presence join requests while in the menu.
        if (state == AppState::Menu) {
            uint64_t pendingLobby = transport->TakePendingJoinLobby();
            if (pendingLobby && steamActive) {
                DiscoveredServer s;
                s.lobbyId = pendingLobby;
                s.address = std::to_string(pendingLobby);
                s.viaSteam = true;
                s.name = "Steam lobby";
                std::string err;
                StartClientGame(s, err);
                if (!err.empty()) {
                    statusLine = err;
                    AddToast(err, 3);
                }
            }
        }

        // Drain network messages in session states.
        if (state == AppState::Connecting || state == AppState::InGame ||
            state == AppState::Paused) {
            if (!offline) {
                for (auto &msg : transport->DrainReceived()) HandleMessage(msg);
            }
        } else {
            transport->DrainReceived(); // discard anything stale in menus
        }

        // Client handshake: (re)send Hello until the host assigns us an id.
        if (state == AppState::Connecting) {
            helloTimer -= dt;
            if (helloTimer <= 0.0) {
                helloTimer = 0.5;
                transport->SendToHost(MakeHello(displayName));
            }
        }

        bool inGame = (state == AppState::InGame || state == AppState::Paused);
        bool paused = (state == AppState::Paused);
        PlayerEnt *localEnt = LocalEnt();
        bool localAlive = localEnt ? (localEnt->alive && localEnt->health > 0) : false;

        // ---- Developer console toggle + typing ----
        if (!chatting && (state == AppState::InGame || state == AppState::Paused)) {
            bool justToggled = false;
            if (IsKeyPressed(KEY_GRAVE)) {
                SetConsoleOpen(!consoleOpen);
                justToggled = true;
            }
            if (consoleOpen && !justToggled) {
                int c = GetCharPressed();
                while (c > 0) {
                    if (c >= 32 && c < 127 && consoleLen < 120) {
                        consoleBuf[consoleLen++] = static_cast<char>(c);
                        consoleBuf[consoleLen] = '\0';
                    }
                    c = GetCharPressed();
                }
                if (IsKeyPressed(KEY_BACKSPACE) && consoleLen > 0) consoleBuf[--consoleLen] = '\0';
                auto loadHistory = [&](int idx) {
                    const std::string &h = consoleHistory[static_cast<size_t>(idx)];
                    std::strncpy(consoleBuf, h.c_str(), sizeof(consoleBuf) - 1);
                    consoleBuf[sizeof(consoleBuf) - 1] = '\0';
                    consoleLen = static_cast<int>(std::strlen(consoleBuf));
                };
                if (IsKeyPressed(KEY_UP) && !consoleHistory.empty()) {
                    if (consoleHistoryIdx < 0)
                        consoleHistoryIdx = static_cast<int>(consoleHistory.size()) - 1;
                    else if (consoleHistoryIdx > 0)
                        consoleHistoryIdx--;
                    loadHistory(consoleHistoryIdx);
                }
                if (IsKeyPressed(KEY_DOWN) && consoleHistoryIdx >= 0) {
                    consoleHistoryIdx++;
                    if (consoleHistoryIdx >= static_cast<int>(consoleHistory.size())) {
                        consoleHistoryIdx = static_cast<int>(consoleHistory.size());
                        consoleLen = 0;
                        consoleBuf[0] = '\0';
                    } else {
                        loadHistory(consoleHistoryIdx);
                    }
                }
                if (IsKeyPressed(KEY_ENTER)) {
                    std::string cmdLine = consoleBuf;
                    if (!cmdLine.empty() &&
                        (consoleHistory.empty() || consoleHistory.back() != cmdLine))
                        consoleHistory.push_back(cmdLine);
                    consoleHistoryIdx = static_cast<int>(consoleHistory.size());
                    ExecConsole(cmdLine);
                    consoleLen = 0;
                    consoleBuf[0] = '\0';
                }
            }
        }

        // ---- Pause toggling ----
        if (state == AppState::InGame && vmTunerOpen && IsKeyPressed(KEY_ESCAPE)) {
            CloseVmTuner(); // Esc closes the tuner first, not pause
        } else if (state == AppState::InGame && IsKeyPressed(KEY_ESCAPE) && consoleOpen) {
            SetConsoleOpen(false); // Esc closes the console first, not pause
        } else if (state == AppState::InGame && IsKeyPressed(KEY_ESCAPE) && !chatting) {
            state = AppState::Paused;
            EnableCursor();
        } else if (state == AppState::Paused && IsKeyPressed(KEY_ESCAPE)) {
            state = AppState::InGame;
            DisableCursor();
        } else if (state == AppState::Connecting && IsKeyPressed(KEY_ESCAPE)) {
            DisconnectToMenu("Connection cancelled.");
        }

        // ---- Host bookkeeping (runs even while paused so the match lives on) ----
        if (inGame && isHost && localEnt) {
            // Sync own ent with the local body.
            localEnt->body = localBody;
            localEnt->netLean = static_cast<int8_t>(std::lround(ClampF(leanVal, -1.0f, 1.0f) * 100.0f));
            localEnt->leanVal = leanVal;
            localEnt->renderPos = localBody.pos;
            localEnt->renderYaw = localBody.yaw;

            if (!paused) {
                if (!offline) SimulateRemoteClients(dt);
                SimulateBots(dt);
                // Vehicles: step each with its driver's input (host player
                // keys, or the latest input packet for remote drivers).
                for (Vehicle &v : vehicles) {
                    if (v.driverId != 0) {
                        PlayerEnt *drv = EntOf(v.driverId);
                        if (!drv || !drv->alive) { v.driverId = 0; BroadcastVehicle(v); }
                    }
                    VehicleInput vi;
                    if (v.driverId == localId) {
                        vi.throttle = vehThrottle;
                        vi.steer = vehSteer;
                        vi.brake = (settings.jumpKey > 0 && IsKeyDown(settings.jumpKey));
                    } else if (v.driverId != 0) {
                        auto rit = remoteInputs.find(v.driverId);
                        if (rit != remoteInputs.end()) {
                            vi.throttle = static_cast<float>(rit->second.vehThr) / 127.0f;
                            vi.steer = static_cast<float>(rit->second.vehSteer) / 127.0f;
                            vi.brake = rit->second.vehBrake;
                        }
                    }
                    StepVehicle(v, vi, dt, map);
                    if (v.driverId == localId) {
                        localBody.pos = v.pos;
                        localBody.vel = VehicleForward(v.yaw) * v.speed;
                        localBody.grounded = true;
                        localBody.swimming = false;
                        localBody.crouch = false;
                        if (localEnt) localEnt->body = localBody;
                    }
                    // Push players out of the footprint; fast impacts ram.
                    // (Awake ents only: a parked car far from everyone has
                    // nobody nearby to push.)
                    ForEachActiveEnt([&](PlayerEnt &e) {
                        if (!e.alive || e.id == v.driverId || e.body.noclip) return true;
                        Vec3 d = e.body.pos - v.pos;
                        d.y = 0.0f;
                        if (LengthSq(d) > 2.4f * 2.4f) return true;
                        if (std::abs(e.body.pos.y - v.pos.y) > 1.6f) return true;
                        Vec3 push = LengthSq(d) > 0.001f ? Normalize(d) : Vec3{1, 0, 0};
                        e.body.pos.x = v.pos.x + push.x * 2.4f;
                        e.body.pos.z = v.pos.z + push.z * 2.4f;
                        if (e.id == localId) localBody.pos = e.body.pos;
                        if (std::abs(v.speed) > 8.0f && v.ramCooldown <= 0.0f) {
                            v.ramCooldown = 0.6f;
                            Vec3 fwd = VehicleForward(v.yaw);
                            e.body.vel += fwd * (v.speed * 0.7f) + Vec3{0, 5.0f, 0};
                            float dmg = 35.0f;
                            e.health -= dmg;
                            e.hitFlash = 0.25f;
                            if (v.driverId != 0) AddFeed(ents[v.driverId].name + " ran over " + e.name,
                                                         Color{255, 190, 120, 255});
                            if (e.health <= 0.0f) {
                                e.alive = false;
                                e.respawnAt = now + 3.0;
                                if (v.driverId != 0) {
                                    ents[v.driverId].kills++;
                                    AddFeed(ents[v.driverId].name + " splattered " + e.name,
                                            Color{255, 150, 110, 255});
                                }
                                BroadcastHealthSync(e);
                            } else {
                                BroadcastHealthSync(e);
                            }
                        }
                        return true;
                    });
                }
                if (now - lastVehicleSyncAt > 0.12) {
                    lastVehicleSyncAt = now;
                    for (const Vehicle &v : vehicles)
                        if (v.driverId != 0 || v.speed != 0.0f) BroadcastVehicle(v);
                }
                StepHostGrenades(dt);
                HostSniperPickupCheck();
                HostHealthCheck();
                HostArmorCheck();
            }

            // Respawn timers.
            for (auto &kv : ents) {
                PlayerEnt &e = kv.second;
                if (!e.alive && e.respawnAt > 0.0 && now >= e.respawnAt) {
                    Vec3 pos = PickSpawnFor(e.id);
                    hostRespawnEnt(e.id, pos);
                }
            }

            // Periodic state broadcast, interest-managed per client: each
            // peer only receives states for ents within 260 m of their player
            // (plus themselves). At 1024 bots this keeps per-client traffic
            // sustainable on a large map instead of a flat 20 pkt/s/ent flood.
            stateTimer -= dt;
            if (!offline && stateTimer <= 0.0) {
                stateTimer = kStateSendInterval;
                const float kInterest2 = 260.0f * 260.0f;
                for (auto &pr : peerToId) {
                    PlayerEnt *viewer = EntOf(pr.second);
                    if (!viewer) continue;
                    Vec3 vpos = viewer->body.pos;
                    // Awake bots + real players only: sleeping bots are
                    // beyond interest range of every viewer by definition.
                    ForEachActiveEnt([&](PlayerEnt &e) {
                        if (e.id != viewer->id && LengthSq(e.body.pos - vpos) > kInterest2) return true;
                        uint8_t flags = 0;
                        if (e.body.grounded) flags |= kStateGrounded;
                        if (e.body.crouch) flags |= kStateCrouch;
                        if (e.alive) flags |= kStateAlive;
                        if (e.body.swimming) flags |= kStateSwimming;
                        if (e.body.dodgeT > 0.0f) flags |= kStateDodge;
                        if (e.netLean < -25) flags |= kStateLeanL;
                        else if (e.netLean > 25) flags |= kStateLeanR;
                        transport->SendToPeer(pr.first, MakePlayerState(e.id, e.body.pos, e.body.vel,
                                                                        e.body.yaw, e.body.pitch, flags,
                                                                        AckSeqFor(e.id)));
                        return true;
                    });
                }
                for (auto &g : hostGrenades) {
                    if (g.alive) transport->Broadcast(MakeGrenadeState(g.ownerId, g.seq, g.pos, g.vel, true));
                }
                hostGrenades.erase(std::remove_if(hostGrenades.begin(), hostGrenades.end(),
                                                  [](const HostGrenade &g) { return !g.alive; }),
                                   hostGrenades.end());
            }

            // Sweep disconnected clients (steam close / LAN silence / explicit detection).
            sweepTimer -= dt;
            if (!offline && sweepTimer <= 0.0) {
                sweepTimer = 0.7f;
                auto peers = transport->ConnectedPeers();
                std::vector<uint32_t> toRemove;
                for (auto &kv : ents) {
                    PlayerEnt &e = kv.second;
                    if (e.id == localId || e.isBot || e.peer == 0) continue;
                    bool stillThere = std::find(peers.begin(), peers.end(), e.peer) != peers.end();
                    bool silent = (now - e.lastSeen) > 6.0;
                    if (!stillThere || silent) toRemove.push_back(e.id);
                }
                for (uint32_t id : toRemove) HandleHostLeave(id);
            }
        }

        // ---- Client bookkeeping ----
        if (state == AppState::InGame || state == AppState::Paused) {
            if (!isHost && !offline && welcomeReceived) {
                // Movement inputs are sent from the fixed-step sim below.
                pingTimer -= dt;
                if (pingTimer <= 0.0) {
                    pingTimer = 1.0f;
                    pingTicket++;
                    pingSentAt = now;
                    transport->SendToHost(MakePing(pingTicket));
                }
                // Host watchdog: no packets for a while means the host vanished.
                if (now - lastHostMsgAt > 6.0 && state == AppState::InGame) {
                    DisconnectToMenu("Lost connection to host.");
                }
            }
        }

        // Connecting timeout.
        if (state == AppState::Connecting && now - connectStart > 12.0) {
            DisconnectToMenu("Timed out connecting to server.");
        }

        // ---- Local player simulation ----
        if (state == AppState::InGame) {
            // Viewmodel tuner keys (player input is gated off while open).
            if (vmTunerOpen) {
                const size_t ti = static_cast<size_t>(vmTunerWeapon);
                bool changed = false;
                auto tNudge = [&](float &v, float d, float lo, float hi) {
                    v = std::max(lo, std::min(hi, v + d));
                    changed = true;
                };
                const float fast = IsKeyDown(KEY_LEFT_SHIFT) ? 5.0f : 1.0f;
                WeaponId before = vmTunerWeapon;
                if (IsKeyPressed(KEY_ONE)) vmTunerWeapon = WeaponId::M4;
                else if (IsKeyPressed(KEY_TWO)) vmTunerWeapon = WeaponId::Pistol;
                else if (IsKeyPressed(KEY_THREE)) vmTunerWeapon = WeaponId::Knife;
                else if (IsKeyPressed(KEY_FOUR)) vmTunerWeapon = WeaponId::Sniper;
                else if (IsKeyPressed(KEY_FIVE)) vmTunerWeapon = WeaponId::Grenade;
                else if (IsKeyPressed(KEY_TAB)) {
                    int nx = static_cast<int>(vmTunerWeapon) + 1;
                    if (nx >= static_cast<int>(WeaponId::Count)) nx = 0;
                    vmTunerWeapon = static_cast<WeaponId>(nx);
                }
                if (vmTunerWeapon != before) {
                    FbxViewmodel &tvm = viewmodels[static_cast<size_t>(vmTunerWeapon)];
                    if (tvm.ready) tvm.player.TriggerEquip(tvm.model);
                }
                const float od = 0.55f * dt * fast;   // offset speed (m/s)
                const float ad = 55.0f * dt * fast;   // angle speed (deg/s)
                if (IsKeyDown(KEY_RIGHT) || IsKeyDown(KEY_D)) tNudge(settings.vmOffX[ti], od, -2.0f, 2.0f);
                if (IsKeyDown(KEY_LEFT) || IsKeyDown(KEY_A)) tNudge(settings.vmOffX[ti], -od, -2.0f, 2.0f);
                if (IsKeyDown(KEY_UP)) tNudge(settings.vmOffY[ti], od, -2.0f, 2.0f);
                if (IsKeyDown(KEY_DOWN)) tNudge(settings.vmOffY[ti], -od, -2.0f, 2.0f);
                if (IsKeyDown(KEY_W)) tNudge(settings.vmOffZ[ti], od, -2.0f, 2.0f);
                if (IsKeyDown(KEY_S)) tNudge(settings.vmOffZ[ti], -od, -2.0f, 2.0f);
                if (IsKeyDown(KEY_R)) tNudge(settings.vmPitch[ti], ad, -360.0f, 360.0f);
                if (IsKeyDown(KEY_F)) tNudge(settings.vmPitch[ti], -ad, -360.0f, 360.0f);
                if (IsKeyDown(KEY_T)) tNudge(settings.vmYaw[ti], ad, -360.0f, 360.0f);
                if (IsKeyDown(KEY_G)) tNudge(settings.vmYaw[ti], -ad, -360.0f, 360.0f);
                if (IsKeyDown(KEY_X)) tNudge(settings.vmRoll[ti], ad, -360.0f, 360.0f);
                if (IsKeyDown(KEY_Z)) tNudge(settings.vmRoll[ti], -ad, -360.0f, 360.0f);
                if (IsKeyDown(KEY_EQUAL)) tNudge(settings.vmScale[ti], 0.6f * dt * fast, 0.05f, 5.0f);
                if (IsKeyDown(KEY_MINUS)) tNudge(settings.vmScale[ti], -0.6f * dt * fast, 0.05f, 5.0f);
                tunerSaveTimer -= dt;
                if (changed && tunerSaveTimer <= 0.0f) {
                    settings.Save();
                    tunerSaveTimer = 0.3f;
                }
                // Drag outside the windows orbits the model in place; the
                // wheel pulls the preview toward/away from the camera.
                Vector2 mp = GetMousePosition();
                auto overWin = [&](const TunerWin &win, float bodyH) {
                    float hh = win.folded ? 30.0f : 30.0f + bodyH;
                    return mp.x >= win.x && mp.x <= win.x + win.w && mp.y >= win.y &&
                           mp.y <= win.y + hh;
                };
                bool overPanel = overWin(tunerWinPos, kTunerBodyH) ||
                                 overWin(tunerAnimWin, kTunerAnimBodyH);
                if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && !overPanel) {
                    Vector2 md = GetMouseDelta();
                    tunerOrbitYaw -= md.x * 0.008f;
                    tunerOrbitPitch = std::max(-1.4f, std::min(1.4f, tunerOrbitPitch - md.y * 0.008f));
                }
                float twheel = GetMouseWheelMove();
                if (twheel != 0.0f)
                    tunerPull = std::max(-0.25f, std::min(1.2f, tunerPull - twheel * 0.08f));
            }
            // Mouse look. While driving, the mouse orbits the chase camera
            // around the car instead of turning the (seated) player.
            // Aim down sights (RMB): smooth blend, slower look while aimed.
            {
                bool wantAds = IsMouseButtonDown(MOUSE_BUTTON_RIGHT) && IsCursorHidden() &&
                               !consoleOpen && localAlive && drivingVehicle < 0 &&
                               localWeapon == WeaponId::Sniper; // only the sniper aims
                float adsTarget = wantAds ? 1.0f : 0.0f;
                adsAmount += (adsTarget - adsAmount) * (1.0f - std::exp(-11.0f * dt));
                if (adsAmount < 0.001f) adsAmount = 0.0f;
            }
            if (IsCursorHidden() && !consoleOpen) {
                Vector2 md = GetMouseDelta();
                float sensMul = 1.0f - 0.55f * adsAmount;
                if (drivingVehicle >= 0) {
                    orbitYaw = ClampF(orbitYaw + md.x * kLookSens * settings.mouseSens, -2.8f, 2.8f);
                    orbitPitch = ClampF(orbitPitch + md.y * kLookSens * settings.mouseSens * 0.7f,
                                        -0.15f, 0.85f);
                } else {
                    localBody.yaw = WrapAngle(localBody.yaw + md.x * kLookSens * settings.mouseSens * sensMul);
                    localBody.pitch = ClampF(localBody.pitch - md.y * kLookSens * settings.mouseSens * sensMul,
                                             -1.45f, 1.45f);
                }
            }

            // Touch controls: left-thumb stick to move, right-thumb drag to
            // look, on-screen buttons for fire/jump/crouch/reload/drive/pause.
            {
                const int tc = GetTouchPointCount();
                if (tc > 0) touchMode = true;
                if (touchMode) {
                    const float tsw = static_cast<float>(GetScreenWidth());
                    const float tsh = static_cast<float>(GetScreenHeight());
                    touch.fire = false;
                    touch.jump = false;
                    bool moveSeen = false, lookSeen = false;
                    const Vector2 fireC{tsw - 92.0f, tsh - 150.0f};
                    const Vector2 jumpC{tsw - 202.0f, tsh - 104.0f};
                    const Vector2 crouchC{tsw - 92.0f, tsh - 268.0f};
                    const Vector2 reloadC{tsw - 202.0f, tsh - 234.0f};
                    const Vector2 driveC{tsw - 92.0f, tsh - 386.0f};
                    const Vector2 pauseC{tsw - 44.0f, 44.0f};
                    auto inBtn = [](const Vector2 &pos, const Vector2 &c, float r) {
                        const float dx = pos.x - c.x, dy = pos.y - c.y;
                        return dx * dx + dy * dy <= r * r;
                    };
                    for (int i = 0; i < tc; i++) {
                        const int id = GetTouchPointId(i);
                        const Vector2 pos = GetTouchPosition(i);
                        bool began = true;
                        for (int j = 0; j < touch.prevCount; j++)
                            if (touch.prevIds[j] == id) began = false;
                        bool onButton = true;
                        if (inBtn(pos, fireC, 52.0f)) {
                            touch.fire = true;
                        } else if (inBtn(pos, jumpC, 44.0f)) {
                            touch.jump = true;
                        } else if (inBtn(pos, crouchC, 38.0f)) {
                            if (began) touchCrouch = !touchCrouch;
                        } else if (inBtn(pos, reloadC, 36.0f)) {
                            if (began) touch.reloadQueued = true;
                        } else if (inBtn(pos, driveC, 40.0f)) {
                            if (began) touch.interactQueued = true;
                        } else if (inBtn(pos, pauseC, 30.0f)) {
                            if (began) paused = !paused;
                        } else {
                            onButton = false;
                        }
                        if (!onButton) {
                            if (pos.x < tsw * 0.45f) {
                                if (began && touch.moveId < 0) {
                                    touch.moveId = id;
                                    touch.moveOrigin = pos;
                                    touch.moveVec = {0, 0};
                                }
                                if (id == touch.moveId) {
                                    moveSeen = true;
                                    Vector2 v{pos.x - touch.moveOrigin.x,
                                              pos.y - touch.moveOrigin.y};
                                    const float len = std::sqrt(v.x * v.x + v.y * v.y);
                                    const float maxLen = 62.0f;
                                    if (len > maxLen) { v.x *= maxLen / len; v.y *= maxLen / len; }
                                    touch.moveVec = {v.x / maxLen, v.y / maxLen};
                                }
                            } else {
                                if (began && touch.lookId < 0) {
                                    touch.lookId = id;
                                    touch.lookLast = pos;
                                }
                                if (id == touch.lookId) {
                                    lookSeen = true;
                                    const float dx = pos.x - touch.lookLast.x;
                                    const float dy = pos.y - touch.lookLast.y;
                                    if (!paused && localAlive && !consoleOpen) {
                                        if (drivingVehicle >= 0) {
                                            orbitYaw = ClampF(orbitYaw + dx * 0.0046f * settings.mouseSens,
                                                              -2.8f, 2.8f);
                                            orbitPitch = ClampF(orbitPitch + dy * 0.0046f * settings.mouseSens * 0.7f,
                                                                -0.15f, 0.85f);
                                        } else {
                                            localBody.yaw = WrapAngle(localBody.yaw +
                                                dx * 0.0046f * settings.mouseSens);
                                            localBody.pitch = ClampF(localBody.pitch -
                                                dy * 0.0046f * settings.mouseSens, -1.45f, 1.45f);
                                        }
                                    }
                                    touch.lookLast = pos;
                                }
                            }
                        }
                    }
                    if (!moveSeen && touch.moveId >= 0) {
                        // stick released if its id vanished from the touch list
                        bool alive = false;
                        for (int i = 0; i < tc; i++)
                            if (GetTouchPointId(i) == touch.moveId) alive = true;
                        if (!alive) { touch.moveId = -1; touch.moveVec = {0, 0}; }
                    }
                    if (!lookSeen && touch.lookId >= 0) {
                        bool alive = false;
                        for (int i = 0; i < tc; i++)
                            if (GetTouchPointId(i) == touch.lookId) alive = true;
                        if (!alive) touch.lookId = -1;
                    }
                    touch.prevCount = std::min(tc, 12);
                    for (int i = 0; i < touch.prevCount; i++)
                        touch.prevIds[i] = GetTouchPointId(i);
                }
            }

            // Chat input (real players only: disabled offline, bots never chat).
            if (!chatting && !consoleOpen && IsKeyPressed(KEY_T) && localAlive) {
                if (offline) {
                    if (now - offlineChatToastAt > 2.0) {
                        offlineChatToastAt = now;
                        AddToast("Chat is for online matches - you are offline.", 0);
                    }
                } else {
                    chatting = true;
                    chatLen = 0;
                    chatBuf[0] = '\0';
                }
            }
            if (chatting) {
                int c = GetCharPressed();
                while (c > 0) {
                    if (c >= 32 && c < 127 && chatLen < 95) {
                        chatBuf[chatLen++] = static_cast<char>(c);
                        chatBuf[chatLen] = '\0';
                    }
                    c = GetCharPressed();
                }
                if (IsKeyPressed(KEY_BACKSPACE) && chatLen > 0) {
                    chatBuf[--chatLen] = '\0';
                }
                if (IsKeyPressed(KEY_ESCAPE)) chatting = false;
                if (IsKeyPressed(KEY_ENTER) && chatLen > 0) {
                    if (isHost) {
                        AddChat(displayName, chatBuf);
                        if (!offline)
                            transport->Broadcast(MakeChat(localId, displayName, chatBuf), 0);
                    } else if (!offline) {
                        transport->SendToHost(MakeChat(localId, displayName, chatBuf));
                        AddChat(displayName, chatBuf);
                    }
                    chatting = false;
                    chatLen = 0;
                    chatBuf[0] = '\0';
                }
            }

            MoveInput input;
            if (!chatting && !consoleOpen && !vmTunerOpen && localAlive) {
                Vec3 fwd{std::sin(localBody.yaw), 0.0f, -std::cos(localBody.yaw)};
                Vec3 right = RightFromYaw(localBody.yaw);
                Vec3 wish{0, 0, 0};
                if (IsKeyDown(KEY_W) || IsKeyDown(KEY_UP)) wish += fwd;
                if (IsKeyDown(KEY_S) || IsKeyDown(KEY_DOWN)) wish -= fwd;
                if (IsKeyDown(KEY_D) || IsKeyDown(KEY_RIGHT)) wish += right;
                if (IsKeyDown(KEY_A) || IsKeyDown(KEY_LEFT)) wish -= right;
                bool sprint = settings.sprintKey > 0 && IsKeyDown(settings.sprintKey);
                input.wishDir = wish;
                input.speedMul = sprint ? kSprintMul : 1.0f;
                input.jump = settings.jumpKey > 0 &&
                             (IsKeyPressed(settings.jumpKey) || IsKeyDown(settings.jumpKey));
                input.crouch = settings.crouchKey > 0 && IsKeyDown(settings.crouchKey);
                input.dodge = drivingVehicle < 0 && IsKeyPressed(KEY_C);
            }
            if (touchMode && localAlive && !chatting && !consoleOpen && !vmTunerOpen) {
                if (touch.jump) input.jump = true;
                if (touchCrouch) input.crouch = true;
                if (drivingVehicle < 0) {
                    const float mvx = touch.moveVec.x, mvy = touch.moveVec.y;
                    const float mag = std::sqrt(mvx * mvx + mvy * mvy);
                    if (mag > 0.12f) {
                        Vec3 fwd{std::sin(localBody.yaw), 0.0f, -std::cos(localBody.yaw)};
                        Vec3 right = RightFromYaw(localBody.yaw);
                        input.wishDir = fwd * (-mvy) + right * mvx;
                        input.speedMul = mag > 0.92f ? kSprintMul : 1.0f;
                    }
                }
            }
            // Peek/lean toward Q/E (remappable later): smoothed, drives the
            // camera offset/roll and the network lean value.
            {
                float leanTarget = 0.0f;
                if (!chatting && !consoleOpen && !vmTunerOpen && localAlive) {
                    if (settings.leanRightKey > 0 && IsKeyDown(settings.leanRightKey)) leanTarget += 1.0f;
                    if (settings.leanLeftKey > 0 && IsKeyDown(settings.leanLeftKey)) leanTarget -= 1.0f;
                }
                leanVal += (leanTarget - leanVal) * (1.0f - std::exp(-10.0f * dt));
            }
            // Death while driving: eject immediately. Without this the
            // driver stays glued to the car through respawn (input is
            // gated on being alive, so F does nothing) and only frees by
            // exiting - which teleports them beside the car. Report the
            // ejection to the host so driverless ghost-driving can't happen.
            if (!localAlive && drivingVehicle >= 0) {
                Vehicle &v = vehicles[static_cast<size_t>(drivingVehicle)];
                if (v.driverId == localId) v.driverId = 0;
                drivingVehicle = -1;
                chaseInit = false;
                if (isHost) BroadcastVehicle(v);
                else transport->SendToHost(MakeVehicleAction(1, v.id));
            }

            // Driving inputs: W/S throttle, A/D steer, Space brake, F enter/exit.
            vehThrottle = 0.0f;
            vehSteer = 0.0f;
            if (localAlive && !chatting && !consoleOpen && !vmTunerOpen) {
                if ((settings.interactKey > 0 && IsKeyPressed(settings.interactKey)) ||
                    touch.interactQueued) {
                    touch.interactQueued = false;
                    if (drivingVehicle >= 0) {
                        Vehicle &v = vehicles[static_cast<size_t>(drivingVehicle)];
                        v.driverId = 0;
                        ExitVehicleAt(localBody, v);
                        drivingVehicle = -1;
                        chaseInit = false;
                        if (isHost) BroadcastVehicle(v);
                        else transport->SendToHost(MakeVehicleAction(1, v.id));
                    } else {
                        int best = -1;
                        float bestD2 = 4.0f * 4.0f;
                        for (size_t i = 0; i < vehicles.size(); i++) {
                            if (vehicles[i].driverId != 0 && vehicles[i].driverId != localId) continue;
                            float d2 = LengthSq(vehicles[i].pos - localBody.pos);
                            if (d2 < bestD2) { bestD2 = d2; best = static_cast<int>(i); }
                        }
                        if (best >= 0) {
                            Vehicle &v = vehicles[static_cast<size_t>(best)];
                            v.driverId = localId;
                            drivingVehicle = best;
                            chaseInit = false;
                            orbitYaw = 0.0f;
                            orbitPitch = 0.0f;
                            localBody.vel = {0, 0, 0};
                            if (isHost) BroadcastVehicle(v);
                            else transport->SendToHost(MakeVehicleAction(0, v.id));
                        }
                    }
                }
                if (drivingVehicle >= 0) {
                    if (IsKeyDown(KEY_W)) vehThrottle += 1.0f;
                    if (IsKeyDown(KEY_S)) vehThrottle -= 1.0f;
                    if (IsKeyDown(KEY_D)) vehSteer += 1.0f;
                    if (IsKeyDown(KEY_A)) vehSteer -= 1.0f;
                    leanVal = 0.0f; // no peeking from the driver's seat
                    if (touchMode) {
                        vehThrottle += -touch.moveVec.y;
                        vehSteer += touch.moveVec.x;
                        vehThrottle = ClampF(vehThrottle, -1.0f, 1.0f);
                        vehSteer = ClampF(vehSteer, -1.0f, 1.0f);
                    }
                }
            }
            if (localAlive) {
                Vec3 prevLocalPos = localBody.pos;
                const float preStepVelY = localBody.vel.y;
                const bool preStepGrounded = localBody.grounded;
                if (drivingVehicle >= 0) {
                    // Driven in the vehicle tick (host) / predicted above (client).
                } else if (isHost || offline) {
                    StepBody(localBody, input, dt, map);
                } else {
                    // Fixed-step prediction: simulate at 60 Hz regardless of
                    // render rate and remember every input for rollback.
                    predAccum += dt;
                    int guard = 0;
                    while (predAccum >= kPredStep && guard++ < 5) {
                        predAccum -= kPredStep;
                        InputRec rec;
                        rec.seq = ++inputSeq;
                        rec.in = input;
                        rec.yaw = localBody.yaw;
                        rec.pitch = localBody.pitch;
                        rec.lean = static_cast<int8_t>(
                            std::lround(ClampF(leanVal, -1.0f, 1.0f) * 100.0f));
                        rec.vehThr = static_cast<int8_t>(std::lround(vehThrottle * 127.0f));
                        rec.vehSteer = static_cast<int8_t>(std::lround(vehSteer * 127.0f));
                        rec.vehBrake = (settings.jumpKey > 0 && IsKeyDown(settings.jumpKey));
                        if (drivingVehicle >= 0 &&
                            drivingVehicle < static_cast<int>(vehicles.size())) {
                            VehicleInput vi;
                            vi.throttle = vehThrottle;
                            vi.steer = vehSteer;
                            vi.brake = (settings.jumpKey > 0 && IsKeyDown(settings.jumpKey));
                            StepVehicle(vehicles[static_cast<size_t>(drivingVehicle)], vi,
                                         kPredStep, map);
                            localBody.pos = vehicles[static_cast<size_t>(drivingVehicle)].pos;
                            localBody.vel = VehicleForward(
                                                vehicles[static_cast<size_t>(drivingVehicle)].yaw) *
                                            vehicles[static_cast<size_t>(drivingVehicle)].speed;
                            localBody.grounded = true;
                            localBody.swimming = false;
                            localBody.crouch = false;
                        } else {
                            StepBody(localBody, rec.in, kPredStep, map);
                        }
                        inputHistory.push_back(rec);
                        SendInput(rec);
                        if (inputHistory.size() >= 2)
                            SendInput(inputHistory[inputHistory.size() - 2]); // redundancy
                    }
                    if (guard >= 5) predAccum = 0.0f;
                    while (inputHistory.size() > 512) inputHistory.pop_front();
                }
                if (!preStepGrounded && localBody.grounded && !localBody.swimming)
                    landDip = std::min(0.34f, std::max(0.0f, -preStepVelY) * 0.016f);
                landDip *= std::exp(-7.0f * dt);
                // Own footsteps: full volume for walking/sprinting, hushed when crouched.
                float lhSpeed = std::sqrt(localBody.vel.x * localBody.vel.x +
                                          localBody.vel.z * localBody.vel.z);
                float stride = localBody.crouch ? 1.05f : (lhSpeed > 6.5f ? 2.5f : 1.9f);
                if (AccumulateFootstep(prevLocalPos, localBody.pos, localBody.grounded,
                                       localStepAnchor, localStepAccum, localStepInit, stride)) {
                    if (IsAudioDeviceReady()) {
                        float vol = localBody.crouch ? 0.16f : (lhSpeed > 6.5f ? 0.62f : 0.45f);
                        float pitch = FootstepPitchFor(localBody.pos, localStepLeft);
                        sfx.PlayFootstep(localStepLeft, settings.volume * vol, pitch,
                                         localStepLeft ? 0.43f : 0.57f);
                    }
                    localStepLeft = !localStepLeft;
                    BotsHearLocalFootstep(lhSpeed);
                }
            }

            // Weapon timers + switching + firing.
            fireCooldown -= dt;
            hintTimer = std::max(0.0f, hintTimer - dt);
            swingTimer = std::max(0.0f, swingTimer - dt);
            drawTimer = std::max(0.0f, drawTimer - dt);
            if (reloadTimer > 0.0f) {
                reloadTimer -= dt;
                if (reloadTimer <= 0.0f) {
                    const WeaponDef &rd = CurDef();
                    if (rd.magSize > 0) CurAmmo() = rd.magSize;
                    reloadTimer = 0.0f;
                }
            }
            if (localAlive && !chatting && !consoleOpen && !vmTunerOpen) {
                if (IsKeyPressed(KEY_ONE)) SwitchWeapon(WeaponId::M4);
                else if (IsKeyPressed(KEY_TWO)) SwitchWeapon(WeaponId::Pistol);
                else if (IsKeyPressed(KEY_THREE)) SwitchWeapon(WeaponId::Knife);
                else if (IsKeyPressed(KEY_FOUR)) SwitchWeapon(WeaponId::Sniper);
                else if (IsKeyPressed(KEY_FIVE)) SwitchWeapon(WeaponId::Grenade);
                float wheel = GetMouseWheelMove();
                if (wheel != 0.0f) {
                    WeaponId owned[5] = {WeaponId::M4, WeaponId::Pistol, WeaponId::Knife,
                                         WeaponId::Grenade, WeaponId::Sniper};
                    int count = hasSniper ? 5 : 4;
                    int cur = 0;
                    for (int i = 0; i < count; i++)
                        if (owned[i] == localWeapon) cur = i;
                    int nxt = wheel > 0.0f ? (cur + 1) % count : (cur + count - 1) % count;
                    SwitchWeapon(owned[nxt]);
                }
            }
            {
                const WeaponDef &def = CurDef();
                if (((settings.reloadKey > 0 && IsKeyPressed(settings.reloadKey)) ||
                     touch.reloadQueued) &&
                    reloadTimer <= 0.0f && def.magSize > 0 &&
                    CurAmmo() < def.magSize && localAlive && !chatting && !consoleOpen && !vmTunerOpen) {
                    touch.reloadQueued = false;
                    reloadDuration = ReloadTimeFor(localWeapon);
                    reloadTimer = reloadDuration;
                    VmOnReload();
                    if (IsAudioDeviceReady()) sfx.Play(sfx.reload, settings.volume, 1.0f);
                }
                touch.reloadQueued = false;
                bool firing = ((IsMouseButtonDown(MOUSE_BUTTON_LEFT) && IsCursorHidden()) ||
                                 (touchMode && touch.fire)) &&
                              drivingVehicle < 0 &&
                              localAlive && !chatting && !consoleOpen && !vmTunerOpen &&
                                  reloadTimer <= 0.0f && drawTimer <= 0.0f;
                if (firing && fireCooldown <= 0.0f) {
                    if (localWeapon == WeaponId::Grenade) {
                        if (localGrenades > 0) {
                            ThrowGrenade();
                            emptyClickCool = false;
                        } else if (!emptyClickCool) {
                            emptyClickCool = true;
                            fireCooldown = 0.3f;
                            if (IsAudioDeviceReady()) sfx.Play(sfx.empty, settings.volume, 1.0f);
                            if (now - dryToastAt > 3.0) {
                                dryToastAt = now;
                                AddToast("No grenades left!", 2);
                            }
                        }
                    } else if (def.magSize == 0 || CurAmmo() > 0) {
                        FireShot();
                        emptyClickCool = false;
                    } else if (!emptyClickCool) {
                        emptyClickCool = true;
                        fireCooldown = 0.3f;
                        if (IsAudioDeviceReady()) sfx.Play(sfx.empty, settings.volume, 1.0f);
                        reloadDuration = ReloadTimeFor(localWeapon);
                        reloadTimer = reloadDuration;
                        VmOnReload();
                        if (IsAudioDeviceReady()) sfx.Play(sfx.reload, settings.volume, 1.0f);
                    }
                }
            }
        }

        // ---- FX / timers update ----
        recoil = std::max(0.0f, recoil - dt * 7.0f);
        {
            const WeaponDef &cd = CurDef();
            const float dec = std::exp(-cd.recoilRecover * dt);
            recoilPitchOff *= dec;
            recoilYawOff *= dec;
            gunKick *= std::exp(-9.0f * dt);
            bloom *= std::exp(-4.0f * dt);
        }
        muzzleTimer = std::max(0.0f, muzzleTimer - dt);
        hitmarkTimer = std::max(0.0f, hitmarkTimer - dt);
        killmarkTimer = std::max(0.0f, killmarkTimer - dt);
        damageFlash = std::max(0.0f, damageFlash - dt * 1.8f);
        lastDamageAge += dt;
        for (auto &t : tracers) t.life -= dt;
        tracers.erase(std::remove_if(tracers.begin(), tracers.end(),
                                     [](const TracerFx &t) { return t.life <= 0.0f; }),
                      tracers.end());
        for (auto &p : particles) {
            p.life -= dt;
            p.vel.y -= 6.0f * dt;
            p.pos += p.vel * dt;
            if (p.pos.y < 0.02f) { p.pos.y = 0.02f; p.vel.y *= -0.3f; }
        }
        particles.erase(std::remove_if(particles.begin(), particles.end(),
                                       [](const Particle &p) { return p.life <= 0.0f; }),
                        particles.end());
        for (Corpse &c : corpses) {
            if (!c.landed && now - c.bornAt >= c.fallDur) {
                c.landed = true;
                SpawnParticles(c.pos + Vec3{0, 0.18f, 0}, Color{195, 185, 165, 255}, 16, 2.4f, 0.4f);
            }
        }
        corpses.erase(std::remove_if(corpses.begin(), corpses.end(),
                                     [&](const Corpse &c) { return now - c.bornAt > 10.0; }),
                      corpses.end());
        for (auto &f : feed) f.age += dt;
        feed.erase(std::remove_if(feed.begin(), feed.end(),
                                  [](const FeedItem &f) { return f.age > 5.0f; }),
                   feed.end());
        for (auto &c : chatLog) c.age += dt;
        chatLog.erase(std::remove_if(chatLog.begin(), chatLog.end(),
                                     [](const ChatItem &c) { return c.age > 8.0f; }),
                      chatLog.end());
        for (auto it = recentOwnShots.begin(); it != recentOwnShots.end();) {
            if (now - it->second > 2.0) it = recentOwnShots.erase(it);
            else ++it;
        }
        // Client grenade visuals: gravity dead-reckoning between host updates.
        for (auto &kv : grenadesFx) {
            GrenadeFx &g = kv.second;
            g.vel.y -= kGrenadeGravity * dt;
            g.pos += g.vel * dt;
            g.age += dt;
            if (g.vel.y < 0.0f) {
                RayHit gh = RaycastMap(map, g.pos + Vec3{0, 0.3f, 0}, {0, -1, 0}, 0.45f);
                if (gh.hit) {
                    g.pos.y = gh.point.y + 0.08f;
                    g.vel.y = -g.vel.y * kGrenadeBounce;
                    g.vel.x *= 0.7f;
                    g.vel.z *= 0.7f;
                    if (std::abs(g.vel.y) < 1.0f) g.vel.y = 0.0f;
                }
            }
        }
        for (auto it = grenadesFx.begin(); it != grenadesFx.end();) {
            if (it->second.age > kGrenadeFuseSeconds + 0.8f) it = grenadesFx.erase(it);
            else ++it;
        }
        shakeAmp = std::max(0.0f, shakeAmp - dt * 1.8f);
        for (auto &t : toasts) t.age += dt;
        toasts.erase(std::remove_if(toasts.begin(), toasts.end(),
                                    [](const Toast &t) { return t.age > t.life; }),
                     toasts.end());
        // Remote smoothing + per-ent fx timers.
        for (auto &kv : ents) {
            PlayerEnt &e = kv.second;
            e.hitFlash = std::max(0.0f, e.hitFlash - dt);
            e.muzzle = std::max(0.0f, e.muzzle - dt);
            if (e.id == localId) continue;
            if (e.isBot && LengthSq(e.body.pos - localBody.pos) > 600.0f * 600.0f) {
                e.renderPos = e.body.pos; // far/asleep: snap (culled anyway)
                e.renderYaw = e.body.yaw;
                continue;
            }
            float blend = 1.0f - std::exp(-13.0f * dt);
            Vec3 prev = e.renderPos;
            e.renderPos = LerpVec(e.renderPos, e.body.pos, blend);
            Vec3 moved = e.renderPos - prev;
            float movedLen = Length(moved);
            if (movedLen > 1e-5f) e.walkPhase += (movedLen / std::max(dt, 1e-4f)) * dt * 1.7f;
            e.renderYaw = AngleDamp(e.renderYaw, e.body.yaw, 11.0f, dt);
            e.leanVal += (static_cast<float>(e.netLean) / 100.0f - e.leanVal) *
                         (1.0f - std::exp(-8.0f * dt));
            e.crouchAmt += ((e.body.crouch ? 1.0f : 0.0f) - e.crouchAmt) *
                           (1.0f - std::exp(-10.0f * dt));
            e.dodgeT = std::max(0.0f, e.dodgeT - dt);
            // Other players'/bots' footsteps: deliberately quiet and short-range
            // so the soundscape stays undisturbed (own steps are much clearer).
            if (state == AppState::InGame && !paused && e.alive && (isHost || e.posKnown)) {
                float eSpeed = std::sqrt(e.body.vel.x * e.body.vel.x + e.body.vel.z * e.body.vel.z);
                float stride = e.body.crouch ? 1.05f : (eSpeed > 6.5f ? 2.5f : 1.9f);
                if (AccumulateFootstep(prev, e.renderPos, e.body.grounded, e.stepAnchor,
                                       e.stepAccum, e.stepInit, stride)) {
                    float dist = Length(e.renderPos - localBody.pos);
                    float maxVol = e.body.crouch ? 0.045f : 0.10f;
                    float vol = maxVol * ClampF(1.0f - (dist - 1.5f) / 15.0f, 0.0f, 1.0f);
                    if (vol > 0.003f && IsAudioDeviceReady()) {
                        Vec3 to = e.renderPos - localBody.pos;
                        to.y = 0.0f;
                        float tl = Length(to);
                        float side = tl > 0.01f ? Dot(to / tl, RightFromYaw(localBody.yaw)) : 0.0f;
                        float pitch = FootstepPitchFor(e.renderPos, e.stepLeft) *
                                      (0.98f + static_cast<float>(rand() % 40) / 1000.0f);
                        sfx.PlayFootstep(e.stepLeft, settings.volume * vol, pitch, 0.5f + side * 0.32f);
                    }
                    e.stepLeft = !e.stepLeft;
                }
            }
        }

        for (Vehicle &v : vehicles) {
            v.renderPos = LerpVec(v.renderPos, v.pos, 1.0f - std::exp(-6.0f * dt));
            v.renderYaw = AngleDamp(v.renderYaw, v.yaw, 8.0f, dt);
        }

        // ---- Menu updates ----
        if (state == AppState::Menu) {
            menuTimer -= dt;
            if (menuTimer <= 0.0) {
                menuTimer = 0.5f;
                serverCache = transport->Discovery();
            }
        }

        // ================================================================
        // Rendering
        // ================================================================
        float sw = static_cast<float>(GetScreenWidth());
        float sh = static_cast<float>(GetScreenHeight());
        float H = map.halfSize;
        Camera3D cam{};
        cam.fovy = 75.0f;
        Vec3 camPos;
        Vec3 camFwd;
        float camRoll = 0.0f; // peek/bob roll applied to the camera basis below
        if (state == AppState::Menu || state == AppState::Connecting) {
            float menuR = map.halfSize > 64.0f ? 170.0f : 40.0f;
            float menuH = map.halfSize > 64.0f ? 85.0f : 21.0f;
            camPos = {std::cos(orbitAngle) * menuR, menuH, std::sin(orbitAngle) * menuR};
            Vec3 target{0, 1.0f, 0};
            cam.position = ToRay(camPos);
            cam.target = ToRay(target);
            cam.up = {0, 1, 0};
            camFwd = Normalize(target - camPos);
            cam.fovy = 60.0f;
        } else if (drivingVehicle >= 0 && drivingVehicle < static_cast<int>(vehicles.size()) &&
                   localAlive) {
            // Third-person chase camera: behind/above the car, smoothed,
            // pulled in front of walls. Driver model stays hidden and the
            // gun/crosshair are not drawn (no shooting from cars).
            const Vehicle &v = vehicles[static_cast<size_t>(drivingVehicle)];
            orbitYaw *= std::exp(-1.4f * dt);
            orbitPitch *= std::exp(-2.0f * dt);
            const float speedAbs = std::abs(v.speed);
            const float dist = 7.0f + speedAbs * 0.10f;
            const float camYaw = v.yaw + orbitYaw;
            Vec3 back{std::sin(camYaw), 0.0f, -std::cos(camYaw)};
            Vec3 anchor = v.pos + Vec3{0, 1.3f, 0};
            Vec3 desired = anchor - back * dist + Vec3{0, 2.2f + orbitPitch * 5.0f, 0};
            Vec3 toCam = desired - anchor;
            const float camLen = Length(toCam);
            if (camLen > 0.01f) {
                RayHit wh = RaycastMap(map, anchor, toCam / camLen, camLen);
                if (wh.hit && wh.t < camLen)
                    desired = anchor + (toCam / camLen) * std::max(wh.t * 0.85f, 1.6f);
            }
            if (!chaseInit) { chaseCamPos = desired; chaseInit = true; }
            chaseCamPos = LerpVec(chaseCamPos, desired, 1.0f - std::exp(-9.0f * dt));
            camPos = chaseCamPos;
            Vec3 tgt = v.pos + Vec3{0, 1.25f, 0} + VehicleForward(v.yaw) * 2.5f;
            camFwd = Normalize(tgt - camPos);
            camRoll = 0.0f;
            cam.position = ToRay(camPos);
            cam.target = ToRay(camPos + camFwd);
            cam.up = {0, 1, 0};
            cam.fovy = 75.0f + std::min(8.0f, speedAbs * 0.30f);
        } else {
            camPos = localBody.Eye();
            // Head bob (camera-only): stride bob while grounded, landing dip,
            // idle breathing. Peek shifts the eye sideways for corner peeks.
            float hSpeedC = std::sqrt(localBody.vel.x * localBody.vel.x +
                                      localBody.vel.z * localBody.vel.z);
            float bobF = (localBody.grounded && !localBody.swimming)
                             ? std::min(1.0f, hSpeedC / 5.0f)
                             : 0.0f;
            camPos.y += std::sin(localBody.walkPhase * 2.0f) * 0.042f * bobF - landDip;
            if (hSpeedC < 0.4f && localBody.grounded && !localBody.swimming)
                camPos.y += std::sin(static_cast<float>(GetTime()) * 1.3f) * 0.0035f;
            Vec3 rightNow = RightFromYaw(localBody.yaw);
            // Dodge-roll camera kick: roll toward the dodge side + whoosh.
            float dodgeProg = localBody.dodgeT > 0.0f
                                  ? ClampF(1.0f - localBody.dodgeT / kDodgeDuration, 0.0f, 1.0f)
                                  : 0.0f;
            float dodgeFx = std::sin(dodgeProg * 3.14159265f);
            float dodgeLat = dodgeProg > 0.0f ? Dot(localBody.dodgeDir, rightNow) : 0.0f;
            if (localBody.dodgeT > 0.0f && prevDodgeT <= 0.0f && IsAudioDeviceReady())
                sfx.Play(sfx.dodge, settings.volume, 1.0f);
            prevDodgeT = localBody.dodgeT;
            camPos += rightNow * (leanVal * 0.42f);
            camFwd = ForwardFromYawPitch(localBody.yaw + recoilYawOff,
                                         localBody.pitch + recoilPitchOff);
            camRoll = leanVal * 0.15f + std::sin(localBody.walkPhase) * 0.011f * bobF -
                      dodgeFx * 0.28f * dodgeLat;
            cam.position = ToRay(camPos);
            cam.target = ToRay(camPos + camFwd);
            cam.up = ToRay(Normalize(Vec3{0, 1, 0} * std::cos(camRoll) -
                                     rightNow * std::sin(camRoll)));
            cam.fovy = 75.0f + (WeaponDefOf(localWeapon).adsFov - 75.0f) * adsAmount +
                       dodgeFx * 5.0f;
        }
        Vec3 camRight = Normalize(Cross(camFwd, Vec3{0, 1, 0}));
        if (LengthSq(camRight) < 0.01f) camRight = {1, 0, 0};
        Vec3 camUp = Normalize(Cross(camRight, camFwd));
        if (std::abs(camRoll) > 0.0001f) {
            float cr = std::cos(camRoll), sr = std::sin(camRoll);
            Vec3 r2 = camRight * cr + camUp * sr;
            Vec3 u2 = camUp * cr - camRight * sr;
            camRight = r2;
            camUp = u2;
        }
        if (shakeAmp > 0.001f) {
            float sox = (static_cast<float>(rand()) / RAND_MAX - 0.5f) * shakeAmp;
            float soy = (static_cast<float>(rand()) / RAND_MAX - 0.5f) * shakeAmp;
            cam.position.x += sox;
            cam.position.y += soy;
            camPos.x += sox;
            camPos.y += soy;
        }

        // Solid world, drawn twice when shadows are on: once into the shadow
        // map from the light's view, once for real with the shadow shader.
    // Crescent (hilal) emblem for health kits: a small extruded crescent
    // prism lying flat on the kit lid, replacing the old red-cross boxes.
    // Unit cube for basis-aligned corpse boxes (any fall axis).
    Mesh unitCubeMesh{};
    Material unitCubeMat{};
    bool unitCubeReady = false;
    auto EnsureUnitCube = [&]() {
        if (unitCubeReady) return;
        unitCubeReady = true;
        unitCubeMesh = GenMeshCube(1.0f, 1.0f, 1.0f);
        UploadMesh(&unitCubeMesh, false);
        unitCubeMat = LoadMaterialDefault();
    };
    Mesh healthCrescentMesh{};
    Material healthCrescentMat{};
    bool healthCrescentReady = false;
    auto EnsureHealthCrescent = [&]() {
        if (healthCrescentReady) return;
        healthCrescentReady = true;
        const float R = 0.17f, rIn = 0.135f, dx = 0.075f, thick = 0.05f;
        struct P2 { float x, z; };
        std::vector<P2> poly;
        for (int a = 115; a <= 245; a += 10) {
            float t = static_cast<float>(a) * 3.14159265f / 180.0f;
            poly.push_back({std::cos(t) * R, std::sin(t) * R});
        }
        for (int a = 245; a >= 115; a -= 10) {
            float t = static_cast<float>(a) * 3.14159265f / 180.0f;
            poly.push_back({dx + std::cos(t) * rIn, std::sin(t) * rIn});
        }
        const P2 C{-0.045f, 0.0f};
        const size_t np = poly.size();
        const size_t nv = 2 + 2 * np;
        const size_t nt = 4 * np;
        Mesh mesh{};
        mesh.vertexCount = static_cast<int>(nv);
        mesh.triangleCount = static_cast<int>(nt);
        mesh.vertices = static_cast<float *>(RL_MALLOC(nv * 3 * sizeof(float)));
        mesh.normals = static_cast<float *>(RL_MALLOC(nv * 3 * sizeof(float)));
        mesh.texcoords = static_cast<float *>(RL_CALLOC(nv * 2, sizeof(float)));
        mesh.indices = static_cast<unsigned short *>(RL_MALLOC(nt * 3 * sizeof(unsigned short)));
        if (!mesh.vertices || !mesh.normals || !mesh.texcoords || !mesh.indices) return;
        auto setV = [&](size_t i, float x, float y, float z, float nx, float ny, float nz) {
            mesh.vertices[i * 3] = x; mesh.vertices[i * 3 + 1] = y; mesh.vertices[i * 3 + 2] = z;
            mesh.normals[i * 3] = nx; mesh.normals[i * 3 + 1] = ny; mesh.normals[i * 3 + 2] = nz;
        };
        setV(0, C.x, thick * 0.5f, C.z, 0, 1, 0);
        setV(1, C.x, -thick * 0.5f, C.z, 0, -1, 0);
        for (size_t i = 0; i < np; i++) {
            float ex = poly[i].x - C.x, ez = poly[i].z - C.z;
            float el = std::sqrt(ex * ex + ez * ez);
            float nx = el > 0.0f ? ex / el : 1.0f, nz = el > 0.0f ? ez / el : 0.0f;
            setV(2 + i, poly[i].x, thick * 0.5f, poly[i].z, nx, 0, nz);
            setV(2 + np + i, poly[i].x, -thick * 0.5f, poly[i].z, nx, 0, nz);
        }
        size_t ti = 0;
        auto tri = [&](unsigned short a, unsigned short b, unsigned short c) {
            mesh.indices[ti * 3] = a; mesh.indices[ti * 3 + 1] = b; mesh.indices[ti * 3 + 2] = c;
            ti++;
        };
        for (size_t i = 0; i < np; i++) {
            size_t j = (i + 1) % np;
            tri(0, static_cast<unsigned short>(2 + i), static_cast<unsigned short>(2 + j));
            tri(1, static_cast<unsigned short>(2 + np + j), static_cast<unsigned short>(2 + np + i));
            tri(static_cast<unsigned short>(2 + i), static_cast<unsigned short>(2 + np + i),
                static_cast<unsigned short>(2 + np + j));
            tri(static_cast<unsigned short>(2 + i), static_cast<unsigned short>(2 + np + j),
                static_cast<unsigned short>(2 + j));
        }
        UploadMesh(&mesh, false);
        healthCrescentMesh = mesh;
        healthCrescentMat = LoadMaterialDefault();
        healthCrescentMat.maps[MATERIAL_MAP_DIFFUSE].color = Color{216, 42, 38, 255};
    };

        auto DrawSolidWorld = [&](bool forShadow) {
        const bool largeMap = H > 64.0f;
        const bool useReal = settings.realisticGraphics && gfx.ready && !forShadow;
        const bool realDetail = settings.realisticGraphics && gfx.ready;
        auto DrawTexturedBox = [&](const Model &model, const Vec3 &center, const Vec3 &size, Color tint) {
            DrawModelEx(model, ToRay(center), {0, 1, 0}, 0.0f,
                        {size.x * 0.5f, size.y * 0.5f, size.z * 0.5f}, tint);
        };
        // Ground + arena floor. On the large island this is water plus a
        // single island slab whose top is the ground (top y = 0.01): stacked
        // near-coplanar ground layers were the source of ground flicker.
        if (largeMap) {
            // Ocean only: land comes from Terrain plateau boxes. Water top
            // sits exactly at the physics swim surface (kWaterLevel).
            const float waterSize = 2 * H + 4000.0f;
            if (useReal) {
                DrawTexturedBox(gfx.groundModel, {0, kWaterLevel - 0.06f, 0},
                                {waterSize, 0.12f, waterSize}, Color{42, 92, 134, 255});
            } else {
                DrawCube({0, kWaterLevel - 0.06f, 0}, waterSize, 0.12f, waterSize,
                         Color{38, 84, 120, 255});
            }
        } else if (useReal) {
            DrawTexturedBox(gfx.groundModel, {0, -0.19f, 0}, {500.0f, 0.12f, 500.0f}, Color{92, 104, 78, 255});
            DrawTexturedBox(gfx.groundModel, {0, -0.01f, 0}, {2 * H + 1.0f, 0.04f, 2 * H + 1.0f},
                            Color{104, 108, 116, 255});
        } else {
            DrawCube({0, -0.19f, 0}, 500.0f, 0.12f, 500.0f, Color{92, 104, 78, 255});
            DrawCube({0, -0.01f, 0}, 2 * H + 1.0f, 0.04f, 2 * H + 1.0f, Color{96, 100, 108, 255});
        }
        // Yard stripes for scale (classic small arena only; the island has
        // roads/fields). Raised well above the floor top: the old 5 mm
        // separation z-fought/flickered at glancing angles.
        if (!largeMap) {
            for (float line = -H; line <= H; line += 8.0f) {
                // sunk stripes: top 0.075, bottom buried below floor top (0.01)
                DrawCube({line, 0.03f, 0}, 0.12f, 0.09f, 2 * H, Color{120, 126, 134, 255});
                DrawCube({0, 0.03f, line}, 2 * H, 0.09f, 0.12f, Color{120, 126, 134, 255});
            }
        }
        // Collidable cover blocks.
        for (const MapBox &box : map.boxes) {
            Vec3 c{(box.bounds.min.x + box.bounds.max.x) * 0.5f,
                   (box.bounds.min.y + box.bounds.max.y) * 0.5f,
                   (box.bounds.min.z + box.bounds.max.z) * 0.5f};
            Vec3 s{box.bounds.max.x - box.bounds.min.x, box.bounds.max.y - box.bounds.min.y,
                   box.bounds.max.z - box.bounds.min.z};
            {   // distance culling: far boxes are skipped in both passes
                Vec3 closest{ClampF(camPos.x, box.bounds.min.x, box.bounds.max.x),
                             ClampF(camPos.y, box.bounds.min.y, box.bounds.max.y),
                             ClampF(camPos.z, box.bounds.min.z, box.bounds.max.z)};
                float cullD = forShadow ? 190.0f : (state == AppState::Menu ? 900.0f : 420.0f);
                if (LengthSq(camPos - closest) > cullD * cullD) continue;
            }
            Color col{box.r, box.g, box.b, 255};
            if (useReal) {
                const Model &texModel = box.kind == BoxKind::Crate   ? gfx.crateModel
                                      : box.kind == BoxKind::Wall    ? gfx.wallModel
                                      : box.kind == BoxKind::Terrain ? gfx.groundModel
                                                                     : gfx.concreteModel;
                DrawTexturedBox(texModel, c, s, col);
                Color wire{static_cast<uint8_t>(box.r * 0.45f), static_cast<uint8_t>(box.g * 0.45f),
                           static_cast<uint8_t>(box.b * 0.45f), 110};
                DrawCubeWires(ToRay(c), s.x, s.y, s.z, wire);
            } else {
                DrawCube(ToRay(c), s.x, s.y, s.z, col);
                Color topCol{static_cast<uint8_t>(std::min(255, box.r + 26)),
                             static_cast<uint8_t>(std::min(255, box.g + 26)),
                             static_cast<uint8_t>(std::min(255, box.b + 26)), 255};
                DrawCube({c.x, box.bounds.max.y + 0.03f, c.z}, s.x * 0.995f, 0.06f, s.z * 0.995f, topCol); // bottom coplanar-buried, top +0.06
                Color wire{static_cast<uint8_t>(box.r * 0.55f), static_cast<uint8_t>(box.g * 0.55f),
                           static_cast<uint8_t>(box.b * 0.55f), 255};
                DrawCubeWires(ToRay(c), s.x, s.y, s.z, wire);
            }
        }
        // Skyline decor.
        for (const MapBox &box : map.decor) {
            Vec3 c{(box.bounds.min.x + box.bounds.max.x) * 0.5f,
                   (box.bounds.min.y + box.bounds.max.y) * 0.5f,
                   (box.bounds.min.z + box.bounds.max.z) * 0.5f};
            Vec3 s{box.bounds.max.x - box.bounds.min.x, box.bounds.max.y - box.bounds.min.y,
                   box.bounds.max.z - box.bounds.min.z};
            {   // decor culling (same ranges as collidable boxes)
                Vec3 closest{ClampF(camPos.x, box.bounds.min.x, box.bounds.max.x),
                             ClampF(camPos.y, box.bounds.min.y, box.bounds.max.y),
                             ClampF(camPos.z, box.bounds.min.z, box.bounds.max.z)};
                float cullD = forShadow ? 190.0f : (state == AppState::Menu ? 900.0f : 420.0f);
                if (LengthSq(camPos - closest) > cullD * cullD) continue;
            }
            if (useReal) {
                Color tint{static_cast<uint8_t>(std::min(255, box.r + 30)),
                           static_cast<uint8_t>(std::min(255, box.g + 32)),
                           static_cast<uint8_t>(std::min(255, box.b + 34)), 255};
                DrawTexturedBox(gfx.wallModel, c, s, tint);
            } else {
                DrawCube(ToRay(c), s.x, s.y, s.z, Color{box.r, box.g, box.b, 255});
            }
        }

        // Vehicles: low-poly cars (body, cabin, wheels, lights).
        for (const Vehicle &v : vehicles) {
            if (!forShadow && Length(v.renderPos - camPos) > 240.0f && state != AppState::Menu) continue;
            Vec3 fwd = VehicleForward(v.renderYaw);
            Vec3 right = VehicleRight(v.renderYaw);
            uint8_t cr, cg, cb;
            VehicleColor(v.colorIdx, cr, cg, cb);
            Color paint{cr, cg, cb, 255};
            DrawBoxOriented(v.renderPos + Vec3{0, 0.62f, 0}, v.renderYaw, 0.0f,
                            {1.9f, 0.62f, 4.3f}, paint);
            DrawBoxOriented(v.renderPos - fwd * 0.25f + Vec3{0, 1.12f, 0}, v.renderYaw, 0.0f,
                            {1.7f, 0.55f, 2.1f}, Color{32, 40, 52, 255});
            DrawBoxOriented(v.renderPos + fwd * 2.16f + Vec3{0, 0.62f, 0}, v.renderYaw, 0.0f,
                            {1.7f, 0.22f, 0.06f}, Color{255, 240, 180, 255});
            Color tire{24, 24, 28, 255};
            const float wF = 1.45f, wR = 1.45f, wT = 0.95f;
            Vec3 wpos[4] = {v.renderPos + fwd * wF + right * wT + Vec3{0, 0.34f, 0},
                            v.renderPos + fwd * wF - right * wT + Vec3{0, 0.34f, 0},
                            v.renderPos - fwd * wR + right * wT + Vec3{0, 0.34f, 0},
                            v.renderPos - fwd * wR - right * wT + Vec3{0, 0.34f, 0}};
            DrawBoxOriented(wpos[0], v.renderYaw + v.steerVis * 0.45f, 0.0f, {0.38f, 0.68f, 0.68f}, tire);
            DrawBoxOriented(wpos[1], v.renderYaw + v.steerVis * 0.45f, 0.0f, {0.38f, 0.68f, 0.68f}, tire);
            DrawBoxOriented(wpos[2], v.renderYaw, 0.0f, {0.38f, 0.68f, 0.68f}, tire);
            DrawBoxOriented(wpos[3], v.renderYaw, 0.0f, {0.38f, 0.68f, 0.68f}, tire);
        }

        // Remote players (never the local first-person body).
        if (state != AppState::Menu) {
            for (auto &kv : ents) {
                PlayerEnt &e = kv.second;
                if (e.id == localId || !e.alive) continue;
                bool inVehicle = false;
                for (const Vehicle &v : vehicles)
                    if (v.driverId == e.id) { inVehicle = true; break; }
                if (inVehicle) continue; // seated inside the car
                Vec3 feet = e.renderPos;
                const float entCull = forShadow ? 190.0f : 240.0f;
                if (LengthSq(feet - camPos) > entCull * entCull) continue;
                if (!isHost && !e.posKnown) continue; // not streamed to us yet (interest culling)
                float yaw = e.renderYaw;
                Vec3 fwd{std::sin(yaw), 0.0f, -std::cos(yaw)};
                Vec3 right = RightFromYaw(yaw);
                Color team = ColorForId(e.id);
                Color torsoCol = team;
                if (e.hitFlash > 0.0f) torsoCol = Color{255, 240, 230, 255};

                // Fallback blob shadow (only when real shadows are unavailable).
                if (!shadowsReady && !forShadow) {
                    RayHit ground = RaycastMap(map, feet + Vec3{0, 1.5f, 0}, {0, -1, 0}, 6.0f);
                    float shadowY = ground.hit ? ground.point.y : feet.y;
                    DrawCube({feet.x, shadowY + 0.08f, feet.z}, 0.95f, 0.03f, 0.95f,
                             Color{20, 22, 26, 110});
                }

                // Generated articulated character: cylinder limbs, sphere
                // joints/head/hands, box torso/kit — posed from body state
                // (walk cycle, crouch, lean, weapon grip).
                {
                    const float crouchA = e.crouchAmt;
                    // Dodge-roll: tuck forward mid-roll (remote pose timer).
                    const float dodgeProg =
                        e.dodgeT > 0.0f ? ClampF(1.0f - e.dodgeT / kDodgeDuration, 0.0f, 1.0f) : 0.0f;
                    const float dodgeCurve = std::sin(dodgeProg * 3.14159265f);
                    const float bp = e.body.pitch + dodgeCurve * 0.85f;
                    float hSpd = std::sqrt(e.body.vel.x * e.body.vel.x + e.body.vel.z * e.body.vel.z);
                    float moveAmp = ClampF(hSpd / 4.5f, 0.0f, 1.0f);
                    if (!e.body.grounded) moveAmp = std::min(moveAmp, 0.35f);
                    if (e.body.swimming) moveAmp *= 0.45f;
                    const float ph = e.walkPhase;
                    const float bobOff = std::sin(ph * 2.0f) * 0.018f * moveAmp;
                    const float hipY = 0.92f - crouchA * 0.37f - dodgeCurve * 0.18f;
                    const float shoulderY = 1.42f - crouchA * 0.30f - dodgeCurve * 0.12f;
                    const float headY = 1.60f - crouchA * 0.32f - dodgeCurve * 0.16f;
                    auto W = [&](float x, float y, float z) {
                        return feet + right * (x + e.leanVal * 0.18f * (y / 1.4f)) +
                               Vec3{0, y + bobOff, 0} + fwd * z;
                    };
                    auto limb = [&](const Vec3 &a, const Vec3 &b, float r1, float r2, Color col) {
                        DrawCylinderEx(ToRay(a), ToRay(b), r1, r2, 10, col);
                    };
                    const Color pants{54, 58, 68, 255};
                    const Color pantsDk{42, 45, 54, 255};
                    const Color skin{232, 190, 150, 255};
                    const Color kit{48, 52, 48, 255};
                    const Color boot{40, 36, 32, 255};

                    // Legs: thigh + shin + boot with a walk-cycle knee bend.
                    for (int side = 0; side < 2; side++) {
                        const float sd = side == 0 ? 1.0f : -1.0f;
                        const float p = ph + (side == 0 ? 0.0f : 3.14159f);
                        float a1 = std::sin(p) * 0.55f * moveAmp + crouchA * 0.95f +
                                   (e.body.grounded ? 0.0f : 0.30f);
                        float bendWalk = moveAmp * 0.55f * std::max(0.0f, std::sin(p - 1.2f));
                        float a2 = a1 - crouchA * 0.95f - bendWalk +
                                   (e.body.grounded ? 0.0f : -0.40f);
                        Vec3 hip = W(sd * 0.16f, hipY, 0.0f);
                        Vec3 knee = hip + fwd * (std::sin(a1) * 0.44f) +
                                    Vec3{0, -std::cos(a1) * 0.44f, 0};
                        Vec3 ankle = knee + fwd * (std::sin(a2) * 0.44f) +
                                     Vec3{0, -std::cos(a2) * 0.44f, 0};
                        limb(hip, knee, 0.088f, 0.068f, pants);
                        limb(knee, ankle, 0.062f, 0.047f, pantsDk);
                        DrawSphereEx(ToRay(knee), 0.066f, 8, 10, pants);
                        if (realDetail)
                            DrawBoxOriented(knee + fwd * 0.045f, yaw, a1 * 0.5f,
                                            {0.13f, 0.17f, 0.07f}, kit);
                        Vec3 bootC = ankle + fwd * 0.07f + Vec3{0, -0.04f, 0};
                        DrawBoxOriented(bootC, yaw, a2 * 0.45f, {0.12f, 0.09f, 0.27f}, boot);
                    }

                    // Torso (+ vest/backpack in detail mode).
                    const float torsoPitch = bp * 0.22f + crouchA * 0.30f;
                    Vec3 torsoC = W(0.0f, (hipY + shoulderY) * 0.5f + 0.04f, 0.0f);
                    float torsoH = shoulderY - hipY + 0.34f;
                    DrawBoxOriented(torsoC, yaw, torsoPitch, {0.58f, torsoH, 0.34f}, torsoCol);
                    Vec3 fwdT = fwd * std::cos(torsoPitch) + Vec3{0, 1, 0} * std::sin(torsoPitch);
                    // Plate carrier for everyone; backpack + pouches near.
                    DrawBoxOriented(torsoC + fwdT * 0.20f, yaw, torsoPitch,
                                    {0.48f, torsoH * 0.72f, 0.08f}, kit);
                    if (realDetail) {
                        DrawBoxOriented(torsoC - fwdT * 0.24f, yaw, torsoPitch,
                                        {0.42f, torsoH * 0.60f, 0.16f}, kit);
                        DrawBoxOriented(torsoC + fwdT * 0.26f + right * 0.13f, yaw, torsoPitch,
                                        {0.16f, 0.20f, 0.07f}, kit);
                        DrawBoxOriented(torsoC + fwdT * 0.26f - right * 0.13f, yaw, torsoPitch,
                                        {0.16f, 0.20f, 0.07f}, kit);
                    }

                    // Head: sphere + helmet (detail) or team cap.
                    Vec3 headC = W(0.0f, headY, 0.03f) + fwd * (bp * 0.04f) +
                                 Vec3{0, bp * 0.03f, 0};
                    DrawSphereEx(ToRay(headC), 0.155f, 10, 12, skin);
                    // Combat helmet + goggles for every soldier.
                    DrawBoxOriented(headC + Vec3{0, 0.10f, 0} + fwd * 0.01f, yaw,
                                    bp * 0.4f,
                                    realDetail ? Vec3{0.38f, 0.18f, 0.40f} : Vec3{0.36f, 0.15f, 0.38f},
                                    Color{58, 64, 54, 255});
                    DrawBoxOriented(headC + Vec3{0, 0.03f, 0} + fwd * 0.135f, yaw,
                                    bp * 0.4f, {0.25f, 0.07f, 0.05f},
                                    Color{18, 20, 24, 255});

                    // Arms posed on the weapon (grip/forend), knife guard,
                    // grenade wound back, free arm counter-swings.
                    Vec3 Bd = ForwardFromYawPitch(yaw, bp);
                    Vec3 gunG = W(0.18f, shoulderY - 0.05f, 0.40f);
                    Vec3 shR = W(0.33f, shoulderY, 0.0f);
                    Vec3 shL = W(-0.33f, shoulderY, 0.0f);
                    const bool isKnife = e.weapon == WeaponId::Knife;
                    const bool isGrenade = e.weapon == WeaponId::Grenade;
                    Vec3 handR, handL;
                    if (isKnife) handR = W(0.34f, shoulderY + 0.17f, 0.33f);
                    else if (isGrenade) handR = W(0.36f, shoulderY + 0.24f, -0.30f);
                    else handR = gunG - Bd * 0.03f;
                    if (e.weapon == WeaponId::Pistol && !isKnife && !isGrenade) {
                        handL = gunG + Bd * 0.07f - right * 0.04f;
                    } else if (!isKnife && !isGrenade) {
                        handL = gunG + Bd * (e.weapon == WeaponId::Sniper ? 0.46f : 0.36f);
                    } else {
                        handL = W(-0.38f, shoulderY - 0.55f, std::sin(ph) * 0.32f * moveAmp);
                    }
                    Vec3 elR = (shR + handR) * 0.5f + Vec3{0, -0.15f, 0} + right * 0.10f;
                    Vec3 elL = (shL + handL) * 0.5f +
                               Vec3{0, (isKnife || isGrenade) ? -0.10f : -0.13f, 0} - right * 0.08f;
                    limb(shR, elR, 0.066f, 0.054f, torsoCol);
                    limb(elR, handR, 0.050f, 0.042f, torsoCol);
                    limb(shL, elL, 0.066f, 0.054f, torsoCol);
                    limb(elL, handL, 0.050f, 0.042f, torsoCol);
                    DrawSphereEx(ToRay(elR), 0.052f, 8, 10, torsoCol);
                    DrawSphereEx(ToRay(elL), 0.052f, 8, 10, torsoCol);
                    DrawSphereEx(ToRay(handR), 0.056f, 8, 10, skin);
                    DrawSphereEx(ToRay(handL), 0.056f, 8, 10, skin);

                    // Generated weapon mesh held in the hands.
                    Vec3 U2 = Normalize(Cross(right, Bd));
                    const Color gunCol{38, 40, 46, 255};
                    const Color accent{96, 100, 110, 255};
                    Vec3 tip = gunG + Bd * 0.75f;
                    auto gunBox = [&](Vec3 c, Vec3 size, Color col, float extraPitch = 0.0f) {
                        DrawBoxOriented(c, yaw, bp + extraPitch, size, col);
                    };
                    if (isKnife) {
                        limb(handR - Bd * 0.07f, handR + Bd * 0.09f, 0.023f, 0.023f,
                             Color{96, 68, 44, 255});
                        Vec3 bladeDir = Normalize(Bd * 0.82f + U2 * 0.5f);
                        DrawBoxOriented(handR + bladeDir * 0.30f, yaw, bp - 0.55f,
                                        {0.02f, 0.06f, 0.46f}, Color{205, 212, 224, 255});
                    } else if (isGrenade) {
                        limb(handR + Vec3{0, -0.06f, 0}, handR + Vec3{0, 0.05f, 0},
                             0.056f, 0.056f, Color{66, 76, 54, 255});
                        limb(handR + Vec3{0, 0.05f, 0}, handR + Vec3{0, 0.10f, 0},
                             0.022f, 0.022f, accent);
                    } else if (e.weapon == WeaponId::Pistol) {
                        gunBox(gunG + Bd * 0.07f, {0.055f, 0.075f, 0.24f}, gunCol);
                        gunBox(gunG - Bd * 0.03f - U2 * 0.09f, {0.05f, 0.15f, 0.07f}, gunCol, 0.35f);
                        tip = gunG + Bd * 0.22f;
                    } else if (e.weapon == WeaponId::Sniper) {
                        gunBox(gunG + Bd * 0.22f, {0.075f, 0.11f, 0.82f}, gunCol);
                        limb(gunG + Bd * 0.55f, gunG + Bd * 1.05f, 0.021f, 0.018f, accent);
                        limb(gunG + U2 * 0.105f - Bd * 0.06f, gunG + U2 * 0.105f + Bd * 0.30f,
                             0.033f, 0.033f, Color{24, 26, 30, 255});
                        gunBox(gunG - Bd * 0.32f, {0.06f, 0.10f, 0.26f}, gunCol);
                        gunBox(gunG + Bd * 0.05f - U2 * 0.10f, {0.05f, 0.13f, 0.09f}, accent, 0.25f);
                        tip = gunG + Bd * 1.05f;
                    } else { // M4
                        gunBox(gunG + Bd * 0.14f, {0.07f, 0.11f, 0.46f}, gunCol);
                        gunBox(gunG + Bd * 0.42f, {0.064f, 0.09f, 0.30f}, gunCol);
                        limb(gunG + Bd * 0.55f, gunG + Bd * 0.74f, 0.021f, 0.021f, accent);
                        gunBox(gunG - Bd * 0.26f, {0.06f, 0.10f, 0.24f}, gunCol);
                        gunBox(gunG + Bd * 0.02f - U2 * 0.12f, {0.05f, 0.17f, 0.08f}, accent, 0.30f);
                        gunBox(gunG + Bd * 0.28f + U2 * 0.10f, {0.02f, 0.05f, 0.05f},
                               Color{220, 70, 60, 255});
                        tip = gunG + Bd * 0.74f;
                    }
                    if (e.muzzle > 0.0f && !isKnife && !isGrenade) {
                        DrawBoxOriented(tip, yaw, bp, {0.07f, 0.3f, 0.12f},
                                        Color{255, 190, 80, 255});
                        DrawBoxOriented(tip, yaw, bp, {0.3f, 0.07f, 0.12f},
                                        Color{255, 225, 140, 255});
                    }
                }
            }
        }

        // Corpses: randomized topples (backward / faceplant / sideways)
        // with splayed limbs, a ground slide, dust on impact, and a
        // sometimes-dropped weapon; they sink away after ~10 s.
        EnsureUnitCube();
        for (const Corpse &c : corpses) {
            const double ageD = now - c.bornAt;
            if (ageD < 0.0 || ageD > 10.0) continue;
            const float cullD = forShadow ? 190.0f : 240.0f;
            if (LengthSq(c.pos - camPos) > cullD * cullD) continue;
            const float age = static_cast<float>(ageD);
            const float t01 = ClampF(age / c.fallDur, 0.0f, 1.0f);
            const float ease = t01 * t01 * (3.0f - 2.0f * t01);
            float th = c.fallSign * c.fallMax * ease;
            if (age > c.fallDur) {
                const float bt = age - c.fallDur;
                th += c.fallSign * std::sin(bt * 15.0f) * std::exp(-bt * 5.0f) * 0.06f;
            }
            const float sink = age > 8.5f ? (age - 8.5f) / 1.5f * 0.55f : 0.0f;
            const float yawNow = c.yaw + (c.seedA - 0.5f) * 0.7f * ease; // settle twist
            Vec3 fwd0{std::sin(yawNow), 0.0f, -std::cos(yawNow)};
            Vec3 right0 = RightFromYaw(yawNow);
            const Vec3 axis = (c.fallAxisKind < 2) ? right0 : fwd0;
            auto Rot = [](const Vec3 &v, const Vec3 &ax, float a) {
                const float ca = std::cos(a), sa = std::sin(a);
                return v * ca + Cross(ax, v) * sa + ax * (Dot(ax, v) * (1.0f - ca));
            };
            Vec3 uy = Rot(Vec3{0, 1, 0}, axis, th);
            Vec3 fz = Rot(fwd0, axis, th);
            Vec3 rx = Rot(right0, axis, th);
            Vec3 slideDir = Cross(axis, Vec3{0, 1, 0}) * c.fallSign;
            Vec3 slideOff{0, 0, 0};
            {
                const float sl = Length(slideDir);
                if (sl > 0.001f) {
                    const float st = ClampF((age - c.fallDur) / 0.4f, 0.0f, 1.0f);
                    const float se = 1.0f - (1.0f - st) * (1.0f - st);
                    slideOff = (slideDir / sl) * (c.slideDist * se);
                }
            }
            Vec3 base = c.pos + slideOff - Vec3{0, sink, 0};
            auto W = [&](float x, float y, float z) {
                return base + rx * x + uy * y + fz * z;
            };
            auto CBox = [&](const Vec3 &center, const Vec3 &size, Color col) {
                unitCubeMat.maps[MATERIAL_MAP_DIFFUSE].color = col;
                Matrix m{};
                m.m0 = rx.x * size.x; m.m1 = rx.y * size.x; m.m2 = rx.z * size.x; m.m3 = 0.0f;
                m.m4 = uy.x * size.y; m.m5 = uy.y * size.y; m.m6 = uy.z * size.y; m.m7 = 0.0f;
                m.m8 = fz.x * size.z; m.m9 = fz.y * size.z; m.m10 = fz.z * size.z; m.m11 = 0.0f;
                m.m12 = center.x; m.m13 = center.y; m.m14 = center.z; m.m15 = 1.0f;
                DrawMesh(unitCubeMesh, unitCubeMat, m);
            };
            const Color pants{54, 58, 68, 255};
            const Color pantsDk{42, 45, 54, 255};
            const Color skin{232, 190, 150, 255};
            const Color kit{48, 52, 48, 255};
            const Color boot{40, 36, 32, 255};
            auto limb = [&](const Vec3 &a, const Vec3 &b, float r1, float r2, Color col) {
                DrawCylinderEx(ToRay(a), ToRay(b), r1, r2, 10, col);
            };
            for (int side = 0; side < 2; side++) {
                const float sd = side == 0 ? 1.0f : -1.0f;
                const float seed = side == 0 ? c.seedA : c.seedB;
                const float seed2 = side == 0 ? c.seedB : c.seedA;
                const float a1 = -0.15f + seed * 0.85f;
                const float a2 = a1 - 0.15f - seed2 * 0.8f;
                Vec3 hip = W(sd * (0.16f + seed * 0.05f), 0.92f, 0.0f);
                Vec3 knee = hip + fz * (std::sin(a1) * 0.44f) + uy * (-std::cos(a1) * 0.44f);
                Vec3 ankle = knee + fz * (std::sin(a2) * 0.44f) + uy * (-std::cos(a2) * 0.44f);
                limb(hip, knee, 0.088f, 0.068f, pants);
                limb(knee, ankle, 0.062f, 0.047f, pantsDk);
                DrawSphereEx(ToRay(knee), 0.066f, 8, 10, pants);
                if (realDetail) CBox(knee + fz * 0.06f, {0.13f, 0.17f, 0.07f}, kit);
                CBox(ankle + fz * 0.07f - uy * 0.04f, {0.12f, 0.09f, 0.27f}, boot);
            }
            Vec3 torsoC = W(0.0f, 1.17f, 0.0f);
            CBox(torsoC, {0.58f, 0.84f, 0.34f}, c.team);
            CBox(torsoC + fz * 0.20f, {0.48f, 0.60f, 0.08f}, kit);
            Vec3 headC = W((c.seedB - 0.5f) * 0.16f * ease, 1.62f, 0.03f); // head lolls
            DrawSphereEx(ToRay(headC), 0.155f, 10, 12, skin);
            CBox(headC + uy * 0.10f + fz * 0.01f, {0.37f, 0.17f, 0.39f}, Color{58, 64, 54, 255});
            CBox(headC + fz * 0.135f + uy * 0.03f, {0.25f, 0.07f, 0.05f}, Color{18, 20, 24, 255});
            Vec3 shR = W(0.33f, 1.42f, 0.0f);
            Vec3 shL = W(-0.33f, 1.42f, 0.0f);
            Vec3 handR = W(0.40f + c.seedA * 0.55f, 0.85f + (1.0f - c.seedB) * 0.55f,
                           0.05f + c.seedB * 0.5f);
            Vec3 handL = W(-0.38f - c.seedB * 0.5f, 0.9f + c.seedA * 0.5f,
                           -0.15f + c.seedA * 0.45f);
            if (c.seedA > 0.78f) handR = W(0.42f, 0.88f, -0.12f); // pinned under the hip
            Vec3 elR = (shR + handR) * 0.5f - uy * 0.12f + rx * 0.08f;
            Vec3 elL = (shL + handL) * 0.5f - uy * 0.12f - rx * 0.08f;
            limb(shR, elR, 0.066f, 0.054f, c.team);
            limb(elR, handR, 0.05f, 0.042f, c.team);
            limb(shL, elL, 0.066f, 0.054f, c.team);
            limb(elL, handL, 0.05f, 0.042f, c.team);
            DrawSphereEx(ToRay(handR), 0.056f, 8, 10, skin);
            DrawSphereEx(ToRay(handL), 0.056f, 8, 10, skin);
            const Color gunCol{38, 40, 46, 255};
            const Vec3 grip = c.dropped ? W(0.62f, 0.14f, 0.35f) : handR;
            const Vec3 wdir = c.dropped ? Normalize(fz + rx * ((c.seedA - 0.5f) * 1.2f)) : fz;
            if (c.weapon == WeaponId::Knife) {
                limb(grip, grip + wdir * 0.3f + uy * 0.06f, 0.02f, 0.011f, Color{205, 212, 224, 255});
            } else if (c.weapon == WeaponId::Grenade) {
                limb(grip, grip + uy * 0.12f, 0.055f, 0.055f, Color{66, 76, 54, 255});
            } else {
                const float bl = c.weapon == WeaponId::Sniper ? 0.95f
                                 : (c.weapon == WeaponId::Pistol ? 0.22f : 0.65f);
                limb(grip - wdir * 0.15f, grip + wdir * bl, 0.035f, 0.03f, gunCol);
            }
        }

        // Sniper pickup bobbing over the centre platform.
        if (sniperAvailable) {
            Vec3 base = kSniperPickupPos;
            DrawCube(ToRay(base + Vec3{0, 0.03f, 0}), 1.7f, 0.05f, 1.7f, Color{255, 190, 60, 130});
            float bob = std::sin(static_cast<float>(now) * 2.4f) * 0.07f;
            Vec3 pc = base + Vec3{0, 0.62f + bob, 0};
            float spin = static_cast<float>(now) * 1.4f;
            DrawBoxOriented(pc, spin, 0.3f, {0.11f, 0.15f, 1.55f}, Color{32, 34, 40, 255});
            DrawBoxOriented(pc + Vec3{0, 0.13f, 0.05f}, spin, 0.3f, {0.06f, 0.07f, 0.42f},
                            Color{20, 22, 26, 255});
        }
        // Health packs dropped on death (bobbing white kit + red crescent).
        EnsureHealthCrescent();
        for (const auto &kv : healthPickupsFx) {
            const Vec3 &hpPos = kv.second;
            float bob = std::sin(static_cast<float>(now) * 2.6f + static_cast<float>(kv.first)) * 0.06f;
            Vec3 pc = hpPos + Vec3{0, 0.42f + bob, 0};
            float spin = static_cast<float>(now) * 1.2f + static_cast<float>(kv.first % 7);
            DrawCube(ToRay(hpPos + Vec3{0, 0.03f, 0}), 1.1f, 0.05f, 1.1f, Color{120, 230, 150, 90});
            DrawBoxOriented(pc, spin, 0.0f, {0.46f, 0.26f, 0.46f}, Color{240, 244, 248, 255});
            DrawBoxOriented(pc + Vec3{0, 0.15f, 0}, spin, 0.0f, {0.3f, 0.04f, 0.09f},
                            Color{150, 158, 166, 255});
            if (healthCrescentMesh.vaoId != 0) {
                rlDisableBackfaceCulling();
                Matrix cm = MatrixMultiply(MatrixTranslate(pc.x, pc.y + 0.16f, pc.z),
                                           MatrixRotateY(spin));
                DrawMesh(healthCrescentMesh, healthCrescentMat, cm);
                rlEnableBackfaceCulling();
            }
        }
        // Armor vests at random map spawns (bobbing olive plate carrier).
        for (const auto &kv : armorPickupsFx) {
            const Vec3 &apPos = kv.second;
            float bob = std::sin(static_cast<float>(now) * 2.2f +
                                 static_cast<float>(kv.first) * 1.7f) * 0.06f;
            Vec3 pc = apPos + Vec3{0, 0.45f + bob, 0};
            float spin = static_cast<float>(now) * 1.1f + static_cast<float>(kv.first % 5);
            Vec3 fwd{std::sin(spin), 0.0f, -std::cos(spin)};
            Vec3 right = RightFromYaw(spin);
            DrawCube(ToRay(apPos + Vec3{0, 0.03f, 0}), 1.15f, 0.05f, 1.15f, Color{110, 160, 220, 90});
            DrawBoxOriented(pc, spin, 0.0f, {0.5f, 0.36f, 0.3f}, Color{66, 76, 54, 255});
            DrawBoxOriented(pc + fwd * 0.17f, spin, 0.0f, {0.42f, 0.3f, 0.06f}, Color{48, 56, 40, 255});
            DrawBoxOriented(pc + Vec3{0, 0.21f, 0}, spin, 0.0f, {0.3f, 0.05f, 0.12f},
                            Color{84, 96, 68, 255});
            DrawBoxOriented(pc + fwd * 0.18f + right * 0.14f, spin, 0.0f, {0.13f, 0.16f, 0.06f},
                            Color{84, 96, 68, 255});
            DrawBoxOriented(pc + fwd * 0.18f - right * 0.14f, spin, 0.0f, {0.13f, 0.16f, 0.06f},
                            Color{84, 96, 68, 255});
        }
        // Grenades in flight (tumbling olive body).
        for (auto &kv : grenadesFx) {
            const GrenadeFx &g = kv.second;
            float spin = g.age * 9.0f;
            DrawBoxOriented(g.pos, spin, spin * 0.7f, {0.09f, 0.15f, 0.09f}, Color{66, 76, 54, 255});
            float blink = std::sin(static_cast<float>(now) * 22.0f) > 0.0f ? 1.0f : 0.25f;
            DrawCube(ToRay(g.pos + Vec3{0, 0.09f, 0}), 0.045f, 0.045f, 0.045f,
                     Color{static_cast<uint8_t>(230 * blink), 60, 40, 255});
        }
        }; // DrawSolidWorld

        BeginDrawing();

        // Shadow pass: render the solid world from the light into the depth map.
        Matrix lightViewProj{};
        if (shadowsReady) {
            Camera3D lightCam{};
            lightCam.position = ToRay(camPos - lightDirV * 95.0f);
            lightCam.target = ToRay(camPos);
            lightCam.up = {0, 1, 0};
            lightCam.projection = CAMERA_ORTHOGRAPHIC;
            lightCam.fovy = 190.0f;
            BeginTextureMode(shadowMapRT);
            ClearBackground(WHITE);
            BeginMode3D(lightCam);
            lightViewProj = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
            DrawSolidWorld(true);
            EndMode3D();
            EndTextureMode();
        }

        const bool realisticOn = settings.realisticGraphics && gfx.ready;
        ClearBackground(realisticOn ? Color{178, 205, 226, 255} : Color{116, 152, 186, 255});

        BeginMode3D(cam);
        {   // Depth precision: raylib's default near/far (0.01/1000) leaves
            // ~1 m of depth ambiguity at 400 m, so near-coplanar ground
            // decals/numbers shimmer (flashing). Use near=0.15, far=9000 for
            // the main pass only (the shadow pass keeps its own frustum).
            const double zNear = 0.15, zFar = 9000.0;
            const double aspect = static_cast<double>(sw) / static_cast<double>(sh);
            const double top = zNear * std::tan(static_cast<double>(cam.fovy) * 0.5 * (3.14159265 / 180.0));
            const double right = top * aspect;
            rlMatrixMode(RL_PROJECTION);
            rlLoadIdentity();
            rlFrustum(-right, right, -top, top, zNear, zFar);
            rlMatrixMode(RL_MODELVIEW);
        }
        if (realisticOn) {
            // Gradient sky dome centred on the camera, plus sun and cloud puffs.
            // Drawn first with the depth mask off; the solid world overwrites it.
            auto LerpSky = [](Color a, Color b, float t) -> Color {
                t = ClampF(t, 0.0f, 1.0f);
                return {static_cast<uint8_t>(a.r + (b.r - a.r) * t),
                        static_cast<uint8_t>(a.g + (b.g - a.g) * t),
                        static_cast<uint8_t>(a.b + (b.b - a.b) * t), 255};
            };
            const Color horizon{178, 205, 226, 255};
            const Color midSky{112, 160, 198, 255};
            const Color zenith{58, 96, 150, 255};
            auto SkyColor = [&](float elev) -> Color {
                float e = std::max(0.0f, elev);
                return e < 0.32f ? LerpSky(horizon, midSky, e / 0.32f)
                                 : LerpSky(midSky, zenith, (e - 0.32f) / 0.68f);
            };
            const float skyR = 420.0f;
            auto SkyPoint = [&](float elev, float az) -> Vec3 {
                return {camPos.x + std::cos(elev) * std::sin(az) * skyR,
                        camPos.y + std::sin(elev) * skyR,
                        camPos.z + std::cos(elev) * std::cos(az) * skyR};
            };
            rlDisableDepthMask();
            rlDisableBackfaceCulling();
            rlBegin(RL_TRIANGLES);
            const int rings = 12, slices = 24;
            for (int j = 0; j < rings; j++) {
                float e0 = -0.06f + 1.12f * static_cast<float>(j) / rings;
                float e1 = -0.06f + 1.12f * static_cast<float>(j + 1) / rings;
                Color c0 = SkyColor(e0), c1 = SkyColor(e1);
                for (int i = 0; i < slices; i++) {
                    float a0 = -kPi + 2.0f * kPi * static_cast<float>(i) / slices;
                    float a1 = -kPi + 2.0f * kPi * static_cast<float>(i + 1) / slices;
                    Vec3 p00 = SkyPoint(e0, a0), p01 = SkyPoint(e0, a1);
                    Vec3 p10 = SkyPoint(e1, a0), p11 = SkyPoint(e1, a1);
                    auto Tri = [](const Vec3 &p, Color c) {
                        rlColor4ub(c.r, c.g, c.b, c.a);
                        rlVertex3f(p.x, p.y, p.z);
                    };
                    Tri(p00, c0); Tri(p10, c1); Tri(p11, c1);
                    Tri(p00, c0); Tri(p11, c1); Tri(p01, c0);
                }
            }
            rlEnd();
            Vec3 sunPos = camPos - lightDirV * 360.0f;
            DrawSphere(ToRay(sunPos), 26.0f, Color{255, 240, 200, 70});
            DrawSphere(ToRay(sunPos), 13.0f, Color{255, 246, 214, 255});
            // Light shafts: additive god-ray quads streaming along the sun
            // direction around the camera (brighter when facing the sun).
            if (settings.lightShafts && state == AppState::InGame) {
                float faceSun = std::max(0.0f, Dot(camFwd, Normalize(lightDirV * -1.0f)));
                float bright = 0.25f + 0.75f * std::pow(faceSun, 1.5f);
                Vec3 shaftSide = Cross(lightDirV, camFwd);
                if (LengthSq(shaftSide) < 0.01f) shaftSide = camRight;
                shaftSide = Normalize(shaftSide);
                rlDisableDepthMask();
                BeginBlendMode(BLEND_ADDITIVE);
                rlBegin(RL_QUADS);
                for (int i = 0; i < 26; i++) {
                    uint32_t h = static_cast<uint32_t>(i + 1) * 2654435761u;
                    float a = static_cast<float>(h % 628) / 100.0f;
                    float rad = 14.0f + static_cast<float>((h >> 8) % 70);
                    Vec3 c = camPos + camRight * (std::cos(a) * rad) +
                             Vec3{0, 1, 0} * (24.0f + static_cast<float>((h >> 16) % 30)) +
                             camFwd * (std::sin(a) * rad);
                    float halfW = 1.2f + static_cast<float>((h >> 4) % 25) / 10.0f;
                    uint8_t alpha = static_cast<uint8_t>(26.0f * bright);
                    rlColor4ub(255, 226, 170, alpha);
                    Vec3 t0 = c - lightDirV * 55.0f - shaftSide * halfW;
                    Vec3 t1 = c - lightDirV * 55.0f + shaftSide * halfW;
                    Vec3 b0 = c + lightDirV * 95.0f - shaftSide * halfW * 1.7f;
                    Vec3 b1 = c + lightDirV * 95.0f + shaftSide * halfW * 1.7f;
                    rlVertex3f(t0.x, t0.y, t0.z);
                    rlVertex3f(t1.x, t1.y, t1.z);
                    rlVertex3f(b1.x, b1.y, b1.z);
                    rlVertex3f(b0.x, b0.y, b0.z);
                }
                rlEnd();
                EndBlendMode();
                rlEnableDepthMask();
            }
            for (int i = 0; i < 8; i++) {
                float ang = 2.39996f * static_cast<float>(i);
                float rad = 170.0f + 35.0f * static_cast<float>(i % 3);
                float drift = std::sin(static_cast<float>(now) * 0.01f + static_cast<float>(i)) * 8.0f;
                Vec3 cc{std::cos(ang) * rad + drift, 54.0f + 9.0f * static_cast<float>(i % 3),
                        std::sin(ang) * rad};
                Color cloud{245, 248, 252, 150};
                DrawSphere(ToRay(cc), 9.0f, cloud);
                DrawSphere(ToRay(cc + Vec3{8, 1, 2}), 6.5f, cloud);
                DrawSphere(ToRay(cc + Vec3{-8, 0, -2}), 7.0f, cloud);
            }
            rlEnableDepthMask();
            rlEnableBackfaceCulling();
        }
        if (shadowsReady) {
            rlEnableShader(shadowShader.id);
            const int slot = 10;
            rlActiveTextureSlot(slot);
            rlEnableTexture(shadowMapRT.depth.id);
            rlSetUniform(shadowMapLoc, &slot, SHADER_UNIFORM_INT, 1);
            SetShaderValueMatrix(shadowShader, lightVPLoc, lightViewProj);
            Vector3 viewPos = ToRay(camPos);
            SetShaderValue(shadowShader, shadowShader.locs[SHADER_LOC_VECTOR_VIEW], &viewPos,
                           SHADER_UNIFORM_VEC3);
            int pcfR = realisticOn ? 2 : 1;
            int fogOn = realisticOn ? 1 : 0;
            float fogD = realisticOn ? 0.0085f : 0.0f;
            float fogC[4] = {0.70f, 0.80f, 0.89f, 1.0f};
            SetShaderValue(shadowShader, pcfRadiusLoc, &pcfR, SHADER_UNIFORM_INT);
            SetShaderValue(shadowShader, fogColorLoc, fogC, SHADER_UNIFORM_VEC4);
            SetShaderValue(shadowShader, fogDensityLoc, &fogD, SHADER_UNIFORM_FLOAT);
            SetShaderValue(shadowShader, fogEnabledLoc, &fogOn, SHADER_UNIFORM_INT);
        }
        DrawSolidWorld(false);
        if (shadowsReady) rlDisableShader();

        // Tracers.
        for (const TracerFx &t : tracers) {
            float a = t.life / std::max(t.maxLife, 0.001f);
            Vec3 mid = (t.from + t.to) * 0.5f;
            Vec3 dirv = t.to - t.from;
            float len = Length(dirv);
            if (len < 0.01f) continue;
            float yaw = std::atan2(dirv.x, -dirv.z);
            float pitch = std::asin(ClampF(dirv.y / len, -1.0f, 1.0f));
            Color col = t.color;
            col.a = static_cast<uint8_t>(255.0f * a);
            DrawBoxOriented(mid, yaw, pitch, {0.035f, 0.035f, len}, col);
        }
        // Particles.
        for (const Particle &p : particles) {
            Color col = p.color;
            col.a = static_cast<uint8_t>(255.0f * (p.life / std::max(p.maxLife, 0.001f)));
            DrawCube(ToRay(p.pos), p.size, p.size, p.size, col);
        }

        // First-person viewmodel weapon (hidden while driving).
        if ((state == AppState::InGame || state == AppState::Paused) && localAlive &&
            drivingVehicle < 0) {
            float bobPhase = localBody.walkPhase;
            float bobY = std::sin(bobPhase * 2.0f) * 0.012f;
            float bobX = std::cos(bobPhase) * 0.008f;
            if (!localBody.grounded) { bobY *= 0.3f; bobX *= 0.3f; }
            float dodgeProgVm = localBody.dodgeT > 0.0f
                                    ? ClampF(1.0f - localBody.dodgeT / kDodgeDuration, 0.0f, 1.0f)
                                    : 0.0f;
            float dodgeCurveVm = std::sin(dodgeProgVm * 3.14159265f);
            float dodgeLatVm = dodgeProgVm > 0.0f
                                   ? Dot(localBody.dodgeDir, RightFromYaw(localBody.yaw))
                                   : 0.0f;
            float rt = reloadDuration > 0.0f ? reloadDuration : CurDef().reloadTime;
            float reloadDip = (reloadTimer > 0.0f && rt > 0.0f)
                                  ? std::sin((1.0f - reloadTimer / rt) * 3.14159f) * 0.16f : 0.0f;
            Vec3 gunBase = camPos + camRight * (0.24f + bobX + leanVal * 0.05f) +
                           camUp * (-0.21f + bobY - reloadDip - dodgeCurveVm * 0.06f) +
                           camFwd * (0.54f - recoil * 0.07f - gunKick * 0.045f);
            float pitch = localBody.pitch + recoil * 0.03f + recoilPitchOff * 0.7f + gunKick * 0.012f;
            Color gunCol{42, 44, 50, 255};
            Color accent{96, 100, 110, 255};
            // FBX viewmodel (ufbx) when one is loaded for this weapon; the
            // box branches below remain the fallback. The muzzle-flash
            // block after the chain is shared by both paths.
            const WeaponId drawWeapon = vmTunerOpen ? vmTunerWeapon : localWeapon;
            FbxViewmodel &vm = viewmodels[static_cast<size_t>(drawWeapon)];
            bool usedFbx = false;
            // Scoped sniper: hide the weapon entirely, scope UI only.
            const bool scopedSniper = drawWeapon == WeaponId::Sniper &&
                                      adsAmount > 0.6f && !vmTunerOpen;
            if (vm.ready && !scopedSniper) {
                usedFbx = true;
                float extraYaw = 0.0f, extraPitch = 0.0f;
                float extraRoll = -camRoll * 1.8f + dodgeCurveVm * 0.45f * dodgeLatVm;
                if (drawWeapon == WeaponId::Knife && vm.player.swingAnim < 0 && swingTimer > 0.0f) {
                    // No swing animation in the pack: swing procedurally.
                    float swing = 1.0f - swingTimer / WeaponDefOf(WeaponId::Knife).fireInterval;
                    float chop = std::sin(swing * 3.14159f);
                    extraYaw = -chop * 0.7f;
                    extraPitch = -chop * 0.4f;
                    extraRoll += chop * 0.9f;
                }
                Vec3 origin = gunBase + camRight * settings.vmOffX[static_cast<size_t>(drawWeapon)] +
                              camUp * settings.vmOffY[static_cast<size_t>(drawWeapon)] +
                              camFwd * settings.vmOffZ[static_cast<size_t>(drawWeapon)];
                if (!vmTunerOpen)
                    origin = origin * (1.0f - adsAmount) + (camPos + camFwd * 0.35f) * adsAmount;
                FbxViewmodelTune tune = VmTuneFor(drawWeapon);
                if (vmTunerOpen) {
                    // True first-person placement (exactly where the weapon
                    // sits in gameplay); wheel pulls it toward/away from the
                    // camera, drag orbits the model in place for inspection.
                    origin += camFwd * tunerPull;
                    extraYaw += tunerOrbitYaw;
                    extraPitch += tunerOrbitPitch;
                }
                Matrix placement = FbxViewmodelPlacement(ToRay(origin), ToRay(camRight),
                                                         ToRay(camUp), ToRay(-camFwd), tune,
                                                         extraYaw, extraPitch, extraRoll);
                {
                    float lhSpd = std::sqrt(localBody.vel.x * localBody.vel.x +
                                            localBody.vel.z * localBody.vel.z);
                    vm.player.wantsMoving = lhSpd > 0.8f && localBody.grounded;
                    vm.player.wantsSprint = lhSpd > 8.0f;
                    vm.player.wantsAirborne = !localBody.grounded && !localBody.swimming;
                    vm.player.wantsAds = adsAmount > 0.5f;
                }
                vm.UpdatePose(state == AppState::InGame ? dt : 0.0f);
                vm.Draw(placement);
            }
            if (scopedSniper) {
                // Scoped in: weapon hidden, scope overlay only (drawn below).
            } else if (usedFbx) {
                // FBX model drawn above; boxes skipped.
            } else if (drawWeapon == WeaponId::Knife) {
                float swing = swingTimer > 0.0f
                                  ? 1.0f - swingTimer / WeaponDefOf(WeaponId::Knife).fireInterval
                                  : 0.0f;
                float chop = swing > 0.0f ? std::sin(swing * 3.14159f) : 0.0f;
                Vec3 bladeC = gunBase + camFwd * 0.35f + camRight * (chop * 0.22f) +
                              camUp * (chop * 0.18f);
                DrawBoxOriented(bladeC, localBody.yaw - 0.18f + chop * 0.5f, pitch - 0.55f + chop * 1.5f,
                                {0.035f, 0.09f, 0.95f}, Color{205, 212, 224, 255});
                DrawBoxOriented(gunBase, localBody.yaw, pitch, {0.05f, 0.06f, 0.22f},
                                Color{70, 50, 40, 255});
            } else if (drawWeapon == WeaponId::Sniper) {
                DrawBoxOriented(gunBase, localBody.yaw, pitch, {0.09f, 0.13f, 1.15f}, gunCol);
                Vec3 barrelC = gunBase + camFwd * 0.72f + camUp * 0.02f;
                DrawBoxOriented(barrelC, localBody.yaw, pitch, {0.04f, 0.04f, 0.3f}, accent);
                Vec3 scopeC = gunBase + camUp * 0.13f - camFwd * 0.08f;
                DrawBoxOriented(scopeC, localBody.yaw, pitch, {0.055f, 0.055f, 0.34f},
                                Color{24, 26, 30, 255});
                Vec3 magC = gunBase - camFwd * 0.04f - camUp * 0.14f;
                DrawBoxOriented(magC, localBody.yaw, pitch + 0.18f, {0.055f, 0.2f, 0.09f}, accent);
            } else if (drawWeapon == WeaponId::Grenade) {
                float wind = swingTimer > 0.0f
                                 ? std::sin((1.0f - swingTimer / WeaponDefOf(WeaponId::Grenade).fireInterval) *
                                            3.14159f)
                                 : 0.0f;
                Vec3 handG = gunBase + camFwd * (0.18f + wind * 0.22f) + camUp * (wind * 0.16f - 0.05f);
                DrawBoxOriented(handG, localBody.yaw, pitch, {0.09f, 0.15f, 0.09f},
                                Color{66, 76, 54, 255});
                Vec3 pinC = handG + camUp * 0.09f;
                DrawBoxOriented(pinC, localBody.yaw, pitch, {0.02f, 0.05f, 0.02f}, accent);
            } else if (drawWeapon == WeaponId::Pistol) {
                DrawBoxOriented(gunBase, localBody.yaw, pitch, {0.075f, 0.14f, 0.4f}, gunCol);
                Vec3 barrelC = gunBase + camFwd * 0.26f + camUp * 0.03f;
                DrawBoxOriented(barrelC, localBody.yaw, pitch, {0.04f, 0.05f, 0.18f}, accent);
                Vec3 gripC = gunBase - camFwd * 0.08f - camUp * 0.15f;
                DrawBoxOriented(gripC, localBody.yaw, pitch + 0.25f, {0.055f, 0.2f, 0.08f},
                                Color{60, 52, 46, 255});
            } else {
                DrawBoxOriented(gunBase, localBody.yaw, pitch, {0.085f, 0.15f, 0.62f}, gunCol);
                Vec3 barrelC = gunBase + camFwd * 0.42f + camUp * 0.035f;
                DrawBoxOriented(barrelC, localBody.yaw, pitch, {0.045f, 0.045f, 0.34f}, accent);
                Vec3 magC = gunBase - camFwd * 0.02f - camUp * 0.16f;
                DrawBoxOriented(magC, localBody.yaw, pitch + 0.18f, {0.06f, 0.22f, 0.09f}, accent);
                Vec3 sightC = gunBase + camUp * 0.12f - camFwd * 0.05f;
                DrawBoxOriented(sightC, localBody.yaw, pitch, {0.03f, 0.07f, 0.05f},
                                Color{220, 70, 60, 255});
            }
            if (muzzleTimer > 0.0f && !scopedSniper) {
                Vec3 tip = gunBase + camFwd * (drawWeapon == WeaponId::Sniper ? 0.85f : 0.55f);
                float s = 0.16f + static_cast<float>(rand() % 100) / 500.0f;
                DrawBoxOriented(tip, localBody.yaw, localBody.pitch, {0.05f, s * 1.6f, 0.1f},
                                Color{255, 195, 90, 255});
                DrawBoxOriented(tip, localBody.yaw, localBody.pitch, {s * 1.6f, 0.05f, 0.1f},
                                Color{255, 230, 150, 255});
                DrawCube(ToRay(tip), 0.14f, 0.14f, 0.14f, Color{255, 160, 70, 220});
            }
        }
        EndMode3D();

        // Realistic colour grade: subtle warm wash + vignette (HUD drawn later stays crisp).
        if (realisticOn) {
            DrawRectangle(0, 0, static_cast<int>(sw), static_cast<int>(sh), Color{255, 190, 120, 10});
            DrawTexturePro(gfx.vignette, {0, 0, static_cast<float>(gfx.vignette.width),
                                          static_cast<float>(gfx.vignette.height)},
                           {0, 0, sw, sh}, {0, 0}, 0.0f, WHITE);
        }

        // ---- Menu screens (raygui must run inside BeginDrawing) ----
        if (state == AppState::Menu) {
            MenuContext ctx;
            ctx.servers = &serverCache;
            ctx.backendName = transport->BackendName();
            ctx.steamActive = steamActive;
            ctx.personaName = displayName;
            ctx.statusLine = statusLine;
            MenuActions actions = DrawMenuScreen(menu, ctx, settings);
            if (actions.refreshRequested) transport->RefreshDiscovery();
            if (actions.settingsChanged) {
                SetMasterVolume(settings.volume);
                settings.Save();
                EnsureMap(static_cast<MapId>(settings.mapId));
                if (!settings.playerName.empty())
                    displayName = SanitiseName(settings.playerName, displayName);
            }
            switch (actions.kind) {
            case MenuActions::Kind::PlayOffline:
                StartOffline(actions.hostBots);
                break;
            case MenuActions::Kind::HostGame: {
                std::string err;
                std::string srvName = actions.hostName.empty() ? (displayName + "'s server")
                                                               : actions.hostName;
                if (!StartHostGame(srvName, actions.hostBots, err)) {
                    statusLine = err.empty() ? "Failed to host game." : err;
                    AddToast(statusLine, 3);
                }
                break;
            }
            case MenuActions::Kind::JoinServer: {
                std::string err;
                if (!StartClientGame(actions.joinServer, err)) {
                    statusLine = err.empty() ? "Failed to connect." : err;
                    AddToast(statusLine, 3);
                }
                break;
            }
            case MenuActions::Kind::Quit:
                wantQuit = true;
                break;
            case MenuActions::Kind::None:
                break;
            }
        }


        // ---- Nameplates / health bars (screen space) ----
        if (state == AppState::InGame || state == AppState::Paused) {
            float fovRad = cam.fovy * kDeg2Rad;
            for (auto &kv : ents) {
                PlayerEnt &e = kv.second;
                if (e.id == localId || !e.alive) continue;
                if (!isHost && !e.posKnown) continue;
                if (LengthSq(e.renderPos - camPos) > 55.0f * 55.0f) continue;
                Vec3 headPos = e.renderPos + Vec3{0, e.body.crouch ? 1.75f : 2.15f, 0};
                float dist = Length(e.renderPos - camPos);
                Vector2 sp;
                if (!ProjectPoint(headPos, camPos, camRight, camUp, camFwd, fovRad, sw, sh, sp))
                    continue;
                int nameW = MeasureText(e.name.c_str(), 16);
                DrawText(e.name.c_str(), static_cast<int>(sp.x - nameW * 0.5f),
                         static_cast<int>(sp.y - 30), 16, Color{240, 244, 250, 235});
                if (dist < 45.0f) {
                    float bw = 46.0f;
                    float frac = ClampF(e.health / 100.0f, 0.0f, 1.0f);
                    DrawRectangle(static_cast<int>(sp.x - bw * 0.5f - 1), static_cast<int>(sp.y - 8),
                                  static_cast<int>(bw + 2), 7, Color{18, 20, 24, 220});
                    Color hpCol = frac > 0.5f ? Color{92, 205, 110, 255}
                                   : frac > 0.25f ? Color{235, 190, 80, 255}
                                                  : Color{230, 90, 80, 255};
                    DrawRectangle(static_cast<int>(sp.x - bw * 0.5f), static_cast<int>(sp.y - 7),
                                  static_cast<int>(bw * frac), 5, hpCol);
                }
            }
        }

        // ---- HUD ----
        if (state == AppState::InGame || state == AppState::Paused) {
            uint32_t hp = localEnt ? localEnt->health : 100;
            uint32_t armorAmt = localEnt ? localEnt->armor : 0;
            float cx = sw * 0.5f, cy = sh * 0.5f;

            if (!paused && localAlive) {
                // On-screen touch controls (drawn when touch input is active).
                if (touchMode && state == AppState::InGame && !paused) {
                    auto drawBtn = [&](float bx, float by, float r, const char *label, bool active) {
                        DrawCircle(static_cast<int>(bx), static_cast<int>(by), r,
                                   active ? Color{90, 150, 220, 120} : Color{30, 40, 58, 110});
                        DrawCircleLines(static_cast<int>(bx), static_cast<int>(by), r,
                                        Color{220, 232, 250, 200});
                        float tw = static_cast<float>(MeasureText(label, 16));
                        DrawText(label, static_cast<int>(bx - tw * 0.5f),
                                 static_cast<int>(by - 8), 16, Color{240, 246, 255, 255});
                    };
                    drawBtn(sw - 92, sh - 150, 46, "FIRE", touch.fire);
                    drawBtn(sw - 202, sh - 104, 38, "JUMP", touch.jump);
                    drawBtn(sw - 92, sh - 268, 32, "CRCH", touchCrouch);
                    drawBtn(sw - 202, sh - 234, 30, "RLD", false);
                    drawBtn(sw - 92, sh - 386, 34, "DRIVE", false);
                    drawBtn(sw - 44, 44, 24, "||", paused);
                    if (touch.moveId >= 0) {
                        DrawCircle(static_cast<int>(touch.moveOrigin.x),
                                   static_cast<int>(touch.moveOrigin.y), 52,
                                   Color{30, 40, 58, 80});
                        DrawCircle(static_cast<int>(touch.moveOrigin.x + touch.moveVec.x * 62.0f),
                                   static_cast<int>(touch.moveOrigin.y + touch.moveVec.y * 62.0f), 24,
                                   Color{200, 220, 250, 160});
                    }
                }

                // Underwater tint when the camera is below the surface.
                if (state == AppState::InGame && camPos.y < kWaterLevel) {
                    DrawRectangle(0, 0, static_cast<int>(sw), static_cast<int>(sh),
                                  Color{14, 64, 104, 105});
                }

                // Controls hint (fades after the first seconds of a match).
                if (hintTimer > 0.0f && localAlive) {
                    const char *hint = touchMode
                        ? "Left stick move \xC2\xB7 right-drag look \xC2\xB7 DRIVE button enters a car"
                        : "WASD move \xC2\xB7 F drive a car \xC2\xB7 Q/E peek \xC2\xB7 Shift sprint \xC2\xB7 C dodge (sprinting) \xC2\xB7 R reload";
                    DrawText(hint, 16, static_cast<int>(sh - 30.0f), 17, Color{235, 242, 252, 210});
                }

                // Vehicle prompt / speedometer.
                if (drivingVehicle >= 0 && drivingVehicle < static_cast<int>(vehicles.size())) {
                    const Vehicle &v = vehicles[static_cast<size_t>(drivingVehicle)];
                    char spdb[48];
                    std::snprintf(spdb, sizeof(spdb), "%d km/h", static_cast<int>(std::abs(v.speed) * 3.6f));
                    float tw = static_cast<float>(MeasureText(spdb, 30));
                    DrawText(spdb, static_cast<int>(cx - tw * 0.5f), static_cast<int>(sh - 130.0f), 30,
                             Color{255, 210, 130, 255});
                    DrawText("[F] Exit vehicle", static_cast<int>(cx - 70), static_cast<int>(sh - 100.0f), 18,
                             Color{230, 238, 250, 220});
                } else {
                    for (const Vehicle &v : vehicles) {
                        if (v.driverId == 0 && Length(v.pos - localBody.pos) < 4.0f) {
                            const char *prompt = touchMode ? "[>] Drive" : "[F] Drive";
                            float tw = static_cast<float>(MeasureText(prompt, 24));
                            DrawText(prompt, static_cast<int>(cx - tw * 0.5f),
                                     static_cast<int>(sh - 110.0f), 24, Color{255, 220, 160, 255});
                            break;
                        }
                    }
                }

                // Crosshair (hidden while driving / scoped - no shooting from cars).
                if (drivingVehicle < 0 && adsAmount < 0.65f) {
                float spd = std::sqrt(localBody.vel.x * localBody.vel.x +
                                      localBody.vel.z * localBody.vel.z);
                float gap = 7.0f + spd * 1.6f + recoil * 7.0f + bloom * 260.0f;
                float lenC = 9.0f;
                Color cc{240, 246, 255, 235};
                if (localWeapon != WeaponId::Knife) {
                    DrawLineEx({cx - gap - lenC, cy}, {cx - gap, cy}, 2.0f, cc);
                    DrawLineEx({cx + gap, cy}, {cx + gap + lenC, cy}, 2.0f, cc);
                    DrawLineEx({cx, cy - gap - lenC}, {cx, cy - gap}, 2.0f, cc);
                    DrawLineEx({cx, cy + gap}, {cx, cy + gap + lenC}, 2.0f, cc);
                }
                DrawCircle(static_cast<int>(cx), static_cast<int>(cy), 1.8f, cc);
                if (hitmarkTimer > 0.0f || killmarkTimer > 0.0f) {
                    Color hm = killmarkTimer > 0.0f ? Color{255, 90, 70, 255} : Color{255, 255, 255, 255};
                    float d1 = 8.0f, d2 = 16.0f;
                    DrawLineEx({cx - d2, cy - d2}, {cx - d1, cy - d1}, 2.5f, hm);
                    DrawLineEx({cx + d1, cy - d1}, {cx + d2, cy - d2}, 2.5f, hm);
                    DrawLineEx({cx - d2, cy + d2}, {cx - d1, cy + d1}, 2.5f, hm);
                    DrawLineEx({cx + d1, cy + d1}, {cx + d2, cy + d2}, 2.5f, hm);
                }
                }
                // Sniper scope overlay while fully aimed.
                if (localAlive && drivingVehicle < 0 && localWeapon == WeaponId::Sniper &&
                    adsAmount > 0.6f) {
                    float scr = std::min(sw, sh) * 0.40f;
                    Color dk{4, 5, 7, static_cast<uint8_t>(242.0f * adsAmount)};
                    DrawRectangle(0, 0, static_cast<int>(sw), static_cast<int>(cy - scr), dk);
                    DrawRectangle(0, static_cast<int>(cy + scr), static_cast<int>(sw),
                                  static_cast<int>(sh - cy - scr), dk);
                    DrawRectangle(0, static_cast<int>(cy - scr), static_cast<int>(cx - scr),
                                  static_cast<int>(scr * 2.0f), dk);
                    DrawRectangle(static_cast<int>(cx + scr), static_cast<int>(cy - scr),
                                  static_cast<int>(sw - cx - scr),
                                  static_cast<int>(scr * 2.0f), dk);
                    Color ln{15, 16, 18, static_cast<uint8_t>(255.0f * adsAmount)};
                    DrawCircleLinesV({cx, cy}, scr, ln);
                    DrawLineEx({cx - scr, cy}, {cx + scr, cy}, 2.0f, ln);
                    DrawLineEx({cx, cy - scr}, {cx, cy + scr}, 2.0f, ln);
                }
                if (lastDamageAge < 1.4f) {
                    float a = lastDamageRelAngle;
                    float r = 48.0f;
                    Vector2 tip{cx + std::sin(a) * r, cy - std::cos(a) * r};
                    Vector2 perp{-std::cos(a), -std::sin(a)};
                    float alpha = ClampF(1.0f - lastDamageAge / 1.4f, 0.0f, 1.0f);
                    Color dc{255, 70, 60, static_cast<uint8_t>(220.0f * alpha)};
                    DrawTriangle({tip.x + std::sin(a) * 10.0f, tip.y - std::cos(a) * 10.0f},
                                 {tip.x + perp.x * 7.0f, tip.y + perp.y * 7.0f},
                                 {tip.x - perp.x * 7.0f, tip.y - perp.y * 7.0f}, dc);
                }
            }

            // Viewmodel tuner windows (console `vmtune`): placement sliders
            // + per-action animation mapping. Title bars drag the windows;
            // the -/+ button folds them.
            if (vmTunerOpen) {
                Vector2 mp = GetMousePosition();
                auto tunerWindow = [&](const char *title, TunerWin &win, float bodyH) -> float {
                    const float th = 30.0f;
                    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
                        CheckCollisionPointRec(mp, {win.x, win.y, win.w - 34.0f, th})) {
                        win.dragging = true;
                        win.dragDX = mp.x - win.x;
                        win.dragDY = mp.y - win.y;
                    }
                    if (win.dragging) {
                        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
                            win.x = std::max(0.0f, std::min(sw - win.w, mp.x - win.dragDX));
                            win.y = std::max(0.0f, std::min(sh - th, mp.y - win.dragDY));
                        } else {
                            win.dragging = false;
                        }
                    }
                    float h = win.folded ? th : th + bodyH;
                    DrawRectangle(static_cast<int>(win.x), static_cast<int>(win.y),
                                  static_cast<int>(win.w), static_cast<int>(h),
                                  Color{12, 14, 18, 232});
                    DrawRectangle(static_cast<int>(win.x), static_cast<int>(win.y),
                                  static_cast<int>(win.w), static_cast<int>(th),
                                  Color{34, 40, 54, 245});
                    DrawRectangleLines(static_cast<int>(win.x), static_cast<int>(win.y),
                                       static_cast<int>(win.w), static_cast<int>(h),
                                       Color{120, 130, 150, 255});
                    DrawText(title, static_cast<int>(win.x + 10), static_cast<int>(win.y + 7), 17,
                             Color{240, 200, 90, 255});
                    float fb = win.x + win.w - 28.0f;
                    bool hov = CheckCollisionPointRec(mp, {fb, win.y + 4, 22, 22});
                    DrawRectangle(static_cast<int>(fb), static_cast<int>(win.y + 4), 22, 22,
                                  hov ? Color{90, 110, 140, 255} : Color{48, 56, 72, 255});
                    DrawText(win.folded ? "+" : "-", static_cast<int>(fb + 7),
                             static_cast<int>(win.y + 5), 18, Color{235, 240, 248, 255});
                    if (hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) win.folded = !win.folded;
                    return win.folded ? -1.0f : win.y + th;
                };

                const size_t ti = static_cast<size_t>(vmTunerWeapon);
                // ---- Placement window ----
                {
                    float bodyTop = tunerWindow("VIEWMODEL TUNING", tunerWinPos, kTunerBodyH);
                    if (bodyTop >= 0) {
                        const float px = tunerWinPos.x, pw = tunerWinPos.w;
                        const char *wnames[5] = {"M4", "PISTOL", "KNIFE", "SNIPER", "GRENADE"};
                        for (int i = 0; i < 5; i++) {
                            float bx = px + 12.0f + i * 63.0f;
                            bool active = static_cast<int>(vmTunerWeapon) == i;
                            DrawRectangle(static_cast<int>(bx), static_cast<int>(bodyTop + 12), 58, 24,
                                          active ? Color{205, 155, 65, 240} : Color{34, 40, 52, 230});
                            int tw = MeasureText(wnames[i], 13);
                            DrawText(wnames[i], static_cast<int>(bx + (58 - tw) * 0.5f),
                                     static_cast<int>(bodyTop + 17), 13,
                                     active ? Color{25, 20, 10, 255} : Color{200, 210, 225, 255});
                            if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
                                CheckCollisionPointRec(mp, {bx, bodyTop + 12, 58, 24})) {
                                vmTunerWeapon = static_cast<WeaponId>(i);
                                FbxViewmodel &tvm = viewmodels[static_cast<size_t>(i)];
                                if (tvm.ready) tvm.player.TriggerEquip(tvm.model);
                            }
                        }
                        {
                            FbxViewmodel &tvm = viewmodels[ti];
                            std::string st = tvm.ready ? ("FBX: " + tvm.path)
                                                       : "box preview (no FBX loaded)";
                            while (!st.empty() &&
                                   MeasureText(st.c_str(), 13) > static_cast<int>(pw) - 24)
                                st.pop_back();
                            DrawText(st.c_str(), static_cast<int>(px + 12),
                                     static_cast<int>(bodyTop + 44), 13,
                                     tvm.ready ? Color{150, 220, 160, 255}
                                               : Color{245, 190, 110, 255});
                        }
                        auto tunerSlider = [&](const char *label, float &v, float lo, float hi, float y,
                                               const char *fmt) {
                            DrawText(label, static_cast<int>(px + 12), static_cast<int>(y), 15,
                                     Color{230, 236, 245, 255});
                            const float sx = px + 12.0f, swd = pw - 116.0f, sy = y + 19.0f;
                            DrawRectangle(static_cast<int>(sx), static_cast<int>(sy),
                                          static_cast<int>(swd), 12, Color{40, 44, 54, 255});
                            float f = (v - lo) / (hi - lo);
                            DrawRectangle(static_cast<int>(sx), static_cast<int>(sy),
                                          static_cast<int>(swd * f), 12, Color{205, 155, 65, 255});
                            if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) &&
                                CheckCollisionPointRec(mp, {sx, sy - 3, swd, 18})) {
                                float nf = (mp.x - sx) / swd;
                                v = lo + std::max(0.0f, std::min(1.0f, nf)) * (hi - lo);
                                settings.Save();
                            }
                            char buf[48];
                            std::snprintf(buf, sizeof(buf), fmt, v);
                            DrawText(buf, static_cast<int>(sx + swd + 8), static_cast<int>(y + 1), 15,
                                     Color{200, 210, 225, 255});
                        };
                        const float sy0 = bodyTop + 66.0f;
                        tunerSlider("Offset X (right)", settings.vmOffX[ti], -2.0f, 2.0f, sy0, "%.2f");
                        tunerSlider("Offset Y (up)", settings.vmOffY[ti], -2.0f, 2.0f, sy0 + 48, "%.2f");
                        tunerSlider("Offset Z (forward)", settings.vmOffZ[ti], -2.0f, 2.0f, sy0 + 96, "%.2f");
                        tunerSlider("Yaw deg", settings.vmYaw[ti], -360.0f, 360.0f, sy0 + 144, "%.0f");
                        tunerSlider("Pitch deg", settings.vmPitch[ti], -360.0f, 360.0f, sy0 + 192, "%.0f");
                        tunerSlider("Roll deg", settings.vmRoll[ti], -360.0f, 360.0f, sy0 + 240, "%.0f");
                        tunerSlider("Scale", settings.vmScale[ti], 0.05f, 5.0f, sy0 + 288, "%.2f");
                        auto panelButton = [&](const char *label, float bx, float by, float bw2) -> bool {
                            bool hov = CheckCollisionPointRec(mp, {bx, by, bw2, 30});
                            DrawRectangle(static_cast<int>(bx), static_cast<int>(by),
                                          static_cast<int>(bw2), 30,
                                          hov ? Color{70, 60, 35, 255} : Color{34, 40, 52, 255});
                            int tw = MeasureText(label, 15);
                            DrawText(label, static_cast<int>(bx + (bw2 - tw) * 0.5f),
                                     static_cast<int>(by + 7), 15, Color{235, 240, 248, 255});
                            return hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
                        };
                        const float btnY = bodyTop + kTunerBodyH - 46.0f;
                        if (panelButton("Reset weapon", px + 12, btnY, 120)) {
                            settings.vmOffX[ti] = settings.vmOffY[ti] = settings.vmOffZ[ti] = 0.0f;
                            settings.vmYaw[ti] = settings.vmPitch[ti] = settings.vmRoll[ti] = 0.0f;
                            settings.vmScale[ti] = 1.0f;
                            settings.Save();
                        }
                        if (panelButton("Reset all", px + 142, btnY, 100)) {
                            for (int i = 0; i < 5; i++) {
                                settings.vmOffX[i] = settings.vmOffY[i] = settings.vmOffZ[i] = 0.0f;
                                settings.vmYaw[i] = settings.vmPitch[i] = settings.vmRoll[i] = 0.0f;
                                settings.vmScale[i] = 1.0f;
                            }
                            settings.Save();
                        }
                        if (panelButton("Done", px + pw - 78, btnY, 66)) CloseVmTuner();
                    }
                }
                // ---- Animation mapping window ----
                {
                    float bodyTop = tunerWindow("ANIMATIONS", tunerAnimWin, kTunerAnimBodyH);
                    if (bodyTop >= 0) {
                        FbxViewmodel &tvm = viewmodels[ti];
                        const float wx = tunerAnimWin.x, ww = tunerAnimWin.w;
                        DrawText(tvm.ready ? "< > cycles stacks (first position = auto-detect)."
                                           : "No FBX loaded for this weapon.",
                                 static_cast<int>(wx + 10), static_cast<int>(bodyTop + 8), 13,
                                 Color{170, 180, 200, 255});
                        auto cycleAnim = [&](int a, int dir) {
                            if (!tvm.ready) return;
                            const int n = static_cast<int>(tvm.model.animations.size());
                            if (n == 0) return;
                            int cur = settings.vmAnim[ti][a].empty()
                                          ? -1
                                          : FbxFindAnimationByName(tvm.model, settings.vmAnim[ti][a]);
                            int total = n + 1; // auto + every stack
                            int pos = cur + 1;
                            pos = ((pos + dir) % total + total) % total;
                            int nxt = pos - 1;
                            settings.vmAnim[ti][a] =
                                nxt >= 0 ? tvm.model.animations[static_cast<size_t>(nxt)].name : "";
                            settings.Save();
                            ApplyVmAnimOverrides(vmTunerWeapon);
                            if (a == 0) tvm.player.PlayIdle(tvm.model);
                        };
                        for (int a = 0; a < 12; a++) {
                            float ry = bodyTop + 30.0f + a * 25.5f;
                            DrawText(kVmAnimActions[a].label, static_cast<int>(wx + 10),
                                     static_cast<int>(ry + 3), 14, Color{230, 236, 245, 255});
                            std::string shown;
                            Color scol;
                            if (!tvm.ready) {
                                shown = "(no FBX)";
                                scol = Color{245, 190, 110, 255};
                            } else if (!settings.vmAnim[ti][a].empty()) {
                                shown = settings.vmAnim[ti][a];
                                scol = Color{150, 220, 160, 255};
                            } else {
                                int cur = tvm.player.AnimFor(kVmAnimActions[a].kind);
                                shown = cur >= 0
                                            ? ("auto: " + tvm.model.animations[static_cast<size_t>(cur)].name)
                                            : "(none)";
                                scol = Color{160, 170, 185, 255};
                            }
                            const float maxW = ww - 196.0f;
                            while (!shown.empty() && MeasureText(shown.c_str(), 13) > static_cast<int>(maxW))
                                shown.pop_back();
                            DrawText(shown.c_str(), static_cast<int>(wx + 122),
                                     static_cast<int>(ry + 3), 13, scol);
                            const char *glyphs[2] = {"<", ">"};
                            for (int b = 0; b < 2; b++) {
                                float bx = wx + ww - 62.0f + b * 30.0f;
                                bool hov = CheckCollisionPointRec(mp, {bx, ry, 26, 20});
                                DrawRectangle(static_cast<int>(bx), static_cast<int>(ry), 26, 20,
                                              hov ? Color{70, 60, 35, 255} : Color{34, 40, 52, 255});
                                DrawText(glyphs[b], static_cast<int>(bx + 9), static_cast<int>(ry + 2), 15,
                                         Color{235, 240, 248, 255});
                                if (hov && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
                                    cycleAnim(a, b == 0 ? -1 : 1);
                            }
                        }
                    }
                }
                DrawText("Drag weapon: orbit   Wheel: pull preview   1-5/Tab: weapon",
                         18, static_cast<int>(sh - 118), 15, Color{220, 228, 240, 230});
                DrawText("Arrows/WASD: offset   R/F: pitch   T/G: yaw   Z/X: roll   +/-: scale (Shift = fast)",
                         18, static_cast<int>(sh - 96), 15, Color{220, 228, 240, 230});
                DrawText("Drag window titles to move them, -/+ folds   Esc or Done: save + close",
                         18, static_cast<int>(sh - 74), 15, Color{220, 228, 240, 230});
            }

            // Compass.
            {
                const char *letters[4] = {"N", "E", "S", "W"};
                float cardinals[4] = {0.0f, kPi * 0.5f, kPi, -kPi * 0.5f};
                for (int i = 0; i < 4; i++) {
                    float rel = WrapAngle(cardinals[i] - localBody.yaw);
                    if (std::abs(rel) > 1.15f) continue;
                    float x = cx + (rel / 1.15f) * 190.0f;
                    int tw = MeasureText(letters[i], 20);
                    Color col = i == 0 ? Color{255, 120, 110, 255} : Color{235, 242, 252, 255};
                    DrawText(letters[i], static_cast<int>(x - tw * 0.5f), 14, 20, col);
                }
                DrawRectangle(static_cast<int>(cx - 200), 40, 400, 2, Color{255, 255, 255, 70});
            }

            // Health (bottom-left).
            {
                float bx = 22, by = sh - 92, bw = 260;
                DrawRectangle(static_cast<int>(bx), static_cast<int>(by), static_cast<int>(bw), 66,
                              Color{14, 17, 22, 185});
                DrawRectangleLines(static_cast<int>(bx), static_cast<int>(by), static_cast<int>(bw),
                                   66, Color{120, 135, 160, 160});
                char hpBuf[32];
                std::snprintf(hpBuf, sizeof(hpBuf), "%u", hp);
                DrawText(hpBuf, static_cast<int>(bx + 14), static_cast<int>(by + 8), 34,
                         Color{245, 248, 252, 255});
                DrawText("HP", static_cast<int>(bx + 14 + MeasureText(hpBuf, 34) + 8),
                         static_cast<int>(by + 20), 20, Color{170, 185, 205, 255});
                float frac = ClampF(hp / 100.0f, 0.0f, 1.0f);
                float pulse = hp <= 35 ? 0.65f + 0.35f * std::sin(now * 7.0) : 1.0f;
                Color hpCol = frac > 0.5f ? Color{92, 205, 110, 255}
                              : frac > 0.25f ? Color{235, 190, 80, 255}
                                             : Color{230, 90, 80, static_cast<uint8_t>(255 * pulse)};
                DrawRectangle(static_cast<int>(bx + 14), static_cast<int>(by + 50),
                              static_cast<int>(bw - 28), 8, Color{40, 46, 56, 255});
                DrawRectangle(static_cast<int>(bx + 14), static_cast<int>(by + 50),
                              static_cast<int>((bw - 28) * frac), 8, hpCol);
                if (armorAmt > 0) {
                    float afrac = ClampF(static_cast<float>(armorAmt) / 100.0f, 0.0f, 1.0f);
                    DrawRectangle(static_cast<int>(bx + 14), static_cast<int>(by + 60),
                                  static_cast<int>(bw - 28), 4, Color{40, 46, 56, 255});
                    DrawRectangle(static_cast<int>(bx + 14), static_cast<int>(by + 60),
                                  static_cast<int>((bw - 28) * afrac), 4, Color{110, 170, 235, 255});
                    char arBuf[24];
                    std::snprintf(arBuf, sizeof(arBuf), "ARMOR %u", armorAmt);
                    DrawText(arBuf, static_cast<int>(bx + bw - 14 - MeasureText(arBuf, 14)),
                             static_cast<int>(by + 24), 14, Color{140, 190, 245, 255});
                }
            }

            // Ammo + weapon slots (bottom-right).
            {
                const WeaponDef &def = WeaponDefOf(localWeapon);
                float bw = 284;
                float bx = sw - bw - 22, by = sh - 92;
                // Weapon slots: 1 M4 / 2 Pistol / 3 Knife / 4 Sniper / 5 Grenade.
                const char *slotNames[5] = {"1 M4", "2 PIS", "3 KNF", "4 SNR", "5 GRN"};
                for (int sIdx = 0; sIdx < 5; sIdx++) {
                    bool owned = sIdx != 3 || hasSniper;
                    bool active = static_cast<int>(localWeapon) == sIdx;
                    float sx = bx + static_cast<float>(sIdx) * 56.0f;
                    Color sbg = active ? Color{205, 155, 65, 230}
                                       : (owned ? Color{30, 36, 46, 200} : Color{18, 20, 26, 150});
                    Color stx = active ? Color{25, 20, 10, 255}
                                       : (owned ? Color{200, 210, 225, 255} : Color{110, 120, 135, 255});
                    DrawRectangle(static_cast<int>(sx), static_cast<int>(by - 30), 52, 24, sbg);
                    int tw2 = MeasureText(slotNames[sIdx], 14);
                    DrawText(slotNames[sIdx], static_cast<int>(sx + (52 - tw2) * 0.5f),
                             static_cast<int>(by - 25), 14, stx);
                }
                DrawRectangle(static_cast<int>(bx), static_cast<int>(by), static_cast<int>(bw), 66,
                              Color{14, 17, 22, 185});
                DrawRectangleLines(static_cast<int>(bx), static_cast<int>(by), static_cast<int>(bw),
                                   66, Color{120, 135, 160, 160});
                if (localWeapon == WeaponId::Knife) {
                    DrawText("KNIFE", static_cast<int>(bx + 14), static_cast<int>(by + 8), 30,
                             Color{245, 248, 252, 255});
                    DrawText("MELEE - CLICK TO STAB", static_cast<int>(bx + 14),
                             static_cast<int>(by + 44), 14, Color{170, 185, 205, 255});
                } else if (localWeapon == WeaponId::Grenade) {
                    DrawText("GRENADE", static_cast<int>(bx + 14), static_cast<int>(by + 10), 24,
                             Color{240, 200, 90, 255});
                    char gbuf[32];
                    std::snprintf(gbuf, sizeof(gbuf), "%d", localGrenades);
                    int gw = MeasureText(gbuf, 38);
                    DrawText(gbuf, static_cast<int>(bx + bw - 24 - gw), static_cast<int>(by + 6), 38,
                             Color{245, 248, 252, 255});
                    DrawText("THROWN - CLICK TO TOSS", static_cast<int>(bx + 14),
                             static_cast<int>(by + 42), 15, Color{170, 185, 205, 255});
                    if (localGrenades <= 0)
                        DrawText("OUT!", static_cast<int>(bx + 196), static_cast<int>(by + 42), 15,
                                 Color{245, 90, 80, 255});
                } else {
                    char ammoBuf[32];
                    std::snprintf(ammoBuf, sizeof(ammoBuf), "%d", CurAmmo());
                    char magBuf[16];
                    std::snprintf(magBuf, sizeof(magBuf), "/ %d", def.magSize);
                    int aw = MeasureText(ammoBuf, 38);
                    int mw = MeasureText(magBuf, 20);
                    // Right-align "ammo / mag" as one unit so it stays inside
                    // the box (it used to spill past the right edge/screen).
                    int startX = static_cast<int>(bx + bw - 24) - aw - 6 - mw;
                    DrawText(ammoBuf, startX, static_cast<int>(by + 6), 38,
                             Color{245, 248, 252, 255});
                    DrawText(magBuf, startX + aw + 6, static_cast<int>(by + 20), 20,
                             Color{170, 185, 205, 255});
                    DrawText(def.name, static_cast<int>(bx + 14), static_cast<int>(by + 12), 20,
                             Color{240, 200, 90, 255});
                    if (reloadTimer > 0.0f && def.reloadTime > 0.0f) {
                        float rDur = reloadDuration > 0.0f ? reloadDuration : def.reloadTime;
                        float frac = 1.0f - reloadTimer / rDur;
                        DrawRectangle(static_cast<int>(bx + 14), static_cast<int>(by + 50),
                                      static_cast<int>(bw - 28), 8, Color{40, 46, 56, 255});
                        DrawRectangle(static_cast<int>(bx + 14), static_cast<int>(by + 50),
                                      static_cast<int>((bw - 28) * frac), 8, Color{240, 200, 90, 255});
                        DrawText("RELOADING", static_cast<int>(bx + 14), static_cast<int>(by + 34), 16,
                                 Color{240, 200, 90, 255});
                    } else if (CurAmmo() <= 0) {
                        DrawText("PRESS R", static_cast<int>(bx + 14), static_cast<int>(by + 40), 16,
                                 Color{245, 90, 80, 255});
                    } else if (localBody.crouch) {
                        DrawText("CROUCHED", static_cast<int>(bx + 14), static_cast<int>(by + 40), 16,
                                 Color{150, 200, 240, 255});
                    }
                }
            }

            // Minimap (top-left).
            if (showFps && state == AppState::InGame) {
                char fpsBuf[128];
                if (isHost)
                    std::snprintf(fpsBuf, sizeof(fpsBuf), "FPS %d \xC2\xB7 %.1f ms \xC2\xB7 bots %zu (active %zu)",
                                  GetFPS(), GetFrameTime() * 1000.0f, bots.size(), activeBotIds.size());
                else
                    std::snprintf(fpsBuf, sizeof(fpsBuf), "FPS %d \xC2\xB7 %.1f ms",
                                  GetFPS(), GetFrameTime() * 1000.0f);
                DrawText(fpsBuf, 18, 12, 18, Color{200, 230, 255, 235});
            }
            if (settings.showMinimap) {
                float ms = 158.0f;
                float mx = 18, my = 52;
                float scale = ms / (2.0f * H);
                auto MapToMini = [&](const Vec3 &w) {
                    return Vector2{mx + (w.x + H) * scale, my + (w.z + H) * scale};
                };
                DrawRectangle(static_cast<int>(mx), static_cast<int>(my), static_cast<int>(ms),
                              static_cast<int>(ms), Color{12, 15, 20, 190});
                DrawRectangleLines(static_cast<int>(mx), static_cast<int>(my), static_cast<int>(ms),
                                   static_cast<int>(ms), Color{140, 155, 180, 200});
                for (const MapBox &box : map.boxes) {
                    if (box.kind == BoxKind::Wall || box.kind == BoxKind::Tree) continue;
                    Vec3 c{(box.bounds.min.x + box.bounds.max.x) * 0.5f, 0,
                           (box.bounds.min.z + box.bounds.max.z) * 0.5f};
                    Vector2 p = MapToMini(c);
                    float sx = (box.bounds.max.x - box.bounds.min.x) * scale;
                    float sz = (box.bounds.max.z - box.bounds.min.z) * scale;
                    DrawRectangle(static_cast<int>(p.x - sx * 0.5f), static_cast<int>(p.y - sz * 0.5f),
                                  std::max(2, static_cast<int>(sx)), std::max(2, static_cast<int>(sz)),
                                  Color{box.r, box.g, box.b, 140});
                }
                for (auto &kv : ents) {
                    PlayerEnt &e = kv.second;
                    if (!e.alive) continue;
                    if (!isHost && !e.posKnown && e.id != localId) continue;
                    Vec3 p3 = e.id == localId ? localBody.pos : e.renderPos;
                    if (e.isBot && LengthSq(p3 - localBody.pos) > 700.0f * 700.0f) continue; // far bot dot
                    Vector2 p = MapToMini(p3);
                    if (e.id == localId) {
                        float ya = e.body.yaw;
                        Vec3 f = ForwardFromYawPitch(ya, 0);
                        Vector2 tip{p.x + f.x * 8.0f, p.y + f.z * 8.0f};
                        Vector2 perp{-f.z, f.x};
                        DrawTriangle(tip, {p.x + perp.x * 5.0f, p.y + perp.y * 5.0f},
                                     {p.x - perp.x * 5.0f, p.y - perp.y * 5.0f},
                                     Color{255, 255, 255, 255});
                    } else {
                        Color dc = ColorForId(e.id);
                        DrawCircle(static_cast<int>(p.x), static_cast<int>(p.y), e.isBot ? 3.0f : 4.0f, dc);
                    }
                }
            }

            // Killfeed (top-right): structured entries draw a weapon icon
            // between killer and victim instead of a ">" separator.
            {
                auto DrawKillIcon = [&](float x, float y, int w, Color col) {
                    auto R = [&](float rx, float ry, float rw, float rh) {
                        DrawRectangle(static_cast<int>(x + rx), static_cast<int>(y + ry),
                                      static_cast<int>(std::max(1.0f, rw)),
                                      static_cast<int>(std::max(1.0f, rh)), col);
                    };
                    switch (w) {
                    case 0: // M4
                        R(1, 6, 17, 4); R(18, 7, 9, 2); R(10, 10, 3, 6); R(5, 10, 3, 5); R(7, 3, 5, 3);
                        break;
                    case 1: // Pistol
                        R(3, 4, 15, 4); R(4, 8, 4, 7); R(12, 8, 4, 3);
                        break;
                    case 2: // Knife
                        R(2, 9, 8, 4);
                        DrawTriangle({x + 10, y + 12}, {x + 26, y + 4}, {x + 11, y + 7}, col);
                        break;
                    case 3: // Sniper
                        R(0, 7, 26, 3); R(1, 10, 6, 4); R(9, 3, 8, 3); R(12, 6, 3, 2);
                        break;
                    case 4: // Grenade
                        DrawCircle(static_cast<int>(x + 14), static_cast<int>(y + 10), 5.0f, col);
                        R(12, 1, 4, 4); R(17, 4, 6, 2);
                        break;
                    default: // world / unknown: a plus
                        R(11, 4, 3, 10); R(7, 7, 11, 3);
                        break;
                    }
                };
                float fy = 52.0f;
                for (auto it = feed.rbegin(); it != feed.rend(); ++it) {
                    float alphaF = ClampF(1.0f - it->age / 5.0f, 0.0f, 1.0f);
                    Color col = it->color;
                    col.a = static_cast<uint8_t>(235.0f * alphaF);
                    if (it->weapon >= 0) {
                        int twK = MeasureText(it->killer.c_str(), 18);
                        int twV = MeasureText(it->victim.c_str(), 18);
                        const float iconW = 34.0f;
                        int total = twK + static_cast<int>(iconW) + twV + 12;
                        float x0 = sw - total - 36.0f;
                        DrawRectangle(static_cast<int>(x0), static_cast<int>(fy - 3), total + 16, 26,
                                      Color{12, 15, 20, static_cast<uint8_t>(150 * alphaF)});
                        DrawText(it->killer.c_str(), static_cast<int>(x0 + 8),
                                 static_cast<int>(fy), 18, col);
                        DrawKillIcon(x0 + 8 + twK + 2, fy - 2, it->weapon, col);
                        DrawText(it->victim.c_str(),
                                 static_cast<int>(x0 + 8 + twK + iconW + 4),
                                 static_cast<int>(fy), 18, col);
                    } else {
                        int tw = MeasureText(it->text.c_str(), 18);
                        DrawRectangle(static_cast<int>(sw - tw - 36), static_cast<int>(fy - 3), tw + 16, 26,
                                      Color{12, 15, 20, static_cast<uint8_t>(150 * alphaF)});
                        DrawText(it->text.c_str(), static_cast<int>(sw - tw - 28), static_cast<int>(fy),
                                 18, col);
                    }
                    fy += 30.0f;
                }
            }

            // Chat log (bottom-left, above health).
            {
                float chy = sh - 118.0f;
                int shown = 0;
                for (auto it = chatLog.rbegin(); it != chatLog.rend() && shown < 6; ++it, shown++) {
                    float alphaF = chatting ? 1.0f : ClampF(1.0f - (it->age - 5.0f) / 3.0f, 0.0f, 1.0f);
                    if (alphaF <= 0.0f) continue;
                    std::string line = it->from + ": " + it->text;
                    int tw = MeasureText(line.c_str(), 17);
                    float yy = chy - static_cast<float>(shown) * 22.0f;
                    DrawRectangle(18, static_cast<int>(yy - 2), tw + 14, 22,
                                  Color{10, 12, 16, static_cast<uint8_t>(140 * alphaF)});
                    DrawText(line.c_str(), 25, static_cast<int>(yy), 17,
                             Color{225, 232, 244, static_cast<uint8_t>(240 * alphaF)});
                }
                if (chatting) {
                    std::string prompt = "> " + std::string(chatBuf) + "_";
                    int tw = MeasureText(prompt.c_str(), 19);
                    DrawRectangle(18, static_cast<int>(sh - 148), tw + 16, 27, Color{14, 17, 22, 220});
                    DrawText(prompt.c_str(), 26, static_cast<int>(sh - 144), 19,
                             Color{255, 240, 190, 255});
                }
            }

            // Host waiting hint.
            if (isHost && !offline && now < 10.0f) {
                const char *hint = steamActive
                    ? "Hosting on Steam - friends can find your lobby in Find Servers"
                    : "Hosting on LAN (UDP 7777) - friends on your network can join";
                int tw = MeasureText(hint, 18);
                DrawText(hint, static_cast<int>(cx - tw * 0.5f), 58, 18, Color{190, 220, 255, 230});
            }

            // Damage vignette (edges only).
            {
                float a = damageFlash * 0.4f;
                if (hp <= 35 && localAlive) a += 0.10f + 0.06f * std::sin(now * 6.0f);
                if (a > 0.01f) {
                    uint8_t av = static_cast<uint8_t>(ClampF(a, 0.0f, 0.55f) * 255.0f);
                    Color vc{200, 30, 25, av};
                    int edge = 46;
                    DrawRectangle(0, 0, static_cast<int>(sw), edge, vc);
                    DrawRectangle(0, static_cast<int>(sh - edge), static_cast<int>(sw), edge, vc);
                    DrawRectangle(0, 0, edge, static_cast<int>(sh), vc);
                    DrawRectangle(static_cast<int>(sw - edge), 0, edge, static_cast<int>(sh), vc);
                }
            }

            // Death overlay.
            if (!localAlive && localEnt) {
                DrawRectangle(0, 0, static_cast<int>(sw), static_cast<int>(sh), Color{60, 8, 8, 110});
                DrawTitleCenteredHud("YOU DIED", cx, cy - 60, 44, Color{255, 120, 110, 255});
                float remain = deathAt > 0 ? std::max(0.0f, static_cast<float>(deathAt + kRespawnDelay - now)) : 0.0f;
                char buf[96];
                PlayerEnt *killer = EntOf(killerOfLocal);
                if (killer && killerOfLocal != 0)
                    std::snprintf(buf, sizeof(buf), "Killed by %s - respawning in %.0fs",
                                  killer->name.c_str(), remain);
                else
                    std::snprintf(buf, sizeof(buf), "Respawning in %.0fs", remain);
                DrawTitleCenteredHud(buf, cx, cy - 12, 22, Color{240, 230, 225, 255});
            }

            // Scoreboard (Tab).
            if (IsKeyDown(KEY_TAB)) {
                int shownRows = std::min<int>(static_cast<int>(ents.size()),
                                              std::max(1, static_cast<int>((sh - 170.0f) / 26.0f)));
                float pw = 460, ph = 90 + static_cast<float>(shownRows) * 26.0f;
                float px = cx - pw * 0.5f, py = sh * 0.5f - ph * 0.5f - 30;
                DrawRectangle(static_cast<int>(px), static_cast<int>(py), static_cast<int>(pw),
                              static_cast<int>(ph), Color{12, 15, 20, 232});
                DrawRectangleLines(static_cast<int>(px), static_cast<int>(py), static_cast<int>(pw),
                                   static_cast<int>(ph), Color{140, 155, 180, 255});
                DrawTitleCenteredHud("SCORES", cx, py + 14, 24, Color{240, 245, 252, 255});
                DrawText("Player", static_cast<int>(px + 24), static_cast<int>(py + 52), 17,
                         Color{170, 185, 205, 255});
                DrawText("Kills", static_cast<int>(px + pw - 210), static_cast<int>(py + 52), 17,
                         Color{170, 185, 205, 255});
                DrawText("Deaths", static_cast<int>(px + pw - 140), static_cast<int>(py + 52), 17,
                         Color{170, 185, 205, 255});
                DrawText("Ping", static_cast<int>(px + pw - 64), static_cast<int>(py + 52), 17,
                         Color{170, 185, 205, 255});
                // Cached sorted rows (refreshed 2x/s): collecting+sorting
                // all ents every frame while TAB is held hitches badly at
                // five-figure bot counts.
                static std::vector<PlayerEnt *> scoreRows;
                static double scoreRowsAt = -10.0;
                if (scoreRowsAt < 0.0 || now - scoreRowsAt > 0.5) {
                    scoreRows.clear();
                    scoreRows.reserve(ents.size());
                    for (auto &kv : ents) scoreRows.push_back(&kv.second);
                    std::sort(scoreRows.begin(), scoreRows.end(), [](const PlayerEnt *a, const PlayerEnt *b) {
                        if (a->kills != b->kills) return a->kills > b->kills;
                        return a->deaths < b->deaths;
                    });
                    scoreRowsAt = now;
                }
                const std::vector<PlayerEnt *> &rows = scoreRows;
                float ry = py + 78;
                int shownCount = 0;
                for (PlayerEnt *e : rows) {
                    if (shownCount++ >= shownRows) break; // panel-height cap (1024 bots)
                    if (e->id == localId)
                        DrawRectangle(static_cast<int>(px + 8), static_cast<int>(ry - 3),
                                      static_cast<int>(pw - 16), 24, Color{70, 90, 130, 120});
                    Color nc = e->id == localId ? Color{255, 240, 190, 255} : ColorForId(e->id);
                    std::string nm = e->name + (e->isBot ? " [BOT]" : "");
                    DrawText(nm.c_str(), static_cast<int>(px + 24), static_cast<int>(ry), 18, nc);
                    char kb[32];
                    std::snprintf(kb, sizeof(kb), "%u", e->kills);
                    DrawText(kb, static_cast<int>(px + pw - 185), static_cast<int>(ry), 18,
                             Color{235, 240, 248, 255});
                    std::snprintf(kb, sizeof(kb), "%u", e->deaths);
                    DrawText(kb, static_cast<int>(px + pw - 115), static_cast<int>(ry), 18,
                             Color{235, 240, 248, 255});
                    std::string ping = e->id == localId
                                           ? (LocalEnt() && LocalEnt()->pingMs >= 0
                                                  ? std::to_string(LocalEnt()->pingMs)
                                                  : "-")
                                           : (e->isBot ? "0" : (e->pingMs >= 0 ? std::to_string(e->pingMs) : "-"));
                    // Self ping is stored on the local ent by the Pong handler.
                    if (e->id == localId && !isHost && localEnt && localEnt->pingMs >= 0)
                        ping = std::to_string(localEnt->pingMs);
                    DrawText(ping.c_str(), static_cast<int>(px + pw - 52), static_cast<int>(ry), 18,
                             Color{235, 240, 248, 255});
                    ry += 26.0f;
                }
            }
        }

        // ---- Connecting overlay ----
        if (state == AppState::Connecting) {
            DrawRectangle(0, 0, static_cast<int>(sw), static_cast<int>(sh), Color{10, 12, 18, 140});
            Rectangle panel{sw * 0.5f - 210, sh * 0.5f - 70, 420, 140};
            DrawRectangleRec(panel, Color{18, 22, 30, 245});
            DrawRectangleLinesEx(panel, 2, Color{120, 140, 170, 255});
            int dots = 1 + static_cast<int>(now * 2.0) % 3;
            std::string txt = std::string("Connecting") + std::string(static_cast<size_t>(dots), '.');
            int tw = MeasureText(txt.c_str(), 26);
            DrawText(txt.c_str(), static_cast<int>(panel.x + panel.width * 0.5f - tw * 0.5f),
                     static_cast<int>(panel.y + 34), 26, Color{240, 245, 252, 255});
            const char *sub = steamActive ? "Joining Steam lobby..." : "Waiting for host (Welcome)...";
            tw = MeasureText(sub, 17);
            DrawText(sub, static_cast<int>(panel.x + panel.width * 0.5f - tw * 0.5f),
                     static_cast<int>(panel.y + 74), 17, Color{170, 185, 205, 255});
            DrawText("Esc to cancel", static_cast<int>(panel.x + panel.width * 0.5f - 52),
                     static_cast<int>(panel.y + 104), 16, Color{140, 155, 175, 255});
        }

        // ---- Pause panel ----
        if (state == AppState::Paused) {
            DrawRectangle(0, 0, static_cast<int>(sw), static_cast<int>(sh), Color{8, 10, 14, 150});
            Rectangle panel{sw * 0.5f - 205, sh * 0.5f - 275, 410, 550};
            PauseActions pa = DrawPausePanel(panel, settings);
            if (pa.settingsChanged) {
                SetMasterVolume(settings.volume);
                settings.Save();
            }
            if (pa.resume) {
                state = AppState::InGame;
                DisableCursor();
            } else if (pa.disconnect) {
                DisconnectToMenu("");
            } else if (pa.quit) {
                wantQuit = true;
            }
        }

        // ---- Developer console (top-centre) ----
        if (consoleOpen && (state == AppState::InGame || state == AppState::Paused)) {
            float pw = std::min(680.0f, sw - 40.0f);
            float ph = 238.0f;
            float bx = (sw - pw) * 0.5f, byy = 52.0f;
            DrawRectangle(static_cast<int>(bx), static_cast<int>(byy), static_cast<int>(pw),
                          static_cast<int>(ph), Color{10, 12, 16, 232});
            DrawRectangleLines(static_cast<int>(bx), static_cast<int>(byy), static_cast<int>(pw),
                               static_cast<int>(ph), Color{120, 135, 160, 210});
            DrawText("BLOCKYARD CONSOLE - type 'help' (` or Esc closes)",
                     static_cast<int>(bx + 12), static_cast<int>(byy + 8), 15,
                     Color{150, 170, 200, 255});
            DrawRectangle(static_cast<int>(bx + 8), static_cast<int>(byy + 30),
                          static_cast<int>(pw - 16), 1, Color{90, 100, 120, 180});
            auto clipLine = [&](std::string s) {
                while (!s.empty() && MeasureText(s.c_str(), 15) > pw - 24.0f) s.erase(s.begin());
                return s;
            };
            int show = std::min(static_cast<int>(consoleLog.size()), 9);
            float ly = byy + 38.0f;
            for (int i = static_cast<int>(consoleLog.size()) - show;
                 i < static_cast<int>(consoleLog.size()); i++) {
                const ConsoleLine &cl = consoleLog[static_cast<size_t>(i)];
                Color col = cl.kind == 3 ? Color{245, 110, 100, 255}
                            : cl.kind == 2 ? Color{245, 190, 70, 255}
                            : cl.kind == 1 ? Color{120, 230, 150, 255}
                                           : Color{200, 210, 225, 255};
                DrawText(clipLine(cl.text).c_str(), static_cast<int>(bx + 12),
                         static_cast<int>(ly), 15, col);
                ly += 19.0f;
            }
            float iy = byy + ph - 34.0f;
            DrawRectangle(static_cast<int>(bx + 6), static_cast<int>(iy - 4),
                          static_cast<int>(pw - 12), 28, Color{22, 26, 34, 255});
            std::string prompt = "> ";
            prompt += consoleBuf;
            if (static_cast<int>(now * 2.0) % 2 == 0) prompt += "_";
            DrawText(clipLine(prompt).c_str(), static_cast<int>(bx + 12),
                     static_cast<int>(iy + 3), 18, Color{240, 244, 250, 255});
        }

        // ---- Toast notifications (top-centre, drawn in every state) ----
        {
            float ty = 56.0f;
            for (const Toast &t : toasts) {
                float fadeIn = ClampF(t.age / 0.18f, 0.0f, 1.0f);
                float fadeOut = ClampF((t.life - t.age) / 0.5f, 0.0f, 1.0f);
                float a = std::min(fadeIn, fadeOut);
                Color bar = t.kind == 3 ? Color{245, 90, 80, 255}
                            : t.kind == 2 ? Color{245, 190, 70, 255}
                            : t.kind == 1 ? Color{90, 220, 120, 255}
                                          : Color{90, 160, 255, 255};
                bar.a = static_cast<uint8_t>(255.0f * a);
                int tw = MeasureText(t.text.c_str(), 19);
                float bw = static_cast<float>(tw) + 36.0f;
                float bx = sw * 0.5f - bw * 0.5f;
                DrawRectangle(static_cast<int>(bx), static_cast<int>(ty), static_cast<int>(bw), 28,
                              Color{14, 17, 22, static_cast<uint8_t>(190.0f * a)});
                DrawRectangle(static_cast<int>(bx), static_cast<int>(ty), 4, 28, bar);
                DrawText(t.text.c_str(), static_cast<int>(bx + 14), static_cast<int>(ty + 5), 19,
                         Color{240, 244, 250, static_cast<uint8_t>(255.0f * a)});
                ty += 34.0f;
            }
        }

        EndDrawing();
    }

    if (state == AppState::InGame || state == AppState::Paused || state == AppState::Connecting)
        DisconnectToMenu("");
    settings.Save();
    if (shadowsReady) {
        UnloadShadowmapRT(shadowMapRT);
        UnloadShader(shadowShader);
    }
    UnloadRealisticAssets(gfx);
    for (FbxViewmodel &vm : viewmodels) UnloadFbxViewmodel(vm);
    CloseAudioDevice();
    CloseWindow();
    return 0;
}
