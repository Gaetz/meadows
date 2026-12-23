#include "game/WeaponMeshes.hpp"

#include <algorithm>
#include <cmath>

#include "data/forms/CoreForms.hpp" // WeaponForm
#include "engine/building/Furniture.hpp"

namespace game {

namespace {

// One axis-aligned box with per-face normals and a flat color.
void addBox(render::MeshData& mesh, const Vec3& center, const Vec3& half,
            const Vec3& color) {
    static constexpr Vec3 kNormals[6] = {
        { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 },
        { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 },
    };
    for (const Vec3& n : kNormals) {
        // Build a tangent basis for the face.
        const Vec3 u = glm::abs(n.y) > 0.5f ? Vec3 { 1, 0, 0 }
                                            : Vec3 { 0, 1, 0 };
        const Vec3 t = glm::normalize(glm::cross(u, n));
        const Vec3 b = glm::cross(n, t);
        const Vec3 fc = center + n * half; // face center
        const Vec3 th = t * glm::dot(glm::abs(t), half);
        const Vec3 bh = b * glm::dot(glm::abs(b), half);
        const u32 base = static_cast<u32>(mesh.vertices.size());
        mesh.vertices.push_back({ fc - th - bh, n, { 0, 0 }, color });
        mesh.vertices.push_back({ fc + th - bh, n, { 1, 0 }, color });
        mesh.vertices.push_back({ fc + th + bh, n, { 1, 1 }, color });
        mesh.vertices.push_back({ fc - th + bh, n, { 0, 1 }, color });
        mesh.indices.insert(mesh.indices.end(),
                            { base, base + 1, base + 2,
                              base, base + 2, base + 3 });
    }
}

// The tapering tip: a pyramid from the blade's end rectangle to a point.
void addTip(render::MeshData& mesh, f32 baseY, f32 tipY, f32 halfX,
            f32 halfZ, const Vec3& color) {
    const Vec3 apex { 0.0f, tipY, 0.0f };
    const Vec3 corners[4] = {
        { -halfX, baseY, -halfZ },
        { halfX, baseY, -halfZ },
        { halfX, baseY, halfZ },
        { -halfX, baseY, halfZ },
    };
    for (u32 i = 0; i < 4; ++i) {
        const Vec3& a = corners[i];
        const Vec3& b = corners[(i + 1) % 4];
        const Vec3 n =
            glm::normalize(glm::cross(b - a, apex - a));
        const u32 base = static_cast<u32>(mesh.vertices.size());
        mesh.vertices.push_back({ a, n, { 0, 0 }, color });
        mesh.vertices.push_back({ b, n, { 1, 0 }, color });
        mesh.vertices.push_back({ apex, n, { 0.5f, 1 }, color });
        mesh.indices.insert(mesh.indices.end(),
                            { base, base + 1, base + 2 });
    }
}

// What one side of a lofted section is made of. A mesh drawn as metal reads
// its uv as metalness and roughness (MaterialForm.metal).
struct Finish {
    Vec3 color { 1.0f };
    f32 metalness { 0.0f };
    f32 roughness { 1.0f };
};

// One cross-section of a loft: where it stands, its two axes, its outline.
// Outlines run from `u` toward `v`, with u x v against the loft's direction,
// so every side faces out.
struct Station {
    Vec3 center;
    Vec3 u;
    Vec3 v;
    vector<Vec2> outline;
    f32 shade { 1.0f }; // multiplies the finish's colour
};

// A skin over the stations, hard-edged between the sides of the outline and
// smooth along the loft: the way ground steel and carved wood catch light.
// `finish(side)` picks each side's. Ends close by shrinking to a point.
template <typename FinishFn>
void addLoft(render::MeshData& mesh, const vector<Station>& stations,
             FinishFn&& finish) {
    const size_t sides = stations.front().outline.size();
    const size_t count = stations.size();
    const auto at = [&](size_t station, size_t corner) {
        const Station& s = stations[station];
        const Vec2& p = s.outline[corner % sides];
        return s.center + s.u * p.x + s.v * p.y;
    };
    for (size_t side = 0; side < sides; ++side) {
        const Finish look = finish(side);
        const u32 base = static_cast<u32>(mesh.vertices.size());
        Vec3 last { 0.0f, 1.0f, 0.0f };
        vector<Vec3> normals(count);
        vector<bool> flat(count, false); // shrunk to a point: no normal
        for (size_t i = 0; i < count; ++i) {
            const size_t before = i > 0 ? i - 1 : i;
            const size_t after = std::min(i + 1, count - 1);
            const Vec3 along = (at(after, side) + at(after, side + 1)) -
                               (at(before, side) + at(before, side + 1));
            Vec3 across = at(i, side + 1) - at(i, side);
            if (glm::length(across) < 1.0e-6f) {
                const size_t wide = i > 0 ? before : after;
                across = at(wide, side + 1) - at(wide, side);
            }
            const Vec3 normal = glm::cross(along, across);
            const f32 length = glm::length(normal);
            flat[i] = length < 1.0e-12f;
            normals[i] = flat[i] ? last : normal / length;
            last = normals[i];
        }
        for (size_t i = count; i-- > 1;) {
            if (flat[i - 1]) {
                normals[i - 1] = normals[i];
            }
        }
        for (size_t i = 0; i < count; ++i) {
            for (size_t corner = side; corner < side + 2; ++corner) {
                mesh.vertices.push_back(
                    { at(i, corner), normals[i],
                      { look.metalness, look.roughness },
                      look.color * stations[i].shade });
            }
        }
        for (u32 i = 0; i + 1 < count; ++i) {
            const u32 a = base + i * 2;
            mesh.indices.insert(mesh.indices.end(),
                                { a, a + 2, a + 3, a, a + 3, a + 1 });
        }
    }
}

// An outline of `sides` corners on an ellipse, flats facing the axes.
vector<Vec2> ovalOutline(u32 sides, f32 halfU, f32 halfV) {
    vector<Vec2> outline(sides);
    for (u32 i = 0; i < sides; ++i) {
        const f32 angle = (static_cast<f32>(i) + 0.5f) * 6.2831853f /
                          static_cast<f32>(sides);
        outline[i] = { std::cos(angle) * halfU, std::sin(angle) * halfV };
    }
    return outline;
}

constexpr Vec3 kX { 1.0f, 0.0f, 0.0f };
constexpr Vec3 kY { 0.0f, 1.0f, 0.0f };
constexpr Vec3 kZ { 0.0f, 0.0f, 1.0f };

} // namespace

render::MeshData makeSwordMesh(f32 bladeLength) {
    const f32 length = glm::max(bladeLength, 0.4f);
    // Reflectances, not paints: the steel shows what stands around it.
    const Finish kEdge { { 0.84f, 0.85f, 0.87f }, 1.0f, 0.14f };
    const Finish kFace { { 0.50f, 0.52f, 0.55f }, 1.0f, 0.30f };
    const Finish kFuller { { 0.27f, 0.28f, 0.31f }, 1.0f, 0.44f };
    const Finish kBlackIron { { 0.20f, 0.19f, 0.19f }, 0.9f, 0.40f };
    const Finish kLeather { { 0.085f, 0.045f, 0.03f }, 0.0f, 1.0f };

    render::MeshData mesh;

    // --- The blade: two ground edges, flats, a fuller, a long point. It
    // starts inside the guard and narrows all the way.
    const f32 root = 0.02f;
    const f32 pointLength = glm::min(0.24f, length * 0.25f);
    const f32 pointStart = length - pointLength;
    const f32 fullerEnd = root + (pointStart - root) * 0.72f;
    vector<f32> heights;
    for (const f32 share : { 0.0f, 0.12f, 0.24f, 0.36f, 0.48f, 0.60f, 0.72f,
                             0.80f, 0.90f }) {
        heights.push_back(root + (pointStart - root) * share);
    }
    for (const f32 share : { 0.0f, 0.2f, 0.4f, 0.58f, 0.74f, 0.87f, 0.95f,
                             1.0f }) {
        heights.push_back(pointStart + pointLength * share);
    }
    vector<Station> blade;
    for (size_t i = 0; i < heights.size(); ++i) {
        const f32 y = heights[i];
        const f32 down = (y - root) / (pointStart - root);
        const f32 point =
            glm::clamp((y - pointStart) / pointLength, 0.0f, 1.0f);
        const f32 taper = 1.0f - std::pow(point, 1.7f);
        const f32 wide = glm::mix(0.0285f, 0.0195f, glm::min(down, 1.0f)) *
                         taper;
        const f32 thick = glm::mix(0.0046f, 0.0032f, glm::min(down, 1.0f)) *
                          (1.0f - point * point);
        // The bevel keeps its width down the blade and takes the point over.
        const f32 bevel = glm::min(0.0075f, wide * 0.55f);
        const f32 groove = glm::min(0.0075f, (wide - bevel) * 0.8f);
        // Hollow along the fuller, a ridge past it.
        const f32 hollow =
            1.0f - glm::smoothstep(fullerEnd - 0.05f, fullerEnd + 0.03f, y);
        const f32 middle = thick * glm::mix(1.22f, 0.45f, hollow);
        const f32 b = wide - bevel;
        const f32 shoulder = thick * 0.82f;
        blade.push_back({ kY * y, kX, kZ,
                          { { wide, 0.0f }, { b, shoulder }, { groove, thick },
                            { 0.0f, middle }, { -groove, thick },
                            { -b, shoulder }, { -wide, 0.0f },
                            { -b, -shoulder }, { -groove, -thick },
                            { 0.0f, -middle }, { groove, -thick },
                            { b, -shoulder } },
                          // Uneven as hand-ground steel is.
                          1.0f + 0.06f * std::sin(static_cast<f32>(i) * 2.4f) });
    }
    addLoft(mesh, blade, [&](size_t side) {
        const size_t half = side % 6;
        return half == 0 || half == 5   ? kEdge
               : half == 1 || half == 4 ? kFace
                                        : kFuller;
    });

    // --- The guard: one bar bowed toward the point, its ends drawn out
    // into spikes, a block of iron where the blade goes through.
    vector<Station> guard;
    for (const f32 x : { -0.135f, -0.118f, -0.100f, -0.06f, -0.025f, 0.025f,
                         0.06f, 0.100f, 0.118f, 0.135f }) {
        const f32 out = std::abs(x) / 0.135f;
        const f32 swell = out > 0.99f    ? 0.0f
                          : out > 0.80f  ? 1.15f - (out - 0.80f) * 3.0f
                                         : 1.0f - out * 0.35f;
        guard.push_back({ Vec3 { x, 0.012f + 0.045f * out * out, 0.0f }, kZ, kY,
                          ovalOutline(6, 0.0105f * swell, 0.0095f * swell) });
    }
    addLoft(mesh, guard, [&](size_t) { return kBlackIron; });
    vector<Station> block;
    const Vec3 blockShape[] = { { -0.006f, 0.0f, 0.0f },
                                { -0.005f, 0.018f, 0.013f },
                                { 0.012f, 0.028f, 0.0155f },
                                { 0.030f, 0.024f, 0.012f },
                                { 0.052f, 0.007f, 0.0062f },
                                { 0.056f, 0.0f, 0.0f } };
    for (const Vec3& s : blockShape) {
        block.push_back({ kY * s.x, kX, kZ, ovalOutline(8, s.y, s.z) });
    }
    addLoft(mesh, block, [&](size_t) { return kBlackIron; });

    // --- The grip, below the origin: leather wound over the wood, a raised
    // cord every turn, thicker in the middle where the palm fills.
    const f32 gripEnd = -0.172f;
    vector<Station> grip;
    constexpr u32 kTurns = 14;
    for (u32 i = 0; i <= kTurns * 2; ++i) {
        const f32 t = static_cast<f32>(i) / static_cast<f32>(kTurns * 2);
        const bool cord = i % 2 == 1;
        const f32 swell = 1.0f + 0.12f * std::sin(t * 3.1415927f) +
                          (cord ? 0.09f : 0.0f);
        grip.push_back({ kY * (gripEnd * t), -kX, kZ,
                         ovalOutline(8, 0.0145f * swell, 0.0115f * swell),
                         cord ? 1.5f : 0.75f });
    }
    addLoft(mesh, grip, [&](size_t) { return kLeather; });

    // --- The pommel: faceted iron, drawn to a blunt spike.
    vector<Station> pommel;
    const Vec3 pommelShape[] = { { 0.004f, 0.0f, 0.0f },
                                 { 0.003f, 0.013f, 0.012f },
                                 { -0.010f, 0.021f, 0.016f },
                                 { -0.026f, 0.023f, 0.0175f },
                                 { -0.040f, 0.014f, 0.012f },
                                 { -0.052f, 0.006f, 0.006f },
                                 { -0.058f, 0.0f, 0.0f } };
    for (const Vec3& s : pommelShape) {
        pommel.push_back({ kY * (gripEnd + s.x), -kX, kZ,
                           ovalOutline(8, s.y, s.z) });
    }
    addLoft(mesh, pommel, [&](size_t) { return kBlackIron; });

    // Built with its edges along x, held with them along z: that axis is
    // the fist's knuckles (kSwordGrip), the side a cut leads with.
    for (render::MeshVertex& vertex : mesh.vertices) {
        const Vec3 p = vertex.position;
        const Vec3 n = vertex.normal;
        vertex.position = { -p.z, p.y, p.x };
        vertex.normal = { -n.z, n.y, n.x };
    }
    return mesh;
}

const core::Guid& swordMeshGuid() {
    static const core::Guid guid =
        *core::Guid::fromString("a2b1ade0-0000-4000-8000-00000000501d");
    return guid;
}

const core::Guid& weaponSteelGuid() {
    static const core::Guid guid =
        *core::Guid::fromString("a2b1ade0-0000-4000-8000-000000005030");
    return guid;
}

WeaponVisual weaponVisual(const data::WeaponForm& weapon) {
    if (weapon.model.isValid()) {
        return { weapon.model, weapon.material };
    }
    return { swordMeshGuid(),
             weapon.material.isValid() ? weapon.material : weaponSteelGuid() };
}

render::MeshData makeClubMesh(f32 length) {
    const f32 total = glm::max(length, 0.4f);
    const Vec3 kWood { 0.36f, 0.24f, 0.13f };
    const Vec3 kIron { 0.42f, 0.43f, 0.46f };

    render::MeshData mesh;
    // Wooden shaft: from below the fist up into the head.
    const f32 headLen = total * 0.32f;
    const f32 shaftTop = total - headLen * 0.6f; // buried in the head
    addBox(mesh, { 0.0f, (shaftTop - 0.14f) * 0.5f, 0.0f },
           { 0.026f, (shaftTop + 0.14f) * 0.5f, 0.026f }, kWood);
    // The metal head: a fatter block at the tip, with a small collar
    // where it meets the wood.
    addBox(mesh, { 0.0f, total - headLen * 0.5f, 0.0f },
           { 0.062f, headLen * 0.5f, 0.062f }, kIron);
    addBox(mesh, { 0.0f, total - headLen - 0.012f, 0.0f },
           { 0.042f, 0.014f, 0.042f }, kIron);
    return mesh;
}

const core::Guid& clubMeshGuid() {
    static const core::Guid guid =
        *core::Guid::fromString("a2b1ade0-0000-4000-8000-00000000501e");
    return guid;
}

render::MeshData makeBowMesh(f32 length) {
    const f32 half = glm::max(length, 0.6f) * 0.5f;
    const Vec3 kWood { 0.32f, 0.21f, 0.11f };
    const Vec3 kString { 0.85f, 0.83f, 0.78f };
    const Vec3 kLeather { 0.34f, 0.22f, 0.12f };

    render::MeshData mesh;
    // Grip block at the origin.
    addBox(mesh, { 0.0f, 0.0f, 0.0f }, { 0.02f, 0.09f, 0.03f }, kLeather);
    // Each limb: segments sweeping up/down with a forward (+Z) belly —
    // a shallow arc of boxes reads as a curve at this poly budget.
    constexpr u32 kSegments = 5;
    for (u32 side = 0; side < 2; ++side) {
        const f32 sign = side == 0 ? 1.0f : -1.0f;
        for (u32 i = 0; i < kSegments; ++i) {
            const f32 t0 = static_cast<f32>(i) / kSegments;
            const f32 t1 = static_cast<f32>(i + 1) / kSegments;
            const f32 midT = (t0 + t1) * 0.5f;
            const f32 y = sign * (0.09f + midT * (half - 0.09f));
            // The belly: strongest mid-limb, back to 0 at the tip.
            const f32 z = 0.10f * std::sin(midT * 3.14159f * 0.85f);
            const f32 thick = glm::mix(0.016f, 0.008f, midT);
            addBox(mesh, { 0.0f, y, z },
                   { thick, (t1 - t0) * (half - 0.09f) * 0.55f,
                     thick * 1.4f },
                   kWood);
        }
    }
    // The string: one thin box tip to tip (behind the grip, z = 0).
    addBox(mesh, { 0.0f, 0.0f, -0.015f }, { 0.004f, half, 0.004f },
           kString);
    return mesh;
}

const core::Guid& bowMeshGuid() {
    static const core::Guid guid =
        *core::Guid::fromString("a2b1ade0-0000-4000-8000-00000000501f");
    return guid;
}

render::MeshData makeArrowMesh(f32 length) {
    const f32 total = glm::max(length, 0.3f);
    const Vec3 kShaft { 0.45f, 0.33f, 0.18f };
    const Vec3 kSteel { 0.62f, 0.64f, 0.68f };
    const Vec3 kFeather { 0.82f, 0.80f, 0.72f };

    render::MeshData mesh;
    const f32 tipLen = 0.06f;
    // Shaft from the nock to the head.
    addBox(mesh, { 0.0f, (total - tipLen) * 0.5f, 0.0f },
           { 0.008f, (total - tipLen) * 0.5f, 0.008f }, kShaft);
    // The head: a small pyramid.
    addTip(mesh, total - tipLen, total, 0.018f, 0.018f, kSteel);
    // Fletching: two crossed vanes near the nock.
    addBox(mesh, { 0.0f, 0.06f, 0.0f }, { 0.030f, 0.045f, 0.003f },
           kFeather);
    addBox(mesh, { 0.0f, 0.06f, 0.0f }, { 0.003f, 0.045f, 0.030f },
           kFeather);
    return mesh;
}

const core::Guid& arrowMeshGuid() {
    static const core::Guid guid =
        *core::Guid::fromString("a2b1ade0-0000-4000-8000-000000005020");
    return guid;
}

render::MeshData makeHorseMesh(f32 shoulderHeight) {
    // Canonical pony: withers (body top) at 1.2 m; everything scales
    // uniformly from there. Feet at y = 0, nose toward +Z.
    const f32 s = glm::max(shoulderHeight, 0.5f) / 1.2f;
    const Vec3 kCoat { 0.45f, 0.30f, 0.18f };    // bay coat
    const Vec3 kDark { 0.20f, 0.13f, 0.09f };    // mane / tail / legs
    const Vec3 kLeather { 0.30f, 0.18f, 0.10f }; // saddle
    const Vec3 kBlanket { 0.55f, 0.20f, 0.16f }; // saddle blanket

    render::MeshData mesh;
    const auto box = [&](const Vec3& center, const Vec3& half,
                         const Vec3& color) {
        addBox(mesh, center * s, half * s, color);
    };
    // Barrel body, top at 1.2 (the withers).
    box({ 0.0f, 0.95f, 0.0f }, { 0.22f, 0.25f, 0.55f }, kCoat);
    // Four legs, ground to belly.
    for (const f32 x : { -0.14f, 0.14f }) {
        for (const f32 z : { -0.38f, 0.38f }) {
            box({ x, 0.36f, z }, { 0.065f, 0.36f, 0.065f }, kDark);
        }
    }
    // Neck rising from the chest, then the head with a muzzle bias
    // forward — enough silhouette to read "pony" at a glance.
    box({ 0.0f, 1.34f, 0.58f }, { 0.10f, 0.26f, 0.13f }, kCoat);
    box({ 0.0f, 1.60f, 0.82f }, { 0.085f, 0.12f, 0.22f }, kCoat);
    // Mane ridge along the neck's back edge + two ear nubs.
    box({ 0.0f, 1.46f, 0.44f }, { 0.03f, 0.20f, 0.06f }, kDark);
    for (const f32 x : { -0.05f, 0.05f }) {
        box({ x, 1.76f, 0.72f }, { 0.02f, 0.06f, 0.03f }, kDark);
    }
    // Tail.
    box({ 0.0f, 0.82f, -0.62f }, { 0.05f, 0.24f, 0.06f }, kDark);
    // Saddle over a blanket, mid-back — where the rider sits.
    box({ 0.0f, 1.22f, -0.05f }, { 0.24f, 0.02f, 0.22f }, kBlanket);
    box({ 0.0f, 1.27f, -0.05f }, { 0.16f, 0.05f, 0.17f }, kLeather);
    return mesh;
}

const core::Guid& horseMeshGuid() {
    static const core::Guid guid =
        *core::Guid::fromString("a2b1ade0-0000-4000-8000-000000005021");
    return guid;
}

vector<core::Guid> runtimeMeshGuids() {
    vector<core::Guid> guids { swordMeshGuid(), clubMeshGuid(), bowMeshGuid(),
                               arrowMeshGuid(), horseMeshGuid() };
    // The house furniture (building-kit.toml names these as models).
    for (u32 k = 0; k < static_cast<u32>(building::FurnitureKind::Count); ++k) {
        guids.push_back(building::furnitureMeshGuid(
            static_cast<building::FurnitureKind>(k)));
    }
    return guids;
}

} // namespace game
