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

Color ColorFromDiffuse(const float diffuse[4]) {
    auto byte = [](float v) {
        return static_cast<uint8_t>(std::max(0.0f, std::min(1.0f, v)) * 255.0f + 0.5f);
    };
    return Color{byte(diffuse[0]), byte(diffuse[1]), byte(diffuse[2]), byte(diffuse[3])};
}

} // namespace

// ------------------------------------------------------------- anim player

void FbxAnimPlayer::Init(const FbxModel &model) {
    idleAnim = FbxFindAnimation(model, FbxAnimKind::Idle);
    shootAnim = FbxFindAnimation(model, FbxAnimKind::Shoot);
    reloadAnim = FbxFindAnimation(model, FbxAnimKind::Reload);
    equipAnim = FbxFindAnimation(model, FbxAnimKind::Equip);
    swingAnim = FbxFindAnimation(model, FbxAnimKind::Swing);
    anim = -1;
    time = 0.0;
    playing = false;
    loop = false;
    poseDirty = true;
    PlayIdle(model);
}

void FbxAnimPlayer::PlayIdle(const FbxModel &model) {
    int idx = idleAnim;
    if (idx < 0 && !model.animations.empty()) idx = 0; // packs often name stack 1 "Take 001"
    if (idx >= 0) {
        anim = idx;
        time = model.animations[static_cast<size_t>(idx)].timeBegin;
        playing = true;
        loop = true;
    } else {
        anim = -1;
        time = 0.0;
        playing = false;
        loop = false;
    }
    poseDirty = true;
}

void FbxAnimPlayer::PlayOnce(const FbxModel &model, int animIndex) {
    if (animIndex < 0 || animIndex >= static_cast<int>(model.animations.size())) return;
    anim = animIndex;
    time = model.animations[static_cast<size_t>(animIndex)].timeBegin;
    playing = true;
    loop = false;
    poseDirty = true;
}

void FbxAnimPlayer::TriggerShoot(const FbxModel &model, bool melee) {
    int idx = melee ? (swingAnim >= 0 ? swingAnim : shootAnim) : shootAnim;
    if (idx >= 0) PlayOnce(model, idx);
}

void FbxAnimPlayer::TriggerReload(const FbxModel &model) {
    if (reloadAnim >= 0) PlayOnce(model, reloadAnim);
}

void FbxAnimPlayer::TriggerEquip(const FbxModel &model) {
    if (equipAnim >= 0) PlayOnce(model, equipAnim);
    else PlayIdle(model);
}

void FbxAnimPlayer::Update(const FbxModel &model, float dt) {
    if (!playing || anim < 0 || anim >= static_cast<int>(model.animations.size())) return;
    const FbxAnimation &a = model.animations[static_cast<size_t>(anim)];
    poseDirty = true;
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
    return loop ? "idle(loop)" : "oneshot";
}

// --------------------------------------------------------------- viewmodel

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

    // raylib 5.5 mesh indices are 16-bit, so a part with more than 65535
    // vertices is split into several GPU parts (triangle-aligned chunks,
    // each with locally remapped vertices). Skinning still runs over the
    // whole CPU part; remap gathers the result per chunk at update time.
    struct Chunk {
        std::vector<uint32_t> verts;      // source vertex ids, local order
        std::vector<unsigned short> indices;
    };
    auto unloadFresh = [&]() {
        for (FbxViewmodelPart &done : fresh.parts) {
            if (done.mesh.vertexCount > 0) UnloadMesh(done.mesh);
            if (done.material.maps) UnloadMaterial(done.material);
        }
        fresh.parts.clear();
    };

    for (size_t pi = 0; pi < fresh.model.parts.size(); pi++) {
        const FbxPart &part = fresh.model.parts[pi];

        // Load the diffuse texture once per part; only the first chunk's
        // material owns it (UnloadMaterial would free it per material).
        Texture2D tex{};
        if (!part.textureData.empty()) {
            std::string ext = part.textureExt.empty() ? ".png" : part.textureExt;
            Image img = LoadImageFromMemory(ext.c_str(), part.textureData.data(),
                                            static_cast<int>(part.textureData.size()));
            if (img.data) {
                tex = LoadTextureFromImage(img);
                UnloadImage(img);
            }
        } else if (!part.texturePath.empty()) {
            tex = LoadTexture(part.texturePath.c_str());
        }
        if (tex.id != 0) {
            GenTextureMipmaps(&tex);
            SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
        }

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
            FbxViewmodelPart out;
            out.partIndex = static_cast<int>(pi);
            if (!singleChunk) out.remap = chunk.verts;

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
                error = "out of memory building mesh for '" + path + "'";
                unloadFresh();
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
            out.mesh = mesh;

            out.material = LoadMaterialDefault();
            out.material.maps[MATERIAL_MAP_DIFFUSE].color = ColorFromDiffuse(part.diffuse);
            if (tex.id != 0 && ci == 0)
                out.material.maps[MATERIAL_MAP_DIFFUSE].texture = tex;
            fresh.parts.push_back(std::move(out));
        }
        // A part whose texture failed to attach to any chunk (no chunks at
        // all) still needs its texture freed.
        if (tex.id != 0 && chunks.empty()) UnloadTexture(tex);
    }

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

    // Skin each distinct source part once, then hand the result to its GPU
    // chunk(s) (identity copy, or a gather through the chunk remap).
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

} // namespace rc
