#include "engine/character/CharacterBake.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/core/Log.hpp"

namespace character {

namespace {

const f32* find(const vector<std::pair<str, f32>>& values,
                std::string_view name) {
    for (const auto& [key, value] : values) {
        if (key == name) {
            return &value;
        }
    }
    return nullptr;
}

Vec3 anchorPosition(const JointAnchor& anchor,
                    std::span<const Vec3> positions) {
    Vec3 sum { 0.0f };
    for (const u32 vertex : anchor) {
        sum += positions[vertex];
    }
    return sum / static_cast<f32>(anchor.size());
}

// Smooth normals over the drawn triangles, gathered on BASE vertices so a
// UV seam shades as one surface. Area-weighted: the cross product is left
// unnormalised.
vector<Vec3> baseNormals(const CharacterBase& base,
                         std::span<const Vec3> positions) {
    vector<Vec3> normals(positions.size(), Vec3 { 0.0f });
    for (size_t i = 0; i + 2 < base.indices.size(); i += 3) {
        const u32 a = base.renderBase[base.indices[i]];
        const u32 b = base.renderBase[base.indices[i + 1]];
        const u32 c = base.renderBase[base.indices[i + 2]];
        const Vec3 face = glm::cross(positions[b] - positions[a],
                                     positions[c] - positions[a]);
        normals[a] += face;
        normals[b] += face;
        normals[c] += face;
    }
    for (Vec3& normal : normals) {
        const f32 length = glm::length(normal);
        normal = length > 0.0f ? normal / length : Vec3 { 0.0f, 1.0f, 0.0f };
    }
    return normals;
}

// How hard the surface bends at each base vertex, 0 (flat) to 1 (a nose
// tip, the rim of an ear): the mean over its edges of how fast the normal
// turns, smoothed once over the neighbours. What skin scatters across
// depends on it (docs/PERSONNAGES.md, "Skin and hair shading").
vector<f32> baseCurvature(const CharacterBase& base,
                          std::span<const Vec3> positions,
                          std::span<const Vec3> normals) {
    // 1/metre at which the curvature reads as 1: a radius of 8 mm.
    constexpr f32 kFullCurvature = 125.0f; // hand-tuned
    vector<f32> sum(positions.size(), 0.0f);
    vector<f32> count(positions.size(), 0.0f);
    const auto edge = [&](u32 a, u32 b) {
        const Vec3 along = positions[b] - positions[a];
        const f32 length2 = glm::dot(along, along);
        if (length2 < 1.0e-12f) {
            return;
        }
        const f32 bend =
            std::abs(glm::dot(normals[b] - normals[a], along)) / length2;
        sum[a] += bend;
        sum[b] += bend;
        count[a] += 1.0f;
        count[b] += 1.0f;
    };
    for (size_t i = 0; i + 2 < base.indices.size(); i += 3) {
        const u32 a = base.renderBase[base.indices[i]];
        const u32 b = base.renderBase[base.indices[i + 1]];
        const u32 c = base.renderBase[base.indices[i + 2]];
        edge(a, b);
        edge(b, c);
        edge(c, a);
    }
    vector<f32> raw(positions.size(), 0.0f);
    for (size_t v = 0; v < raw.size(); ++v) {
        raw[v] = count[v] > 0.0f ? sum[v] / count[v] : 0.0f;
    }
    // One pass over the neighbours: a vertex takes the mean of its edges'
    // far ends and itself.
    vector<f32> smooth = raw;
    vector<f32> weight(positions.size(), 1.0f);
    for (size_t i = 0; i + 2 < base.indices.size(); i += 3) {
        const u32 corners[3] = { base.renderBase[base.indices[i]],
                                 base.renderBase[base.indices[i + 1]],
                                 base.renderBase[base.indices[i + 2]] };
        for (int k = 0; k < 3; ++k) {
            const u32 here = corners[k];
            const u32 next = corners[(k + 1) % 3];
            smooth[here] += raw[next];
            weight[here] += 1.0f;
        }
    }
    for (size_t v = 0; v < smooth.size(); ++v) {
        smooth[v] =
            std::clamp(smooth[v] / weight[v] / kFullCurvature, 0.0f, 1.0f);
    }
    return smooth;
}

} // namespace

vector<std::pair<str, f32>> macroComponents(const CharacterBase& base,
                                            const CharacterShape& shape) {
    vector<std::pair<str, f32>> components;
    const auto add = [&](const str& name, f32 value) {
        if (name.empty()) {
            return;
        }
        for (auto& [key, total] : components) {
            if (key == name) {
                total += value;
                return;
            }
        }
        components.emplace_back(name, value);
    };
    for (const MacroAxis& axis : base.macroAxes) {
        const f32* given = find(shape.axes, axis.name);
        const f32 value = std::clamp(given ? *given : 0.5f, 0.0f, 1.0f);
        // Every component of the axis exists, at 0 unless its stretch holds
        // the value.
        for (const MacroPart& part : axis.parts) {
            add(part.low, 0.0f);
            add(part.high, 0.0f);
        }
        // The first stretch holding the value wins: a value on the border
        // of two stretches is counted once.
        for (const MacroPart& part : axis.parts) {
            if (value < part.lowest || value > part.highest) {
                continue;
            }
            const f32 span = part.highest - part.lowest;
            const f32 t = span > 0.0f ? (value - part.lowest) / span : 0.0f;
            add(part.low, 1.0f - t);
            add(part.high, t);
            break;
        }
    }
    f32 total = 0.0f;
    for (const str& name : base.blendComponents) {
        const f32* given = find(shape.blend, name);
        total += given ? std::max(*given, 0.0f) : 0.0f;
    }
    for (const str& name : base.blendComponents) {
        const f32* given = find(shape.blend, name);
        const f32 share =
            total > 0.0f
                ? (given ? std::max(*given, 0.0f) : 0.0f) / total
                : 1.0f / static_cast<f32>(base.blendComponents.size());
        add(name, share);
    }
    return components;
}

vector<f32> targetWeights(const CharacterBase& base, const MorphPack& pack,
                          const CharacterShape& shape) {
    const vector<std::pair<str, f32>> components =
        macroComponents(base, shape);
    std::unordered_map<std::string_view, f32> details;
    for (const auto& [name, weight] : shape.details) {
        details[name] = weight;
    }
    vector<f32> weights(pack.targets.size(), 0.0f);
    for (size_t i = 0; i < pack.targets.size(); ++i) {
        const MorphTarget& target = pack.targets[i];
        if (target.components.empty()) {
            const auto it = details.find(target.name);
            weights[i] = it != details.end() ? it->second : 0.0f;
            continue;
        }
        f32 weight = 1.0f;
        for (const str& component : target.components) {
            const f32* value = find(components, component);
            weight *= value ? *value : 0.0f;
        }
        weights[i] = weight;
    }
    return weights;
}

void applyTarget(const MorphTarget& target, f32 weight,
                 std::span<Vec3> positions) {
    const f32 step = target.scale * weight;
    if (step == 0.0f) {
        return;
    }
    if (target.indices.empty()) {
        const size_t count =
            std::min(positions.size(), target.deltas.size() / 3);
        for (size_t v = 0; v < count; ++v) {
            positions[v] += Vec3 { static_cast<f32>(target.deltas[v * 3]),
                                   static_cast<f32>(target.deltas[v * 3 + 1]),
                                   static_cast<f32>(target.deltas[v * 3 + 2]) } *
                            step;
        }
        return;
    }
    for (size_t i = 0; i < target.indices.size(); ++i) {
        const size_t v = target.indices[i];
        if (v >= positions.size()) {
            continue;
        }
        positions[v] += Vec3 { static_cast<f32>(target.deltas[i * 3]),
                               static_cast<f32>(target.deltas[i * 3 + 1]),
                               static_cast<f32>(target.deltas[i * 3 + 2]) } *
                        step;
    }
}

namespace {

// A part's vertex moves with the base vertices it is bound to: their
// influences, weighted by the binding, cut to the four heaviest.
SkinInfluences blendSkin(const CharacterBase& base,
                         const FittedVertex& vertex) {
    array<f32, 256> perBone {};
    for (size_t i = 0; i < 3; ++i) {
        if (vertex.base[i] >= base.skin.size()) {
            continue;
        }
        const SkinInfluences& skin = base.skin[vertex.base[i]];
        for (size_t k = 0; k < 4; ++k) {
            perBone[skin.bones[k]] += skin.weights[k] * vertex.weights[i];
        }
    }
    SkinInfluences out;
    f32 total = 0.0f;
    for (size_t slot = 0; slot < 4; ++slot) {
        size_t best = 0;
        for (size_t bone = 1; bone < perBone.size(); ++bone) {
            if (perBone[bone] > perBone[best]) {
                best = bone;
            }
        }
        out.bones[slot] = static_cast<u8>(best);
        out.weights[slot] = std::max(perBone[best], 0.0f);
        total += out.weights[slot];
        perBone[best] = -1.0f; // taken
    }
    if (total > 0.0f) {
        for (f32& weight : out.weights) {
            weight /= total;
        }
    } else {
        out.weights = { 1.0f, 0.0f, 0.0f, 0.0f };
    }
    return out;
}

void appendPart(const CharacterBase& base, const BakedPart& baked,
                BakedCharacter& out) {
    const FittedPart& part = *baked.part;
    vector<Vec3> positions;
    fitPart(part, out.positions, positions);

    vector<Vec3> normals(positions.size(), Vec3 { 0.0f });
    for (size_t i = 0; i + 2 < part.indices.size(); i += 3) {
        const u32 a = part.renderVertex[part.indices[i]];
        const u32 b = part.renderVertex[part.indices[i + 1]];
        const u32 c = part.renderVertex[part.indices[i + 2]];
        const Vec3 face = glm::cross(positions[b] - positions[a],
                                     positions[c] - positions[a]);
        normals[a] += face;
        normals[b] += face;
        normals[c] += face;
    }
    vector<SkinInfluences> skin(positions.size());
    for (size_t v = 0; v < positions.size(); ++v) {
        const f32 length = glm::length(normals[v]);
        normals[v] =
            length > 0.0f ? normals[v] / length : Vec3 { 0.0f, 1.0f, 0.0f };
        skin[v] = blendSkin(base, part.vertices[v]);
    }

    const u32 firstVertex = static_cast<u32>(out.mesh.vertices.size());
    Section section;
    section.name = baked.section;
    section.firstIndex = static_cast<u32>(out.mesh.indices.size());
    section.indexCount = static_cast<u32>(part.indices.size());
    for (size_t r = 0; r < part.renderVertex.size(); ++r) {
        const u32 v = part.renderVertex[r];
        render::SkinnedVertex vertex;
        vertex.position = positions[v];
        vertex.normal = normals[v];
        vertex.uv = part.renderUv[r];
        vertex.color = Vec3 { 1.0f };
        for (int i = 0; i < 4; ++i) {
            vertex.joints[i] =
                static_cast<f32>(skin[v].bones[static_cast<size_t>(i)]);
            vertex.weights[i] = skin[v].weights[static_cast<size_t>(i)];
        }
        out.mesh.vertices.push_back(vertex);
    }
    for (const u32 index : part.indices) {
        out.mesh.indices.push_back(firstVertex + index);
    }
    out.sections.push_back(std::move(section));
}

} // namespace

BakedCharacter bakeCharacter(const CharacterBase& base,
                             std::span<const MorphPack* const> packs,
                             const CharacterShape& shape,
                             std::span<const BakedPart> parts) {
    BakedCharacter baked;
    baked.positions = base.positions;
    for (const MorphPack* pack : packs) {
        if (pack->vertexCount != base.positions.size()) {
            LOG_ERROR("bakeCharacter: a morph pack made for {} vertices is "
                      "skipped, the base has {}",
                      pack->vertexCount, base.positions.size());
            continue;
        }
        const vector<f32> weights = targetWeights(base, *pack, shape);
        for (size_t i = 0; i < pack->targets.size(); ++i) {
            applyTarget(pack->targets[i], weights[i], baked.positions);
        }
    }

    // Ground the character: the root bone's head is the point between the
    // feet, on the floor.
    if (!base.bones.empty()) {
        const Vec3 ground = anchorPosition(base.bones[0].head, baked.positions);
        for (Vec3& position : baked.positions) {
            position -= ground;
        }
    }

    vector<Vec3> heads(base.bones.size());
    baked.skeleton.joints.resize(base.bones.size());
    for (size_t i = 0; i < base.bones.size(); ++i) {
        const BaseBone& bone = base.bones[i];
        heads[i] = anchorPosition(bone.head, baked.positions);
        anim::Joint& joint = baked.skeleton.joints[i];
        joint.name = bone.name;
        joint.parent = bone.parent;
        joint.bindPosition =
            bone.parent >= 0 ? heads[i] - heads[static_cast<size_t>(bone.parent)]
                             : heads[i];
        joint.inverseBind = glm::translate(Mat4 { 1.0f }, -heads[i]);
    }

    const vector<Vec3> normals = baseNormals(base, baked.positions);
    const vector<f32> curvature =
        baseCurvature(base, baked.positions, normals);
    baked.mesh.vertices.resize(base.renderBase.size());
    for (size_t r = 0; r < base.renderBase.size(); ++r) {
        const u32 v = base.renderBase[r];
        render::SkinnedVertex& vertex = baked.mesh.vertices[r];
        vertex.position = baked.positions[v];
        vertex.normal = normals[v];
        vertex.uv = base.renderUv[r];
        // The skin shading reads the curvature here (skinned.frag).
        vertex.color = Vec3 { curvature[v], 1.0f, 1.0f };
        const SkinInfluences& skin = base.skin[v];
        for (int i = 0; i < 4; ++i) {
            vertex.joints[i] = static_cast<f32>(skin.bones[static_cast<size_t>(i)]);
            vertex.weights[i] = skin.weights[static_cast<size_t>(i)];
        }
    }
    // Eyes: front projection over each eyeball. The back half lands on the
    // rim of the texture, which is the white of the eye.
    vector<u8> eyeOf(base.positions.size(), 0);
    Vec3 centre[2] { Vec3 { 0.0f }, Vec3 { 0.0f } };
    f32 radius[2] { 0.0f, 0.0f };
    const char* eyeGroups[2] { "helper-l-eye", "helper-r-eye" };
    for (int eye = 0; eye < 2; ++eye) {
        u32 count = 0;
        for (const VertexGroup& group : base.groups) {
            if (group.name != eyeGroups[eye]) {
                continue;
            }
            for (const auto& [first, last] : group.ranges) {
                for (u32 v = first; v <= last; ++v) {
                    eyeOf[v] = static_cast<u8>(eye + 1);
                    centre[eye] += baked.positions[v];
                    ++count;
                }
            }
        }
        if (count == 0) {
            continue;
        }
        centre[eye] /= static_cast<f32>(count);
        for (size_t v = 0; v < eyeOf.size(); ++v) {
            if (eyeOf[v] == eye + 1) {
                radius[eye] = std::max(
                    radius[eye], glm::length(baked.positions[v] - centre[eye]));
            }
        }
    }
    for (size_t r = 0; r < base.renderBase.size(); ++r) {
        const u32 v = base.renderBase[r];
        if (eyeOf[v] == 0 || radius[eyeOf[v] - 1] <= 0.0f) {
            continue;
        }
        const int eye = eyeOf[v] - 1;
        const Vec3 offset = (baked.positions[v] - centre[eye]) / radius[eye];
        Vec2 flat { offset.x, -offset.y }; // texture v runs downward
        if (offset.z < 0.0f) {
            // Behind the equator: out to the rim, in the same direction.
            const f32 length = glm::length(flat);
            flat = length > 1.0e-5f ? flat / length : Vec2 { 1.0f, 0.0f };
        }
        baked.mesh.vertices[r].uv = Vec2 { 0.5f } + flat * 0.5f;
    }
    baked.mesh.indices = base.indices;
    baked.sections = base.sections;
    for (const BakedPart& part : parts) {
        if (part.part) {
            appendPart(base, part, baked);
        }
    }
    return baked;
}

} // namespace character
