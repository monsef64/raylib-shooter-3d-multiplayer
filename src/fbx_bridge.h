// fbx_bridge.h -- raylib side of FBX viewmodels (see core/fbx_model.h).
//
// Owns the GPU meshes/materials for one weapon's FBX file, plays its
// animation stacks (idle/shoot/reload/equip/swing) and CPU-skins the
// vertices each frame. The game shell calls UpdatePose(dt) + Draw with a
// camera-space placement matrix and falls back to the built-in box
// viewmodel when no FBX is loaded for the current weapon.
#pragma once

#include <string>
#include <vector>

#include "raylib.h"

#include "core/fbx_model.h"

namespace rc {

struct FbxViewmodelTune {
    Vec3 offset{};          // camera-space metres: x right, y up, z forward
    float yawDeg = 0.0f;    // extra rotation about camera up (deg)
    float pitchDeg = 0.0f;  // extra rotation about camera right (deg)
    float rollDeg = 0.0f;   // extra rotation about camera forward (deg)
    float scale = 1.0f;     // uniform model scale
};

// One-shot/looping animation playback over an FbxModel's sampled stacks.
struct FbxAnimPlayer {
    int idleAnim = -1, shootAnim = -1, reloadAnim = -1, equipAnim = -1, swingAnim = -1;
    int adsAnim = -1, adsShootAnim = -1, holsterAnim = -1, throwAnim = -1;
    int walkAnim = -1, runAnim = -1, jumpAnim = -1;
    int anim = -1;          // currently playing stack (-1 = bind pose)
    double time = 0.0;      // seconds inside the current stack
    bool playing = false;
    bool loop = false;
    bool poseDirty = true;  // vertices must be re-skinned on next UpdatePose
    // Locomotion/pose request for the loop layer (used by the player's own
    // third-person clone; in first person idle/ads base selection only).
    bool wantsMoving = false;
    bool wantsAirborne = false;
    bool wantsAds = false;
    bool wantsSprint = false;

    void Init(const FbxModel &model);
    void PlayIdle(const FbxModel &model);
    void PlayLoop(const FbxModel &model, int animIndex); // looping locomotion/base
    void PlayOnce(const FbxModel &model, int animIndex);
    void TriggerShoot(const FbxModel &model, bool melee);
    void TriggerShoot(const FbxModel &model, bool melee, bool ads);
    void TriggerReload(const FbxModel &model);
    void TriggerEquip(const FbxModel &model);
    void TriggerHolster(const FbxModel &model);
    void TriggerThrow(const FbxModel &model);
    void TriggerMelee(const FbxModel &model);
    // Assign/read the stack used for an action (user override or auto-detect).
    void SetAnim(FbxAnimKind kind, int animIndex);
    int AnimFor(FbxAnimKind kind) const;
    // Advance the clock; a finished one-shot falls back to the loop layer
    // (idle/ads/walk/run/jump chosen from the wants* flags) or bind pose.
    void Update(const FbxModel &model, float dt);
    const char *StateName() const;
};

struct FbxViewmodelPart {
    Mesh mesh{};
    Material material{};
    int partIndex = -1; // index into FbxViewmodel::model.parts
    // When the source part exceeds raylib 5.5's 16-bit index limit it is
    // split into several of these; remap then lists the source vertex ids
    // in local order (empty = identity over the whole part).
    std::vector<uint32_t> remap;
    std::vector<float> posBuf;
    std::vector<float> nrmBuf;
};

struct FbxViewmodel {
    bool ready = false;
    std::string path;
    FbxModel model;
    std::vector<FbxViewmodelPart> parts;
    FbxAnimPlayer player;
    std::vector<FbxMat4> nodeWorld;

    // Skin the current pose into the GPU buffers (cheap when idle-static).
    void UpdatePose(float dt);
    // Draw all parts with the given placement matrix (model space -> world).
    void Draw(const Matrix &placement) const;
};

// A third-person clone of a viewmodel: shares the loaded FbxModel (same
// skeleton/stacks) but owns its own GPU meshes so every remote player can
// animate independently. Used to show the held weapon on other players.
struct FbxClone {
    std::vector<FbxViewmodelPart> parts;
    FbxAnimPlayer player;
    bool ready = false;

    // Upload per-clone meshes from the shared model (bind pose vertices).
    bool Build(const FbxModel &model);
    void Unload();
    // Advance animation + re-skin into this clone's GPU buffers.
    void UpdatePose(const FbxModel &model, float dt);
    void Draw(const Matrix &placement) const;
};

// Third-person placement: the clone is held at the owner's chest, pointed
// along their yaw/pitch (model X right / Y up / Z back maps to the owner's
// right/up/back). `scale` folds a full-size first-person model down to a
// carried weapon.
Matrix FbxThirdPersonPlacement(const Vec3 &feet, float yaw, float pitch, float scale);

// Load + upload an FBX viewmodel. On failure returns false, fills `error`,
// and leaves `vm` unloaded (safe to keep calling Draw-less fallback paths).
bool LoadFbxViewmodel(FbxViewmodel &vm, const std::string &path, std::string &error);
void UnloadFbxViewmodel(FbxViewmodel &vm);

// Build the placement matrix: model space (ufbx right-handed Y-up,
// X right / Y up / Z backward, i.e. raylib world convention) rotated into
// the camera frame (right/up/back axes), then the player's tune rotation
// (yaw about up, pitch about right, roll about back) and uniform scale,
// translated to `origin`. Extra yaw/pitch/roll (radians, camera axes) are
// added on top for procedural effects like the katana swing.
Matrix FbxViewmodelPlacement(Vector3 origin, Vector3 camRight, Vector3 camUp, Vector3 camBack,
                             const FbxViewmodelTune &tune,
                             float extraYawRad = 0.0f, float extraPitchRad = 0.0f,
                             float extraRollRad = 0.0f);

} // namespace rc
