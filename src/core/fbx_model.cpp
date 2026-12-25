// fbx_model.cpp -- CPU-side FBX loading/animation via vendored ufbx.
// See fbx_model.h for the design. Texture files are only resolved and
// copied (never decoded) here; decoding/uploading is the raylib bridge's job.
#include "core/fbx_model.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unordered_map>

#include "ufbx.h"

namespace rc {
namespace {

// ---------------------------------------------------------------- utilities

std::string LowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
bool Contains(const std::string &s, const char *needle) {
    return s.find(needle) != std::string::npos;
}
std::string UfbxStr(const ufbx_string &s) {
    return s.data && s.length > 0 ? std::string(s.data, s.length) : std::string();
}
std::string NormalizeSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}
bool FileExists(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return in.good();
}
std::string DirOf(const std::string &path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? std::string() : path.substr(0, p + 1);
}
std::string BaseNameOf(const std::string &path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}
std::string ExtOfLower(const std::string &path) {
    size_t p = path.find_last_of('.');
    if (p == std::string::npos) return std::string();
    return LowerAscii(path.substr(p));
}
bool IsAbsolutePath(const std::string &p) {
    if (!p.empty() && p[0] == '/') return true;
    return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':';
}
std::string GuessImageExt(const uint8_t *data, size_t size, const std::string &fallbackName) {
    if (data && size >= 4 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
        return ".png";
    if (data && size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF)
        return ".jpg";
    if (data && size >= 6 && std::memcmp(data, "GIF8", 4) == 0)
        return ".gif";
    if (data && size >= 2 && data[0] == 'B' && data[1] == 'M')
        return ".bmp";
    std::string ext = ExtOfLower(fallbackName);
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".gif" ||
        ext == ".tga")
        return ext == ".jpeg" ? std::string(".jpg") : ext;
    return ".png";
}

FbxMat4 FromUfbx(const ufbx_matrix &m) {
    FbxMat4 out;
    // ufbx_matrix is column-major 3x4: cols[0..3] of vec3.
    out.m[0] = static_cast<float>(m.v[0]);  out.m[1] = static_cast<float>(m.v[1]);
    out.m[2] = static_cast<float>(m.v[2]);  out.m[3] = 0.0f;
    out.m[4] = static_cast<float>(m.v[3]);  out.m[5] = static_cast<float>(m.v[4]);
    out.m[6] = static_cast<float>(m.v[5]);  out.m[7] = 0.0f;
    out.m[8] = static_cast<float>(m.v[6]);  out.m[9] = static_cast<float>(m.v[7]);
    out.m[10] = static_cast<float>(m.v[8]); out.m[11] = 0.0f;
    out.m[12] = static_cast<float>(m.v[9]); out.m[13] = static_cast<float>(m.v[10]);
    out.m[14] = static_cast<float>(m.v[11]); out.m[15] = 1.0f;
    return out;
}

void QuatSlerp(const float a[4], const float b[4], float t, float out[4]) {
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    float bb[4] = {b[0], b[1], b[2], b[3]};
    if (dot < 0.0f) { // shortest arc
        dot = -dot;
        for (float &v : bb) v = -v;
    }
    if (dot > 0.9995f) { // nearly identical: nlerp is fine
        for (int i = 0; i < 4; i++) out[i] = a[i] + (bb[i] - a[i]) * t;
    } else {
        float theta = std::acos(std::max(-1.0f, std::min(1.0f, dot)));
        float sinTheta = std::sin(theta);
        float wa = std::sin((1.0f - t) * theta) / sinTheta;
        float wb = std::sin(t * theta) / sinTheta;
        for (int i = 0; i < 4; i++) out[i] = wa * a[i] + wb * bb[i];
    }
    float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
    if (len > 1e-8f)
        for (int i = 0; i < 4; i++) out[i] /= len;
    else {
        out[0] = out[1] = out[2] = 0.0f;
        out[3] = 1.0f;
    }
}

} // namespace

// ------------------------------------------------------------------- mat4

FbxMat4 FbxMat4Mul(const FbxMat4 &a, const FbxMat4 &b) {
    FbxMat4 r;
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a.m[k * 4 + row] * b.m[col * 4 + k];
            r.m[col * 4 + row] = s;
        }
    }
    return r;
}

Vec3 FbxMat4TransformPoint(const FbxMat4 &mat, const Vec3 &p) {
    float x = mat.m[0] * p.x + mat.m[4] * p.y + mat.m[8] * p.z + mat.m[12];
    float y = mat.m[1] * p.x + mat.m[5] * p.y + mat.m[9] * p.z + mat.m[13];
    float z = mat.m[2] * p.x + mat.m[6] * p.y + mat.m[10] * p.z + mat.m[14];
    float w = mat.m[3] * p.x + mat.m[7] * p.y + mat.m[11] * p.z + mat.m[15];
    if (std::abs(w) > 1e-8f && std::abs(w - 1.0f) > 1e-8f) { x /= w; y /= w; z /= w; }
    return {x, y, z};
}

