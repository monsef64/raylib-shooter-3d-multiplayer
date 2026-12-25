// fbx_model.h -- FBX loading for first-person viewmodel weapons (CPU side).
//
// Wraps the vendored ufbx library (third_party/ufbx, MIT/public-domain):
// parses .fbx files (binary + ASCII, embedded or external textures),
// extracts per-material mesh parts, samples every animation stack into
// plain per-node TRS tracks, and CPU-skins vertices against those tracks.
// Everything is plain data with no raylib types, so the whole loader is
// headless-testable (tests/core_tests.cpp); src/fbx_bridge.cpp turns the
// result into raylib meshes and animates them for the viewmodel.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "math3d.h"

namespace rc {

// Column-major 4x4 matrix (element [col*4+row]); matches raylib's Matrix,
// so the bridge can hand these over directly.
struct FbxMat4 {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    static FbxMat4 Identity() { return FbxMat4{}; }
};
FbxMat4 FbxMat4Mul(const FbxMat4 &a, const FbxMat4 &b); // a * b (b applied first)
Vec3 FbxMat4TransformPoint(const FbxMat4 &mat, const Vec3 &p);
Vec3 FbxMat4TransformVector(const FbxMat4 &mat, const Vec3 &v); // direction, no translation
FbxMat4 FbxMat4FromTRS(const Vec3 &pos, const float quat[4] /* x,y,z,w */, const Vec3 &scale);

// One interleaved vertex of a mesh part (bind-pose geometry space).
// bone/boneWeight hold the (up to) 4 strongest skin influences, weights
// normalized to sum to 1; unused slots have weight 0. For unskinned parts
// bone weights are ignored (bone[0] = 0, boneWeight[0] = 1).
struct FbxVertex {
    float pos[3] = {0, 0, 0};
    float normal[3] = {0, 1, 0};
    float uv[2] = {0, 0};
    uint16_t bone[4] = {0, 0, 0, 0};
    float boneWeight[4] = {1, 0, 0, 0};
};

// One bone (skin cluster): transforms geometry-space vertices into the
// bone's animated space via boneWorld * geometryToBone.
struct FbxSkinCluster {
    int boneNode = -1; // index into FbxModel node arrays (-1 = missing bone)
    FbxMat4 geometryToBone;
};

// A mesh segment sharing one material (one Instanced mesh part in ufbx).
struct FbxPart {
    int meshIndex = -1;
    int nodeIndex = -1;      // mesh instance node (used for static parts)
    int skinDeformer = -1;   // index into FbxModel::skinDeformers, -1 = static
    std::vector<FbxVertex> vertices;
    std::vector<uint32_t> indices;
    float diffuse[4] = {1, 1, 1, 1};
    float specular[3] = {0, 0, 0}; // linear specular tint (FBX specular_color)
    float shininess = 0.2f;        // 0..1 (FBX specular_exponent / 100)
    float metallic = 0.0f;         // 0..1 (PBR metallic, when present)
    float roughness = 0.9f;        // 0..1 (PBR roughness, when present) // material base/diffuse colour (linear-ish, as authored)
    std::string materialName;
    std::string texturePath;         // external diffuse texture file to load (may be empty)
    std::vector<uint8_t> textureData; // embedded diffuse texture bytes (if any)
    std::string textureExt;          // ".png" / ".jpg" / ... for LoadImageFromMemory
    Vec3 boundsMin{};                // bind-pose geometry-space bounds
    Vec3 boundsMax{};
};

// Sampled animation for one node. A channel with an empty vector is constant
// over the whole stack and reads from the const* member instead.
struct FbxAnimTrack {
    Vec3 constPos{};
    float constQuat[4] = {0, 0, 0, 1};
    Vec3 constScale{1, 1, 1};
    std::vector<Vec3> pos;
    std::vector<std::array<float, 4>> rot; // quaternions (x,y,z,w)
    std::vector<Vec3> scale;
};

struct FbxAnimation {
    std::string name; // animation stack name, as authored
    double timeBegin = 0.0;
    double timeEnd = 0.0;
    float framerate = 30.0f; // frames per second of the sampled tracks
    int numFrames = 0;
    std::vector<FbxAnimTrack> tracks; // one per node (FbxModel::nodeCount)
};

// Gameplay slot an animation stack fills, matched from its name.
// Animation stack names in real packs vary wildly ("Aim Down Sight Fire",
// "AR_Shoot_ADS", "Take 001"...). Classification is substring based on the
// lower-cased stack name, most specific first: ADS-fire before fire before
// ads/aim; melee/throw before generic attack verbs.
enum class FbxAnimKind { None, Idle, Shoot, Ads, AdsShoot, Reload, Equip, Holster, Swing,
                         Throw, Walk, Run, Jump, Inspect };
FbxAnimKind ClassifyFbxAnim(const std::string &name);

struct FbxSkinDeformer {
    int meshIndex = -1;
    std::vector<FbxSkinCluster> clusters;
};

struct FbxModel {
    bool ok = false;
    std::string path;
    std::string error; // human-readable reason when ok == false
    std::vector<FbxPart> parts;
    std::vector<FbxSkinDeformer> skinDeformers;
    std::vector<FbxAnimation> animations;

    int nodeCount = 0;
    std::vector<int> nodeParent;    // -1 for the root
    std::vector<int> nodeEvalOrder; // parents before children
    std::vector<FbxMat4> nodeLocalRest;      // node_to_parent in bind pose
    std::vector<FbxMat4> nodeGeometryToNode; // geometry_to_node per node
    std::vector<std::string> nodeNames;

    Vec3 boundsMin{}; // union of bind-pose (geometry-space) part bounds
    Vec3 boundsMax{};

    size_t TriangleCount() const;
    bool Skinned() const { return !skinDeformers.empty(); }
};

// Load and convert an .fbx file. Never throws; check ok/error.
FbxModel LoadFbxModel(const std::string &path);

// Evaluate world matrices for every node at `time` seconds inside animation
// `animIndex` (sampled tracks; time is clamped to the stack range).
// animIndex < 0 (or a model without animations) evaluates the bind pose.
// outWorld is resized to nodeCount.
void FbxEvaluateNodes(const FbxModel &model, int animIndex, double time,
                      std::vector<FbxMat4> &outWorld);

// Skin (or statically transform) one part's vertices against the given node
// world matrices. outPos/outNormal receive 3 floats per vertex (positions
// in model/world space, normals normalized).
void FbxSkinPart(const FbxModel &model, const FbxPart &part,
                 const std::vector<FbxMat4> &nodeWorld,
                 std::vector<float> &outPos, std::vector<float> &outNormal);

// First animation whose ClassifyFbxAnim() == kind, or -1.
int FbxFindAnimation(const FbxModel &model, FbxAnimKind kind);
// Find a stack by (case-insensitive) exact name; falls back to a unique
// substring match. Returns -1 when nothing (or several stacks) match.
int FbxFindAnimationByName(const FbxModel &model, const std::string &name);

} // namespace rc
