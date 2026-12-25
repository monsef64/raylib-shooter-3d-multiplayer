// fbx_bridge.cpp -- raylib meshes/materials + animation playback for FBX
// viewmodel weapons. Skinning runs on the CPU (one viewmodel only, so the
// cost is negligible next to the world render) and re-uploads the
// position/normal buffers only while a pose is actually changing.
#include "fbx_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include "raymath.h"

namespace rc {
namespace {

// Which looping stack the base layer wants right now: airborne locomotion
// beats ground locomotion, which beats the ads/idle base pose.
int PickLoopAnim(const FbxAnimPlayer &p) {
    if (p.wantsAirborne && p.jumpAnim >= 0) return p.jumpAnim;
    if (p.wantsMoving) {
        if (p.wantsSprint && p.runAnim >= 0) return p.runAnim;
        if (p.walkAnim >= 0) return p.walkAnim;
        if (p.runAnim >= 0) return p.runAnim;
    }
    if (p.wantsAds && p.adsAnim >= 0) return p.adsAnim;
    return p.idleAnim;
}

// FBX material colours are stored linear-light; raylib colours are sRGB
// bytes for display, so convert (authored mid-grey 0.18 linear would
// otherwise render almost black — the classic "FBX looks too dark" bug).
float LinToSrgb(float v) {
    v = std::max(0.0f, std::min(1.0f, v));
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

Color ColorFromDiffuse(const float diffuse[4]) {
    auto byte = [](float v) {
        return static_cast<uint8_t>(std::max(0.0f, std::min(1.0f, v)) * 255.0f + 0.5f);
    };
    return Color{byte(LinToSrgb(diffuse[0])), byte(LinToSrgb(diffuse[1])),
                 byte(LinToSrgb(diffuse[2])), byte(diffuse[3])};
}

// Build a specular map for one part: derived from the diffuse image when
// there is one (bright painted areas and metals shine more), otherwise a
// flat 4x4 tint from the authored FBX specular colour / PBR metalness.
// The 0.12 floor keeps Phong packs that export a black specular colour
// from going completely matte.
Texture2D MakeSpecTexture(const Image *srcImg, const FbxPart &part) {
    float tint[3];
    for (int i = 0; i < 3; i++)
        tint[i] = LinToSrgb(std::max(0.0f, std::min(1.0f, part.specular[i] * 1.35f + 0.12f)));
    const bool hasSrc = srcImg && srcImg->data && srcImg->width > 0 && srcImg->height > 0;
    const int w = hasSrc ? srcImg->width : 4;
    const int h = hasSrc ? srcImg->height : 4;
    Image spec{};
    spec.width = w;
    spec.height = h;
    spec.mipmaps = 1;
    spec.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
    spec.data = RL_MALLOC(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    if (!spec.data) return Texture2D{};
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float level;
            if (hasSrc) {
                Color px = GetImageColor(*srcImg, x, y);
                float lum = (0.2126f * px.r + 0.7152f * px.g + 0.0722f * px.b) / 255.0f;
                level = 0.10f + lum * 0.55f + part.metallic * 0.50f;
            } else {
                level = 0.30f + part.metallic * 0.55f + part.shininess * 0.15f;
            }
            level = std::max(0.0f, std::min(1.0f, level)) *
                    (1.0f - part.roughness * 0.35f);
            uint8_t *dst = static_cast<uint8_t *>(spec.data) +
                           (static_cast<size_t>(y) * static_cast<size_t>(w) + x) * 4;
            dst[0] = static_cast<uint8_t>(tint[0] * level * 255.0f + 0.5f);
            dst[1] = static_cast<uint8_t>(tint[1] * level * 255.0f + 0.5f);
            dst[2] = static_cast<uint8_t>(tint[2] * level * 255.0f + 0.5f);
            dst[3] = 255;
        }
    }
    Texture2D tex = LoadTextureFromImage(spec);
    UnloadImage(spec);
    if (tex.id != 0) {
        GenTextureMipmaps(&tex);
        SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
    }
    return tex;
}

} // namespace

// ------------------------------------------------------------- anim player

void FbxAnimPlayer::Init(const FbxModel &model) {
    idleAnim = FbxFindAnimation(model, FbxAnimKind::Idle);
    shootAnim = FbxFindAnimation(model, FbxAnimKind::Shoot);
    reloadAnim = FbxFindAnimation(model, FbxAnimKind::Reload);
    equipAnim = FbxFindAnimation(model, FbxAnimKind::Equip);
    swingAnim = FbxFindAnimation(model, FbxAnimKind::Swing);
    adsAnim = FbxFindAnimation(model, FbxAnimKind::Ads);
    adsShootAnim = FbxFindAnimation(model, FbxAnimKind::AdsShoot);
    holsterAnim = FbxFindAnimation(model, FbxAnimKind::Holster);
    throwAnim = FbxFindAnimation(model, FbxAnimKind::Throw);
    walkAnim = FbxFindAnimation(model, FbxAnimKind::Walk);
    runAnim = FbxFindAnimation(model, FbxAnimKind::Run);
    jumpAnim = FbxFindAnimation(model, FbxAnimKind::Jump);
    anim = -1;
    time = 0.0;
    playing = false;
    loop = false;
    poseDirty = true;
    PlayIdle(model);
}

void FbxAnimPlayer::PlayLoop(const FbxModel &model, int animIndex) {
    if (animIndex < 0 || animIndex >= static_cast<int>(model.animations.size())) {
        anim = -1;
        playing = false;
        loop = false;
        poseDirty = true;
        return;
    }
    if (anim == animIndex && playing && loop) return; // keep the phase going
    anim = animIndex;
    time = model.animations[static_cast<size_t>(animIndex)].timeBegin;
    playing = true;
    loop = true;
    poseDirty = true;
}

void FbxAnimPlayer::PlayIdle(const FbxModel &model) {
    int idx = PickLoopAnim(*this);
    if (idx < 0 && !model.animations.empty()) idx = 0; // packs often name stack 1 "Take 001"
    PlayLoop(model, idx);
}

void FbxAnimPlayer::PlayOnce(const FbxModel &model, int animIndex) {
    if (animIndex < 0 || animIndex >= static_cast<int>(model.animations.size())) return;
    anim = animIndex;
    time = model.animations[static_cast<size_t>(animIndex)].timeBegin;
    playing = true;
    loop = false;
    poseDirty = true;
}

void FbxAnimPlayer::SetAnim(FbxAnimKind kind, int animIndex) {
    switch (kind) {
    case FbxAnimKind::Idle: idleAnim = animIndex; break;
    case FbxAnimKind::Shoot: shootAnim = animIndex; break;
    case FbxAnimKind::Ads: adsAnim = animIndex; break;
    case FbxAnimKind::AdsShoot: adsShootAnim = animIndex; break;
    case FbxAnimKind::Reload: reloadAnim = animIndex; break;
    case FbxAnimKind::Equip: equipAnim = animIndex; break;
    case FbxAnimKind::Holster: holsterAnim = animIndex; break;
    case FbxAnimKind::Swing: swingAnim = animIndex; break;
    case FbxAnimKind::Throw: throwAnim = animIndex; break;
    case FbxAnimKind::Walk: walkAnim = animIndex; break;
    case FbxAnimKind::Run: runAnim = animIndex; break;
    case FbxAnimKind::Jump: jumpAnim = animIndex; break;
    default: break;
    }
}

int FbxAnimPlayer::AnimFor(FbxAnimKind kind) const {
    switch (kind) {
    case FbxAnimKind::Idle: return idleAnim;
    case FbxAnimKind::Shoot: return shootAnim;
    case FbxAnimKind::Ads: return adsAnim;
    case FbxAnimKind::AdsShoot: return adsShootAnim;
    case FbxAnimKind::Reload: return reloadAnim;
    case FbxAnimKind::Equip: return equipAnim;
    case FbxAnimKind::Holster: return holsterAnim;
    case FbxAnimKind::Swing: return swingAnim;
    case FbxAnimKind::Throw: return throwAnim;
    case FbxAnimKind::Walk: return walkAnim;
    case FbxAnimKind::Run: return runAnim;
    case FbxAnimKind::Jump: return jumpAnim;
    default: return -1;
    }
}

void FbxAnimPlayer::TriggerShoot(const FbxModel &model, bool melee, bool ads) {
    int idx = -1;
    if (melee) idx = swingAnim >= 0 ? swingAnim : shootAnim;
    else if (ads && adsShootAnim >= 0) idx = adsShootAnim;
    else idx = shootAnim >= 0 ? shootAnim : adsShootAnim;
    if (idx >= 0) PlayOnce(model, idx);
}

void FbxAnimPlayer::TriggerShoot(const FbxModel &model, bool melee) {
    TriggerShoot(model, melee, wantsAds);
}

void FbxAnimPlayer::TriggerReload(const FbxModel &model) {
    if (reloadAnim >= 0) PlayOnce(model, reloadAnim);
}

void FbxAnimPlayer::TriggerEquip(const FbxModel &model) {
    if (equipAnim >= 0) PlayOnce(model, equipAnim);
    else PlayIdle(model);
}

void FbxAnimPlayer::TriggerHolster(const FbxModel &model) {
    if (holsterAnim >= 0) PlayOnce(model, holsterAnim);
}

void FbxAnimPlayer::TriggerThrow(const FbxModel &model) {
    if (throwAnim >= 0) PlayOnce(model, throwAnim);
}

void FbxAnimPlayer::TriggerMelee(const FbxModel &model) {
    if (swingAnim >= 0) PlayOnce(model, swingAnim);
}

void FbxAnimPlayer::Update(const FbxModel &model, float dt) {
    if (!playing || anim < 0 || anim >= static_cast<int>(model.animations.size())) {
        int li = PickLoopAnim(*this);
        if (li >= 0) PlayLoop(model, li);
        return;
    }
    const FbxAnimation &a = model.animations[static_cast<size_t>(anim)];
    poseDirty = true;
    if (loop) {
        // Locomotion/base changes (walk<->idle, ads on/off) switch the loop.
        int want = PickLoopAnim(*this);
        if (want >= 0 && want != anim) {
            PlayLoop(model, want);
            return;
        }
    }
    time += dt;
    double dur = a.timeEnd - a.timeBegin;
    if (dur <= 0.0) {
        if (!loop) PlayIdle(model);
        return;
    }
    if (time >= a.timeEnd) {
        if (loop) {
            // Loop within [timeBegin, timeEnd]; guards against huge dt jumps.
            double span = dur;
            double over = time - a.timeBegin;
            time = a.timeBegin + (span > 0.0 ? std::fmod(over, span) : 0.0);
            if (time < a.timeBegin) time = a.timeBegin;
        } else {
            PlayIdle(model);
        }
    }
}

const char *FbxAnimPlayer::StateName() const {
    if (!playing || anim < 0) return "bind pose";
    return loop ? "loop" : "oneshot";
}

// --------------------------------------------------------------- viewmodel

// Upload GPU parts for every mesh part of `model` (16-bit-safe chunks,
// diffuse texture per part). Used for the first-person viewmodel and for
// per-player third-person clones. On failure empties `out`, sets `error`.
bool BuildGpuParts(const FbxModel &model, bool dynamic, std::vector<FbxViewmodelPart> &out,
                   std::string &error) {
    out.clear();
    struct Chunk {
        std::vector<uint32_t> verts;          // source vertex ids, local order
        std::vector<unsigned short> indices;
    };
    auto unloadOut = [&]() {
        for (FbxViewmodelPart &done : out) {
            if (done.mesh.vertexCount > 0) UnloadMesh(done.mesh);
            if (done.material.maps) UnloadMaterial(done.material);
        }
        out.clear();
    };

    for (size_t pi = 0; pi < model.parts.size(); pi++) {
        const FbxPart &part = model.parts[pi];

        // Load the diffuse texture once per part; only the first chunk's
        // material owns it (UnloadMaterial would free it per material).
        // The decoded image is kept long enough to derive the specular map.
        Texture2D tex{};
        Image srcImg{};
        if (!part.textureData.empty()) {
            std::string ext = part.textureExt.empty() ? ".png" : part.textureExt;
            srcImg = LoadImageFromMemory(ext.c_str(), part.textureData.data(),
                                         static_cast<int>(part.textureData.size()));
            if (srcImg.data) tex = LoadTextureFromImage(srcImg);
        } else if (!part.texturePath.empty()) {
            tex = LoadTexture(part.texturePath.c_str());
            if (tex.id != 0) srcImg = LoadImage(part.texturePath.c_str());
        }
        if (tex.id != 0) {
            GenTextureMipmaps(&tex);
            SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
        }
        Texture2D specTex = MakeSpecTexture(srcImg.data ? &srcImg : nullptr, part);
        if (srcImg.data) UnloadImage(srcImg);

        std::vector<Chunk> chunks;
        {
            Chunk cur;
            std::unordered_map<uint32_t, uint32_t> remapOf;
            auto flushChunk = [&]() {
                if (!cur.indices.empty()) chunks.push_back(std::move(cur));
                cur = Chunk{};
                remapOf.clear();
            };
            const size_t tris = part.indices.size() / 3;
            for (size_t t = 0; t < tris; t++) {
                uint32_t tri[3] = {part.indices[t * 3], part.indices[t * 3 + 1],
                                   part.indices[t * 3 + 2]};
                // Flush at a triangle boundary if this tri would overflow.
                int needed = 0;
                for (uint32_t v : tri)
                    if (remapOf.find(v) == remapOf.end()) needed++;
                if (!cur.verts.empty() && cur.verts.size() + static_cast<size_t>(needed) > 65535u)
                    flushChunk();
                for (uint32_t v : tri) {
                    auto it = remapOf.find(v);
                    uint32_t local;
                    if (it == remapOf.end()) {
                        local = static_cast<uint32_t>(cur.verts.size());
                        remapOf[v] = local;
                        cur.verts.push_back(v);
                    } else {
                        local = it->second;
                    }
                    cur.indices.push_back(static_cast<unsigned short>(local));
                }
            }
            flushChunk();
        }

        const bool singleChunk = chunks.size() == 1 &&
                                 chunks[0].verts.size() == part.vertices.size();
        for (size_t ci = 0; ci < chunks.size(); ci++) {
            const Chunk &chunk = chunks[ci];
            FbxViewmodelPart outPart;
            outPart.partIndex = static_cast<int>(pi);
            if (!singleChunk) outPart.remap = chunk.verts;

            Mesh mesh{};
            const size_t nv = chunk.verts.size();
            const size_t ni = chunk.indices.size();
            mesh.vertexCount = static_cast<int>(nv);
            mesh.triangleCount = static_cast<int>(ni / 3);
            mesh.vertices = static_cast<float *>(RL_MALLOC(nv * 3 * sizeof(float)));
            mesh.normals = static_cast<float *>(RL_MALLOC(nv * 3 * sizeof(float)));
            mesh.texcoords = static_cast<float *>(RL_MALLOC(nv * 2 * sizeof(float)));
            mesh.indices = static_cast<unsigned short *>(RL_MALLOC(ni * sizeof(unsigned short)));
            if (!mesh.vertices || !mesh.normals || !mesh.texcoords || !mesh.indices) {
                RL_FREE(mesh.vertices); RL_FREE(mesh.normals);
                RL_FREE(mesh.texcoords); RL_FREE(mesh.indices);
                if (tex.id != 0 && ci == 0) UnloadTexture(tex);
                if (specTex.id != 0) UnloadTexture(specTex);
                error = "out of memory building mesh for '" + model.path + "'";
                unloadOut();
                return false;
            }
            for (size_t i = 0; i < nv; i++) {
                const FbxVertex &v = part.vertices[chunk.verts[i]];
                std::memcpy(&mesh.vertices[i * 3], v.pos, 3 * sizeof(float));
                std::memcpy(&mesh.normals[i * 3], v.normal, 3 * sizeof(float));
                std::memcpy(&mesh.texcoords[i * 2], v.uv, 2 * sizeof(float));
            }
            std::memcpy(mesh.indices, chunk.indices.data(), ni * sizeof(unsigned short));
            UploadMesh(&mesh, dynamic);
            outPart.mesh = mesh;

            outPart.material = LoadMaterialDefault();
            outPart.material.maps[MATERIAL_MAP_DIFFUSE].color = ColorFromDiffuse(part.diffuse);
            if (tex.id != 0 && ci == 0)
                outPart.material.maps[MATERIAL_MAP_DIFFUSE].texture = tex;
            if (specTex.id != 0 && ci == 0)
                outPart.material.maps[MATERIAL_MAP_SPECULAR].texture = specTex;
            out.push_back(std::move(outPart));
        }
        // A part whose texture failed to attach to any chunk (no chunks at
        // all) still needs its texture freed.
        if (tex.id != 0 && chunks.empty()) UnloadTexture(tex);
        if (specTex.id != 0 && chunks.empty()) UnloadTexture(specTex);
    }
    return true;
}

// Skin every GPU part from one evaluated node pose (shared by the viewmodel
// and the clones: each source part is skinned once, chunks gather/remap).
void SkinPartsInto(const FbxModel &model, std::vector<FbxViewmodelPart> &parts,
                   const std::vector<FbxMat4> &nodeWorld) {
    std::unordered_map<int, std::pair<std::vector<float>, std::vector<float>>> skinned;
    for (FbxViewmodelPart &p : parts) {
        if (p.partIndex < 0 || p.partIndex >= static_cast<int>(model.parts.size())) continue;
        const FbxPart &part = model.parts[static_cast<size_t>(p.partIndex)];
        auto [it, inserted] = skinned.try_emplace(p.partIndex);
        if (inserted) FbxSkinPart(model, part, nodeWorld, it->second.first, it->second.second);
        const std::vector<float> &fullPos = it->second.first;
        const std::vector<float> &fullNrm = it->second.second;
        if (p.remap.empty()) {
            p.posBuf = fullPos;
            p.nrmBuf = fullNrm;
        } else {
            p.posBuf.resize(p.remap.size() * 3);
            p.nrmBuf.resize(p.remap.size() * 3);
            for (size_t i = 0; i < p.remap.size(); i++) {
                uint32_t src = p.remap[i] * 3;
                if (src + 2 < fullPos.size()) {
                    p.posBuf[i * 3 + 0] = fullPos[src + 0];
                    p.posBuf[i * 3 + 1] = fullPos[src + 1];
                    p.posBuf[i * 3 + 2] = fullPos[src + 2];
                    p.nrmBuf[i * 3 + 0] = fullNrm[src + 0];
                    p.nrmBuf[i * 3 + 1] = fullNrm[src + 1];
                    p.nrmBuf[i * 3 + 2] = fullNrm[src + 2];
                }
            }
        }
        if (p.mesh.vertexCount > 0 && !p.posBuf.empty()) {
            UpdateMeshBuffer(p.mesh, 0, p.posBuf.data(),
                             static_cast<int>(p.posBuf.size() * sizeof(float)), 0);
            UpdateMeshBuffer(p.mesh, 1, p.nrmBuf.data(),
                             static_cast<int>(p.nrmBuf.size() * sizeof(float)), 0);
        }
    }
}

bool LoadFbxViewmodel(FbxViewmodel &vm, const std::string &path, std::string &error) {
    UnloadFbxViewmodel(vm);

    FbxModel model = LoadFbxModel(path);
    if (!model.ok) {
        error = model.error;
        return false;
    }

    FbxViewmodel fresh;
    fresh.path = path;
    fresh.model = std::move(model);
    const bool dynamic = fresh.model.Skinned() || !fresh.model.animations.empty();
    if (!BuildGpuParts(fresh.model, dynamic, fresh.parts, error)) return false;

    fresh.player.Init(fresh.model);
    vm = std::move(fresh);
    vm.ready = true;
    vm.player.poseDirty = true;

    // Skin the bind/idle pose once so the first drawn frame is correct.
    vm.UpdatePose(0.0f);
    return true;
}

void UnloadFbxViewmodel(FbxViewmodel &vm) {
    for (FbxViewmodelPart &p : vm.parts) {
        if (p.mesh.vertexCount > 0) UnloadMesh(p.mesh);
        if (p.material.maps) UnloadMaterial(p.material);
        p = FbxViewmodelPart{};
    }
    vm.parts.clear();
    vm.model = FbxModel{};
    vm.nodeWorld.clear();
    vm.player = FbxAnimPlayer{};
    vm.path.clear();
    vm.ready = false;
}

void FbxViewmodel::UpdatePose(float dt) {
    if (!ready) return;
    player.Update(model, dt);
    if (!player.poseDirty) return;
    player.poseDirty = false;

    const int animIdx = player.playing ? player.anim : -1;
    const double t = player.playing ? player.time : 0.0;
    FbxEvaluateNodes(model, animIdx, t, nodeWorld);
    SkinPartsInto(model, parts, nodeWorld);
}

void FbxViewmodel::Draw(const Matrix &placement) const {
    if (!ready) return;
    for (const FbxViewmodelPart &p : parts) {
        if (p.mesh.vertexCount > 0)
            DrawMesh(p.mesh, p.material, placement);
    }
}

Matrix FbxViewmodelPlacement(Vector3 origin, Vector3 camRight, Vector3 camUp, Vector3 camBack,
                             const FbxViewmodelTune &tune,
                             float extraYawRad, float extraPitchRad, float extraRollRad) {
    Vector3 right = camRight, up = camUp, back = camBack;
    auto rotateBasis = [&](Vector3 axis, float rad) {
        if (std::abs(rad) < 1e-8f) return;
        right = Vector3RotateByAxisAngle(right, axis, rad);
        up = Vector3RotateByAxisAngle(up, axis, rad);
        back = Vector3RotateByAxisAngle(back, axis, rad);
    };
    const float deg2rad = 0.01745329252f;
    // Roll about back, then pitch about right, then yaw about up (all in
    // camera space, applied to the basis vectors themselves).
    rotateBasis(camBack, (tune.rollDeg + extraRollRad / deg2rad) * deg2rad);
    rotateBasis(camRight, (tune.pitchDeg + extraPitchRad / deg2rad) * deg2rad);
    rotateBasis(camUp, (tune.yawDeg + extraYawRad / deg2rad) * deg2rad);

    const float s = std::max(0.0001f, tune.scale);
    // raylib 5.5 Matrix fields mN are column-major elements (col*4+row):
    // first column = right, second = up, third = back, fourth = origin.
    Matrix m{};
    m.m0 = right.x * s;  m.m1 = right.y * s;  m.m2 = right.z * s;   m.m3 = 0.0f;
    m.m4 = up.x * s;     m.m5 = up.y * s;     m.m6 = up.z * s;      m.m7 = 0.0f;
    m.m8 = back.x * s;   m.m9 = back.y * s;   m.m10 = back.z * s;   m.m11 = 0.0f;
    m.m12 = origin.x;    m.m13 = origin.y;    m.m14 = origin.z;     m.m15 = 1.0f;
    return m;
}


// ------------------------------------------------------------ third person

bool FbxClone::Build(const FbxModel &model) {
    Unload();
    std::string error;
    const bool dynamic = model.Skinned() || !model.animations.empty();
    if (!BuildGpuParts(model, dynamic, parts, error)) return false;
    player.Init(model);
    ready = true;
    return true;
}

void FbxClone::Unload() {
    for (FbxViewmodelPart &p : parts) {
        if (p.mesh.vertexCount > 0) UnloadMesh(p.mesh);
        if (p.material.maps) UnloadMaterial(p.material);
        p = FbxViewmodelPart{};
    }
    parts.clear();
    player = FbxAnimPlayer{};
    ready = false;
}

void FbxClone::UpdatePose(const FbxModel &model, float dt) {
    if (!ready) return;
    player.Update(model, dt);
    if (!player.poseDirty) return;
    player.poseDirty = false;
    const int animIdx = player.playing ? player.anim : -1;
    const double t = player.playing ? player.time : 0.0;
    std::vector<FbxMat4> nodeWorld;
    FbxEvaluateNodes(model, animIdx, t, nodeWorld);
    SkinPartsInto(model, parts, nodeWorld);
}

void FbxClone::Draw(const Matrix &placement) const {
    if (!ready) return;
    for (const FbxViewmodelPart &p : parts) {
        if (p.mesh.vertexCount > 0)
            DrawMesh(p.mesh, p.material, placement);
    }
}

Matrix FbxThirdPersonPlacement(const Vec3 &feet, float yaw, float pitch, float scale) {
    Vec3 right = RightFromYaw(yaw);
    Vec3 horizFwd{std::sin(yaw), 0.0f, -std::cos(yaw)};
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    Vec3 fwd = horizFwd * cp + Vec3{0, 1, 0} * sp;
    Vec3 back = fwd * -1.0f;
    Vec3 up = Normalize(Cross(back, right));
    if (LengthSq(up) < 0.5f) up = {0, 1, 0};
    Vec3 origin = feet + Vec3{0, 1.22f, 0} + horizFwd * 0.28f + right * 0.24f;
    FbxViewmodelTune tune;
    tune.scale = std::max(0.0001f, scale);
    return FbxViewmodelPlacement({origin.x, origin.y, origin.z},
                                 {right.x, right.y, right.z},
                                 {up.x, up.y, up.z},
                                 {back.x, back.y, back.z}, tune);
}

} // namespace rc