Vec3 FbxMat4TransformVector(const FbxMat4 &mat, const Vec3 &v) {
    return {mat.m[0] * v.x + mat.m[4] * v.y + mat.m[8] * v.z,
            mat.m[1] * v.x + mat.m[5] * v.y + mat.m[9] * v.z,
            mat.m[2] * v.x + mat.m[6] * v.y + mat.m[10] * v.z};
}

FbxMat4 FbxMat4FromTRS(const Vec3 &pos, const float quat[4], const Vec3 &scale) {
    float x = quat[0], y = quat[1], z = quat[2], w = quat[3];
    float len = std::sqrt(x * x + y * y + z * z + w * w);
    if (len < 1e-8f) { x = y = z = 0.0f; w = 1.0f; len = 1.0f; }
    x /= len; y /= len; z /= len; w /= len;
    float xx = x * x, yy = y * y, zz = z * z;
    float xy = x * y, xz = x * z, yz = y * z;
    float wx = w * x, wy = w * y, wz = w * z;
    FbxMat4 r;
    // columns: (R * S) with R the quaternion rotation matrix (column-major)
    r.m[0] = (1.0f - 2.0f * (yy + zz)) * scale.x;
    r.m[1] = (2.0f * (xy + wz)) * scale.x;
    r.m[2] = (2.0f * (xz - wy)) * scale.x;
    r.m[3] = 0.0f;
    r.m[4] = (2.0f * (xy - wz)) * scale.y;
    r.m[5] = (1.0f - 2.0f * (xx + zz)) * scale.y;
    r.m[6] = (2.0f * (yz + wx)) * scale.y;
    r.m[7] = 0.0f;
    r.m[8] = (2.0f * (xz + wy)) * scale.z;
    r.m[9] = (2.0f * (yz - wx)) * scale.z;
    r.m[10] = (1.0f - 2.0f * (xx + yy)) * scale.z;
    r.m[11] = 0.0f;
    r.m[12] = pos.x; r.m[13] = pos.y; r.m[14] = pos.z; r.m[15] = 1.0f;
    return r;
}

// ------------------------------------------------------------------ classify

FbxAnimKind ClassifyFbxAnim(const std::string &name) {
    std::string n = LowerAscii(name);
    const bool hasAds = Contains(n, "ads") || Contains(n, "aim") || Contains(n, "scope") ||
                        Contains(n, "sight");
    const bool fires = Contains(n, "shoot") || Contains(n, "shot") || Contains(n, "fire");
    // Most specific first. Note "knife" is deliberately NOT an early melee
    // trigger: pack stacks are named like "Knife Idle"/"Knife Walk", and a
    // bare "knife" substring test classified the idle as a swing (the real
    // knife idle bug). Bare "knife" is only a last-resort swing hint.
    if (hasAds && fires) return FbxAnimKind::AdsShoot;
    if (Contains(n, "reload")) return FbxAnimKind::Reload;
    if (Contains(n, "throw") || Contains(n, "toss") || Contains(n, "grenade"))
        return FbxAnimKind::Throw;
    if (Contains(n, "melee") || Contains(n, "swing") || Contains(n, "slash") ||
        Contains(n, "chop") || Contains(n, "stab") || Contains(n, "strike"))
        return FbxAnimKind::Swing;
    if (fires) return FbxAnimKind::Shoot;
    if (hasAds) return FbxAnimKind::Ads;
    if (Contains(n, "holster") || Contains(n, "putaway") || Contains(n, "put away") ||
        Contains(n, "lower"))
        return FbxAnimKind::Holster;
    if (Contains(n, "equip") || Contains(n, "draw") || Contains(n, "raise") ||
        Contains(n, "switch") || Contains(n, "deploy") || Contains(n, "unsheath"))
        return FbxAnimKind::Equip;
    if (Contains(n, "jump") || Contains(n, "leap")) return FbxAnimKind::Jump;
    if (Contains(n, "run") || Contains(n, "sprint")) return FbxAnimKind::Run;
    if (Contains(n, "walk")) return FbxAnimKind::Walk;
    if (Contains(n, "inspect")) return FbxAnimKind::Inspect;
    if (Contains(n, "idle") || Contains(n, "default") || Contains(n, "neutral") ||
        Contains(n, "stand") || Contains(n, "none"))
        return FbxAnimKind::Idle;
    if (Contains(n, "attack")) return FbxAnimKind::Swing; // generic attack, incl. "knife_attack"
    if (Contains(n, "knife")) return FbxAnimKind::Swing;  // last resort only
    return FbxAnimKind::None;
}

int FbxFindAnimationByName(const FbxModel &model, const std::string &name) {
    if (name.empty()) return -1;
    const std::string want = LowerAscii(name);
    for (size_t i = 0; i < model.animations.size(); i++)
        if (LowerAscii(model.animations[i].name) == want) return static_cast<int>(i);
    int found = -1, count = 0;
    for (size_t i = 0; i < model.animations.size(); i++) {
        if (LowerAscii(model.animations[i].name).find(want) != std::string::npos) {
            found = static_cast<int>(i);
            count++;
        }
    }
    return count == 1 ? found : -1;
}

int FbxFindAnimation(const FbxModel &model, FbxAnimKind kind) {
    if (kind == FbxAnimKind::Idle) {
        // Several stacks may classify as idle ("Knife_Idle", "Idle_ADS"...):
        // prefer exact/ending "|idle"/"idle" names, then shorter names.
        int best = -1, bestScore = -1;
        for (size_t i = 0; i < model.animations.size(); i++) {
            if (ClassifyFbxAnim(model.animations[i].name) != kind) continue;
            std::string n = LowerAscii(model.animations[i].name);
            int score = 1;
            const bool endsIdle = n.size() >= 4 && n.compare(n.size() - 4, 4, "idle") == 0;
            if (n == "idle" || endsIdle || n.find("|idle") != std::string::npos) score = 3;
            else if (n.rfind("idle", 0) == 0) score = 2;
            bool better = score > bestScore;
            if (!better && score == bestScore && best >= 0)
                better = n.size() < model.animations[static_cast<size_t>(best)].name.size();
            if (better) { best = static_cast<int>(i); bestScore = score; }
        }
        return best;
    }
    for (size_t i = 0; i < model.animations.size(); i++)
        if (ClassifyFbxAnim(model.animations[i].name) == kind) return static_cast<int>(i);
    return -1;
}

size_t FbxModel::TriangleCount() const {
    size_t tris = 0;
    for (const FbxPart &p : parts) tris += p.indices.size() / 3;
    return tris;
}

// -------------------------------------------------------------------- loading

FbxModel LoadFbxModel(const std::string &path) {
    FbxModel model;
    model.path = path;

    ufbx_load_opts opts{};
    opts.load_external_files = true;
    opts.ignore_missing_external_files = true;
    opts.generate_missing_normals = true;
    opts.clean_skin_weights = true;
    opts.evaluate_skinning = false; // we skin ourselves against sampled tracks
    opts.target_unit_meters = 1.0;  // normalize cm/inch/etc. exports to metres
    opts.target_axes = ufbx_axes_right_handed_y_up;

    ufbx_error error{};
    ufbx_scene *scene = ufbx_load_file(path.c_str(), &opts, &error);
    if (!scene) {
        model.error = "ufbx failed to load '" + path + "'";
        if (error.description.length > 0)
            model.error += ": " + UfbxStr(error.description);
        return model;
    }

    // Node index lookup (pointer -> position in scene->nodes).
    std::unordered_map<const ufbx_node *, int> nodeIndexOf;
    model.nodeCount = static_cast<int>(scene->nodes.count);
    model.nodeParent.assign(static_cast<size_t>(model.nodeCount), -1);
    model.nodeLocalRest.resize(static_cast<size_t>(model.nodeCount));
    model.nodeGeometryToNode.resize(static_cast<size_t>(model.nodeCount));
    model.nodeNames.resize(static_cast<size_t>(model.nodeCount));
    for (size_t i = 0; i < scene->nodes.count; i++) {
        ufbx_node *node = scene->nodes.data[i];
        nodeIndexOf[node] = static_cast<int>(i);
        model.nodeNames[i] = UfbxStr(node->name);
        model.nodeLocalRest[i] = FromUfbx(node->node_to_parent);
        model.nodeGeometryToNode[i] = FromUfbx(node->geometry_to_node);
        if (node->parent) {
            auto it = nodeIndexOf.find(node->parent);
            // Parent may appear later in the array: resolve in a second pass.
            model.nodeParent[i] = it != nodeIndexOf.end() ? it->second : -2;
        }
    }
    for (size_t i = 0; i < scene->nodes.count; i++) {
        if (model.nodeParent[i] == -2) {
            auto it = nodeIndexOf.find(scene->nodes.data[i]->parent);
            model.nodeParent[i] = it != nodeIndexOf.end() ? it->second : -1;
        }
    }
    // Parent-before-child evaluation order (iterative DFS from the roots).
    {
        std::vector<char> visited(static_cast<size_t>(model.nodeCount), 0);
        std::vector<int> stack;
        auto visit = [&](int root) {
            if (root < 0 || visited[static_cast<size_t>(root)]) return;
            stack.push_back(root);
            while (!stack.empty()) {
                int n = stack.back();
                stack.pop_back();
                if (visited[static_cast<size_t>(n)]) continue;
                visited[static_cast<size_t>(n)] = 1;
                model.nodeEvalOrder.push_back(n);
                ufbx_node *node = scene->nodes.data[static_cast<size_t>(n)];
                // Push children reversed so order stays stable/readable.
                for (size_t c = node->children.count; c-- > 0;) {
                    auto it = nodeIndexOf.find(node->children.data[c]);
                    if (it != nodeIndexOf.end()) stack.push_back(it->second);
                }
            }
        };
        for (int i = 0; i < model.nodeCount; i++)
            if (model.nodeParent[static_cast<size_t>(i)] < 0) visit(i);
        for (int i = 0; i < model.nodeCount; i++) visit(i); // stragglers/cycles
    }

    const std::string fbxDir = DirOf(path);

    // ---- meshes -> parts -------------------------------------------------
    for (size_t mi = 0; mi < scene->meshes.count; mi++) {
        ufbx_mesh *mesh = scene->meshes.data[mi];
        if (!mesh->vertex_position.exists || !mesh->vertex_indices.data) continue;

        // Skin influences per logical vertex (top-4, normalized).
        int skinDeformerIdx = -1;
        std::vector<std::array<uint16_t, 4>> vertBones;
        std::vector<std::array<float, 4>> vertWeights;
        if (mesh->skin_deformers.count > 0 && mesh->skin_deformers.data[0]) {
            ufbx_skin_deformer *skin = mesh->skin_deformers.data[0];
            skinDeformerIdx = static_cast<int>(model.skinDeformers.size());
            FbxSkinDeformer def;
            def.meshIndex = static_cast<int>(mi);
            for (size_t ci = 0; ci < skin->clusters.count; ci++) {
                ufbx_skin_cluster *cluster = skin->clusters.data[ci];
                FbxSkinCluster fc;
                fc.geometryToBone = FromUfbx(cluster->geometry_to_bone);
                if (cluster->bone_node) {
                    auto it = nodeIndexOf.find(cluster->bone_node);
                    fc.boneNode = it != nodeIndexOf.end() ? it->second : -1;
                }
                def.clusters.push_back(fc);
            }
            model.skinDeformers.push_back(std::move(def));

            vertBones.assign(mesh->num_vertices, {0, 0, 0, 0});
            vertWeights.assign(mesh->num_vertices, {0, 0, 0, 0});
            for (size_t vi = 0; vi < mesh->num_vertices && vi < skin->vertices.count; vi++) {
                ufbx_skin_vertex sv = skin->vertices.data[vi];
                float weights[4] = {0, 0, 0, 0};
                uint16_t bones[4] = {0, 0, 0, 0};
                float total = 0.0f;
                int n = 0;
                for (size_t wi = 0; wi < sv.num_weights && n < 4; wi++) {
                    size_t at = sv.weight_begin + wi;
                    if (at >= skin->weights.count) break;
                    ufbx_skin_weight w = skin->weights.data[at];
                    if (w.cluster_index >= skin->clusters.count || !(w.weight > 0.0))
                        continue;
                    bones[n] = static_cast<uint16_t>(w.cluster_index);
                    weights[n] = static_cast<float>(w.weight);
                    total += weights[n];
                    n++;
                }
                if (total > 0.0f) {
                    for (int k = 0; k < 4; k++) {
                        vertBones[vi][static_cast<size_t>(k)] = bones[k];
                        vertWeights[vi][static_cast<size_t>(k)] = k < n ? weights[k] / total : 0.0f;
                    }
                } else {
                    vertWeights[vi] = {1, 0, 0, 0}; // unbound vertex: pin to bone 0
                }
            }
        }

        for (size_t inst = 0; inst < mesh->instances.count; inst++) {
            ufbx_node *node = mesh->instances.data[inst];
            auto nit = nodeIndexOf.find(node);
            int nodeIdx = nit != nodeIndexOf.end() ? nit->second : -1;

            for (size_t pi = 0; pi < mesh->material_parts.count; pi++) {
                ufbx_mesh_part *mp = &mesh->material_parts.data[pi];
                if (mp->num_triangles == 0 || mp->num_faces == 0) continue;

                FbxPart part;
                part.meshIndex = static_cast<int>(mi);
                part.nodeIndex = nodeIdx;
                part.skinDeformer = skinDeformerIdx;

                // --- material (colour + diffuse texture + UV transform) ---
                bool hasUvTransform = false;
                ufbx_matrix uvToTexture{};
                ufbx_material *mat = nullptr;
                if (mp->index < mesh->materials.count) mat = mesh->materials.data[mp->index];
                if (mat) {
                    part.materialName = UfbxStr(mat->name);
                    const ufbx_material_map &fbxMap = mat->fbx.diffuse_color;
                    const ufbx_material_map &pbrMap = mat->pbr.base_color;
                    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
                    if (fbxMap.has_value) {
                        r = static_cast<float>(fbxMap.value_vec3.x);
                        g = static_cast<float>(fbxMap.value_vec3.y);
                        b = static_cast<float>(fbxMap.value_vec3.z);
                    }
                    if (pbrMap.has_value) {
                        if (!fbxMap.has_value) {
                            r = static_cast<float>(pbrMap.value_vec4.x);
                            g = static_cast<float>(pbrMap.value_vec4.y);
                            b = static_cast<float>(pbrMap.value_vec4.z);
                        }
                        a = static_cast<float>(pbrMap.value_vec4.w);
                    }
                    auto clamp01 = [](float v) { return std::max(0.0f, std::min(1.0f, v)); };
                    part.diffuse[0] = clamp01(r);
                    part.diffuse[1] = clamp01(g);
                    part.diffuse[2] = clamp01(b);
                    part.diffuse[3] = clamp01(a);

                    const ufbx_material_map &specMap = mat->fbx.specular_color;
                    if (specMap.has_value) {
                        part.specular[0] = clamp01(static_cast<float>(specMap.value_vec3.x));
                        part.specular[1] = clamp01(static_cast<float>(specMap.value_vec3.y));
                        part.specular[2] = clamp01(static_cast<float>(specMap.value_vec3.z));
                    }
                    const ufbx_material_map &expMap = mat->fbx.specular_exponent;
                    if (expMap.has_value)
                        part.shininess = clamp01(static_cast<float>(expMap.value_real) / 100.0f);
                    const ufbx_material_map &metalMap = mat->pbr.metalness;
                    if (metalMap.has_value)
                        part.metallic = clamp01(static_cast<float>(metalMap.value_real));
                    const ufbx_material_map &roughMap = mat->pbr.roughness;
                    if (roughMap.has_value)
                        part.roughness = clamp01(static_cast<float>(roughMap.value_real));

                    ufbx_texture *tex = nullptr;
                    if (fbxMap.texture_enabled && fbxMap.texture) tex = fbxMap.texture;
                    else if (pbrMap.texture_enabled && pbrMap.texture) tex = pbrMap.texture;
                    if (tex) {
                        hasUvTransform = tex->has_uv_transform;
                        uvToTexture = tex->uv_to_texture;
                        if (tex->content.size > 0 && tex->content.data) {
                            const uint8_t *bytes = static_cast<const uint8_t *>(tex->content.data);
                            part.textureData.assign(bytes, bytes + tex->content.size);
                            part.textureExt = GuessImageExt(bytes, tex->content.size,
                                                            UfbxStr(tex->filename));
                        } else {
                            std::string cand = UfbxStr(tex->filename);
                            if (cand.empty()) cand = UfbxStr(tex->relative_filename);
                            cand = NormalizeSlashes(cand);
                            std::string rel = NormalizeSlashes(UfbxStr(tex->relative_filename));
                            std::string chosen = cand;
                            if (!IsAbsolutePath(chosen) && !FileExists(chosen)) {
                                if (!rel.empty() && FileExists(fbxDir + rel))
                                    chosen = fbxDir + rel;
                                else if (!cand.empty() && FileExists(fbxDir + cand))
                                    chosen = fbxDir + cand;
                                else if (!BaseNameOf(cand).empty() &&
                                         FileExists(fbxDir + BaseNameOf(cand)))
                                    chosen = fbxDir + BaseNameOf(cand);
                                else if (!rel.empty())
                                    chosen = fbxDir + rel; // best guess for diagnostics
                            }
                            part.texturePath = chosen;
                            part.textureExt = ExtOfLower(chosen);
                        }
                    }
                }

                // --- geometry: triangulate faces of this material part ----
                std::vector<FbxVertex> flat;
                flat.reserve(static_cast<size_t>(mp->num_triangles) * 3);
                std::vector<uint32_t> triBuf(std::max<size_t>(mesh->max_face_triangles * 3, 3));
                const bool hasNormal = mesh->vertex_normal.exists;
                const bool hasUv = mesh->vertex_uv.exists;
                for (size_t fi = 0; fi < mp->num_faces; fi++) {
                    size_t faceIx = mp->face_indices.data[fi];
                    if (faceIx >= mesh->faces.count) continue;
                    uint32_t ntris = ufbx_triangulate_face(triBuf.data(), triBuf.size(), mesh,
                                                           mesh->faces.data[faceIx]);
                    for (uint32_t ti = 0; ti < ntris * 3; ti++) {
                        uint32_t ix = triBuf[ti];
                        if (ix >= mesh->vertex_indices.count) continue;
                        uint32_t logical = mesh->vertex_indices.data[ix];
                        FbxVertex v;
                        ufbx_vec3 pos = ufbx_get_vertex_vec3(&mesh->vertex_position, ix);
                        v.pos[0] = static_cast<float>(pos.x);
                        v.pos[1] = static_cast<float>(pos.y);
                        v.pos[2] = static_cast<float>(pos.z);
                        if (hasNormal) {
                            ufbx_vec3 nrm = ufbx_get_vertex_vec3(&mesh->vertex_normal, ix);
                            v.normal[0] = static_cast<float>(nrm.x);
                            v.normal[1] = static_cast<float>(nrm.y);
                            v.normal[2] = static_cast<float>(nrm.z);
                        }
                        if (hasUv) {
                            ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh->vertex_uv, ix);
                            float tu = static_cast<float>(uv.x), tv = static_cast<float>(uv.y);
                            if (hasUvTransform) {
                                float nu = static_cast<float>(uvToTexture.v[0]) * tu +
                                           static_cast<float>(uvToTexture.v[3]) * tv +
                                           static_cast<float>(uvToTexture.v[9]);
                                float nv = static_cast<float>(uvToTexture.v[1]) * tu +
                                           static_cast<float>(uvToTexture.v[4]) * tv +
                                           static_cast<float>(uvToTexture.v[10]);
                                tu = nu; tv = nv;
                            }
                            v.uv[0] = tu;
                            v.uv[1] = tv;
                        }
                        if (skinDeformerIdx >= 0 && logical < vertBones.size()) {
                            for (int k = 0; k < 4; k++) {
                                v.bone[k] = vertBones[logical][static_cast<size_t>(k)];
                                v.boneWeight[k] = vertWeights[logical][static_cast<size_t>(k)];
                            }
                        }
                        flat.push_back(v);
                    }
                }
                if (flat.empty()) continue;

                // Dedupe identical corners into an indexed mesh.
                part.indices.resize(flat.size());
                ufbx_vertex_stream stream{};
                stream.data = flat.data();
                stream.vertex_count = flat.size();
                stream.vertex_size = sizeof(FbxVertex);
                ufbx_error gerr{};
                size_t used = ufbx_generate_indices(&stream, 1, part.indices.data(),
                                                    flat.size(), nullptr, &gerr);
                if (gerr.type != UFBX_ERROR_NONE || used == 0 || used > flat.size()) {
                    // Fallback: keep the flat soup with sequential indices.
                    used = flat.size();
                    for (size_t i = 0; i < used; i++) part.indices[i] = static_cast<uint32_t>(i);
                }
                flat.resize(used);
                part.vertices = std::move(flat);

                part.boundsMin = {part.vertices[0].pos[0], part.vertices[0].pos[1],
                                  part.vertices[0].pos[2]};
                part.boundsMax = part.boundsMin;
                for (const FbxVertex &v : part.vertices) {
                    part.boundsMin.x = std::min(part.boundsMin.x, v.pos[0]);
                    part.boundsMin.y = std::min(part.boundsMin.y, v.pos[1]);
                    part.boundsMin.z = std::min(part.boundsMin.z, v.pos[2]);
                    part.boundsMax.x = std::max(part.boundsMax.x, v.pos[0]);
                    part.boundsMax.y = std::max(part.boundsMax.y, v.pos[1]);
                    part.boundsMax.z = std::max(part.boundsMax.z, v.pos[2]);
                }
                model.parts.push_back(std::move(part));
            }
        }
    }

    if (model.parts.empty()) {
        model.error = "no visible mesh geometry in '" + path + "'";
        ufbx_free_scene(scene);
        return model;
    }
    model.boundsMin = model.parts[0].boundsMin;
    model.boundsMax = model.parts[0].boundsMax;
    for (const FbxPart &p : model.parts) {
        model.boundsMin.x = std::min(model.boundsMin.x, p.boundsMin.x);
        model.boundsMin.y = std::min(model.boundsMin.y, p.boundsMin.y);
        model.boundsMin.z = std::min(model.boundsMin.z, p.boundsMin.z);
        model.boundsMax.x = std::max(model.boundsMax.x, p.boundsMax.x);
        model.boundsMax.y = std::max(model.boundsMax.y, p.boundsMax.y);
        model.boundsMax.z = std::max(model.boundsMax.z, p.boundsMax.z);
    }

    // ---- animation stacks: sample every node's local TRS ------------------
    // (Same approach as the ufbx viewer's example: sample evenly, collapse
    // constant channels, interpolate + compose the hierarchy at runtime.)
    constexpr float kTargetFramerate = 30.0f;
    constexpr int kMaxFrames = 2048;
    for (size_t si = 0; si < scene->anim_stacks.count; si++) {
        ufbx_anim_stack *stack = scene->anim_stacks.data[si];
        if (!stack) continue;
        FbxAnimation anim;
        anim.name = UfbxStr(stack->name);
        anim.timeBegin = stack->time_begin;
        anim.timeEnd = stack->time_end;
        double dur = anim.timeEnd - anim.timeBegin;
        int frames = 1;
        if (dur > 0.0) {
            frames = static_cast<int>(dur * kTargetFramerate) + 1;
            frames = std::max(2, std::min(kMaxFrames, frames));
            anim.framerate = static_cast<float>(frames - 1) / static_cast<float>(dur);
        } else {
            anim.framerate = kTargetFramerate;
        }
        anim.numFrames = frames;
        anim.tracks.resize(static_cast<size_t>(model.nodeCount));
        for (size_t ni = 0; ni < scene->nodes.count; ni++) {
            ufbx_node *node = scene->nodes.data[ni];
            FbxAnimTrack &track = anim.tracks[ni];
            std::vector<Vec3> poss(static_cast<size_t>(frames));
            std::vector<std::array<float, 4>> rots(static_cast<size_t>(frames));
            std::vector<Vec3> scales(static_cast<size_t>(frames));
            for (int f = 0; f < frames; f++) {
                double t = anim.timeBegin + (frames > 1 ? static_cast<double>(f) / anim.framerate : 0.0);
                ufbx_transform tr = stack->anim ? ufbx_evaluate_transform(stack->anim, node, t)
                                                : node->local_transform;
                poss[static_cast<size_t>(f)] = {static_cast<float>(tr.translation.x),
                                                static_cast<float>(tr.translation.y),
                                                static_cast<float>(tr.translation.z)};
                rots[static_cast<size_t>(f)] = {static_cast<float>(tr.rotation.x),
                                                static_cast<float>(tr.rotation.y),
                                                static_cast<float>(tr.rotation.z),
                                                static_cast<float>(tr.rotation.w)};
                scales[static_cast<size_t>(f)] = {static_cast<float>(tr.scale.x),
                                                  static_cast<float>(tr.scale.y),
                                                  static_cast<float>(tr.scale.z)};
            }
            auto collapseVec = [](std::vector<Vec3> &v, Vec3 &constant) {
                bool allSame = true;
                for (size_t i = 1; i < v.size(); i++)
                    if (!(v[i] == v[0])) { allSame = false; break; }
                if (allSame && !v.empty()) {
                    constant = v[0];
                    v.clear();
                    v.shrink_to_fit();
                } else {
                    constant = v.empty() ? Vec3{} : v[0];
                }
                return allSame;
            };
            collapseVec(poss, track.constPos);
            track.pos = std::move(poss);
            collapseVec(scales, track.constScale);
            track.scale = std::move(scales);
            bool constRot = true;
            for (size_t i = 1; i < rots.size(); i++)
                if (rots[i] != rots[0]) { constRot = false; break; }
            if (constRot && !rots.empty()) {
                for (int k = 0; k < 4; k++) track.constQuat[k] = rots[0][static_cast<size_t>(k)];
                rots.clear();
                rots.shrink_to_fit();
            } else if (!rots.empty()) {
                for (int k = 0; k < 4; k++) track.constQuat[k] = rots[0][static_cast<size_t>(k)];
            }
            track.rot = std::move(rots);
        }
        model.animations.push_back(std::move(anim));
    }

    ufbx_free_scene(scene);
    model.ok = true;
    return model;
}

// ------------------------------------------------------------------ evaluation

void FbxEvaluateNodes(const FbxModel &model, int animIndex, double time,
                      std::vector<FbxMat4> &outWorld) {
    const int n = model.nodeCount;
    outWorld.assign(static_cast<size_t>(n), FbxMat4::Identity());
    if (n <= 0) return;

    const FbxAnimation *anim = nullptr;
    if (animIndex >= 0 && animIndex < static_cast<int>(model.animations.size()))
        anim = &model.animations[static_cast<size_t>(animIndex)];
    if (anim && static_cast<int>(anim->tracks.size()) == n && anim->numFrames > 0) {
        double t = std::max(anim->timeBegin, std::min(anim->timeEnd, time));
        float ft = static_cast<float>((t - anim->timeBegin) * anim->framerate);
        ft = std::max(0.0f, std::min(static_cast<float>(anim->numFrames - 1), ft));
        int f0 = static_cast<int>(ft);
        int f1 = std::min(f0 + 1, anim->numFrames - 1);
        float mix = ft - static_cast<float>(f0);
        for (int idx : model.nodeEvalOrder) {
            const FbxAnimTrack &track = anim->tracks[static_cast<size_t>(idx)];
            Vec3 pos = track.constPos;
            if (!track.pos.empty())
                pos = LerpVec(track.pos[static_cast<size_t>(std::min(f0, static_cast<int>(track.pos.size()) - 1))],
                              track.pos[static_cast<size_t>(std::min(f1, static_cast<int>(track.pos.size()) - 1))],
                              mix);
            Vec3 scale = track.constScale;
            if (!track.scale.empty())
                scale = LerpVec(track.scale[static_cast<size_t>(std::min(f0, static_cast<int>(track.scale.size()) - 1))],
                                track.scale[static_cast<size_t>(std::min(f1, static_cast<int>(track.scale.size()) - 1))],
                                mix);
            float quat[4];
            if (!track.rot.empty()) {
                const auto &qa = track.rot[static_cast<size_t>(std::min(f0, static_cast<int>(track.rot.size()) - 1))];
                const auto &qb = track.rot[static_cast<size_t>(std::min(f1, static_cast<int>(track.rot.size()) - 1))];
                float qaArr[4] = {qa[0], qa[1], qa[2], qa[3]};
                float qbArr[4] = {qb[0], qb[1], qb[2], qb[3]};
                QuatSlerp(qaArr, qbArr, mix, quat);
            } else {
                for (int k = 0; k < 4; k++) quat[k] = track.constQuat[k];
            }
            FbxMat4 local = FbxMat4FromTRS(pos, quat, scale);
            int parent = model.nodeParent[static_cast<size_t>(idx)];
            outWorld[static_cast<size_t>(idx)] =
                parent >= 0 ? FbxMat4Mul(outWorld[static_cast<size_t>(parent)], local) : local;
        }
        return;
    }

    // Bind pose.
    for (int idx : model.nodeEvalOrder) {
        int parent = model.nodeParent[static_cast<size_t>(idx)];
        const FbxMat4 &local = model.nodeLocalRest[static_cast<size_t>(idx)];
        outWorld[static_cast<size_t>(idx)] =
            parent >= 0 ? FbxMat4Mul(outWorld[static_cast<size_t>(parent)], local) : local;
    }
}

void FbxSkinPart(const FbxModel &model, const FbxPart &part,
                 const std::vector<FbxMat4> &nodeWorld,
                 std::vector<float> &outPos, std::vector<float> &outNormal) {
    const size_t nv = part.vertices.size();
    outPos.resize(nv * 3);
    outNormal.resize(nv * 3);
    if (nv == 0) return;

    if (part.skinDeformer < 0 || part.skinDeformer >= static_cast<int>(model.skinDeformers.size())) {
        // Static part: place by the instance node's evaluated geometry matrix.
        FbxMat4 geoToWorld = FbxMat4::Identity();
        if (part.nodeIndex >= 0 && part.nodeIndex < static_cast<int>(nodeWorld.size()) &&
            part.nodeIndex < static_cast<int>(model.nodeGeometryToNode.size())) {
            geoToWorld = FbxMat4Mul(nodeWorld[static_cast<size_t>(part.nodeIndex)],
                                    model.nodeGeometryToNode[static_cast<size_t>(part.nodeIndex)]);
        }
        for (size_t i = 0; i < nv; i++) {
            const FbxVertex &v = part.vertices[i];
            Vec3 p = FbxMat4TransformPoint(geoToWorld, {v.pos[0], v.pos[1], v.pos[2]});
            Vec3 nrm = Normalize(FbxMat4TransformVector(geoToWorld, {v.normal[0], v.normal[1], v.normal[2]}));
            outPos[i * 3 + 0] = p.x; outPos[i * 3 + 1] = p.y; outPos[i * 3 + 2] = p.z;
            outNormal[i * 3 + 0] = nrm.x; outNormal[i * 3 + 1] = nrm.y; outNormal[i * 3 + 2] = nrm.z;
        }
        return;
    }

    // Skinned part: skinMatrix = boneWorld * geometryToBone per cluster.
    const FbxSkinDeformer &def = model.skinDeformers[static_cast<size_t>(part.skinDeformer)];
    std::vector<FbxMat4> skinMats;
    skinMats.reserve(def.clusters.size());
    for (const FbxSkinCluster &cluster : def.clusters) {
        if (cluster.boneNode >= 0 && cluster.boneNode < static_cast<int>(nodeWorld.size()))
            skinMats.push_back(FbxMat4Mul(nodeWorld[static_cast<size_t>(cluster.boneNode)],
                                          cluster.geometryToBone));
        else
            skinMats.push_back(FbxMat4::Identity());
    }

    for (size_t i = 0; i < nv; i++) {
        const FbxVertex &v = part.vertices[i];
        Vec3 bindPos{v.pos[0], v.pos[1], v.pos[2]};
        Vec3 bindNrm{v.normal[0], v.normal[1], v.normal[2]};
        Vec3 accPos{0, 0, 0};
        Vec3 accNrm{0, 0, 0};
        float totalW = 0.0f;
        for (int k = 0; k < 4; k++) {
            float w = v.boneWeight[k];
            if (w <= 0.0f) continue;
            uint16_t bone = v.bone[k];
            if (bone >= skinMats.size()) continue;
            const FbxMat4 &m = skinMats[bone];
            Vec3 tp = FbxMat4TransformPoint(m, bindPos);
            Vec3 tn = FbxMat4TransformVector(m, bindNrm);
            accPos += tp * w;
            accNrm += tn * w;
            totalW += w;
        }
        Vec3 p = totalW > 1e-8f ? accPos / totalW : bindPos;
        Vec3 nrm = Normalize(totalW > 1e-8f ? accNrm : bindNrm);
        outPos[i * 3 + 0] = p.x; outPos[i * 3 + 1] = p.y; outPos[i * 3 + 2] = p.z;
        outNormal[i * 3 + 0] = nrm.x; outNormal[i * 3 + 1] = nrm.y; outNormal[i * 3 + 2] = nrm.z;
    }
}

} // namespace rc
