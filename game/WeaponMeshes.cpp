#include "game/WeaponMeshes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "data/forms/CoreForms.hpp" // WeaponForm
#include "engine/building/Furniture.hpp"
#include "engine/core/Hash.hpp"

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
    vector<Vec3> tones {}; // one more factor per corner; empty = none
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
                const vector<Vec3>& tones = stations[i].tones;
                mesh.vertices.push_back(
                    { at(i, corner), normals[i],
                      { look.metalness, look.roughness },
                      look.color * stations[i].shade *
                          (tones.empty() ? Vec3 { 1.0f }
                                         : tones[corner % sides]) });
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

namespace {

// The bow's stave, in the plane of the shot: y up the limbs, z ahead. One
// limb is a path of fixed length from the riser to its tip, turning toward
// the archer as it is bent; the tip itself curls back ahead. The other limb
// is its mirror.
constexpr f32 kRiserHalf = 0.075f;
constexpr u32 kLimbSteps = 44;

struct LimbPoint {
    Vec2 at { 0.0f };   // y, z
    f32 lean { 0.0f };  // of the path, toward the archer, radians
    f32 along { 0.0f }; // 0 at the riser, 1 at the tip
};

vector<LimbPoint> limbPath(f32 halfLength, f32 bend) {
    const f32 step =
        (halfLength - kRiserHalf) / static_cast<f32>(kLimbSteps);
    vector<LimbPoint> path;
    Vec2 at { kRiserHalf, 0.0f };
    for (u32 i = 0; i <= kLimbSteps; ++i) {
        const f32 s = static_cast<f32>(i) / static_cast<f32>(kLimbSteps);
        // The limb works most where it is thin; the tip is stiff.
        const f32 lean = bend * (1.0f - std::pow(1.0f - s, 1.7f)) - 0.07f -
                         0.62f * glm::smoothstep(0.76f, 1.0f, s);
        path.push_back({ at, lean, s });
        at += Vec2 { std::cos(lean), -std::sin(lean) } * step;
    }
    return path;
}

// Where the string is tied: a little before the end of the limb.
Vec2 stringTie(const vector<LimbPoint>& path) {
    return path[path.size() - 2].at;
}

// The bend at which `reached(bend)` is `wanted`, which only grows with it.
template <typename Reached>
f32 solveBend(f32 wanted, Reached&& reached) {
    f32 low = 0.0f;
    f32 high = 2.6f;
    for (u32 i = 0; i < 40; ++i) {
        const f32 middle = 0.5f * (low + high);
        (reached(middle) < wanted ? low : high) = middle;
    }
    return 0.5f * (low + high);
}

// The bow at a pull of the string: the bend of its limbs, and the string's
// nocking point. The string keeps its length, so the limbs come to it.
struct BowShape {
    vector<LimbPoint> limb;
    Vec2 nock { 0.0f }; // y, z
};

BowShape bowShape(f32 length, f32 pull) {
    const f32 half = glm::max(length, 0.6f) * 0.5f;
    const f32 braced = solveBend(kBowBrace, [&](f32 bend) {
        return -stringTie(limbPath(half, bend)).y;
    });
    const Vec2 rest = stringTie(limbPath(half, braced));
    const f32 string = 2.0f * rest.x;
    const Vec2 nock { kArrowRest,
                      -glm::mix(kBowBrace, kBowDraw,
                                glm::clamp(pull, 0.0f, 1.0f)) };
    const f32 bend = solveBend(-string, [&](f32 tried) {
        const Vec2 tie = stringTie(limbPath(half, tried));
        return -(glm::length(tie - nock) +
                 glm::length(Vec2 { -tie.x, tie.y } - nock));
    });
    return { limbPath(half, pull > 0.0f ? bend : braced), nock };
}

// A round thing between two points: a cord, a shaft.
void addRod(render::MeshData& mesh, const Vec3& from, const Vec3& to,
            f32 radiusFrom, f32 radiusTo, u32 sides, const Finish& finish) {
    const Vec3 along = glm::normalize(to - from);
    const Vec3 u = glm::normalize(glm::cross(
        along, std::abs(along.x) < 0.9f ? kX : kY));
    const Vec3 v = glm::cross(u, along); // u x v runs against the loft
    addLoft(mesh,
            { { from, u, v, ovalOutline(sides, radiusFrom, radiusFrom) },
              { to, u, v, ovalOutline(sides, radiusTo, radiusTo) } },
            [&](size_t) { return finish; });
}

} // namespace

f32 bowStringLength(f32 length, f32 pull) {
    const BowShape shape = bowShape(length, pull);
    const Vec2 tie = stringTie(shape.limb);
    return glm::length(tie - shape.nock) +
           glm::length(Vec2 { -tie.x, tie.y } - shape.nock);
}

render::MeshData makeBowMesh(f32 length, f32 pull) {
    // Yew: pale sapwood on the back, which stretches, dark heartwood on the
    // belly, which is pressed. Oiled, so it has a little shine.
    const Vec3 kSapwood { 0.47f, 0.33f, 0.17f };
    const Vec3 kHeartwood { 0.180f, 0.088f, 0.040f };
    const Finish kHorn { { 0.055f, 0.045f, 0.038f }, 0.30f, 0.28f };
    const Finish kLeather { { 0.075f, 0.038f, 0.024f }, 0.0f, 1.0f };
    const Finish kThread { { 0.105f, 0.030f, 0.022f }, 0.0f, 1.0f };
    const Finish kLinen { { 0.58f, 0.50f, 0.36f }, 0.0f, 1.0f };
    const Finish kServing { { 0.10f, 0.075f, 0.05f }, 0.0f, 1.0f };

    const BowShape shape = bowShape(length, pull);
    render::MeshData mesh;
    constexpr u32 kSides = 20;
    const Finish kWood { Vec3 { 1.0f }, 0.07f, 0.38f };
    // The colour of the stave at a place on it: the two woods meet along a
    // wavering line, and dark and light fibres run down its length, a little
    // aslant. `ahead` = which way the outline's second axis runs.
    const auto fibre = [](f32 around, f32 along, u32 salt) {
        const auto value = [salt](i32 x, i32 y) {
            const u32 h = core::hashU32(static_cast<u32>(x) * 0x9e3779b9u ^
                                        static_cast<u32>(y) * 0x85ebca6bu ^
                                        salt);
            return static_cast<f32>(h & 0xffffu) / 65535.0f;
        };
        const i32 x = static_cast<i32>(std::floor(around));
        const i32 y = static_cast<i32>(std::floor(along));
        const f32 tx = glm::smoothstep(0.0f, 1.0f, around - std::floor(around));
        const f32 ty = glm::smoothstep(0.0f, 1.0f, along - std::floor(along));
        return glm::mix(glm::mix(value(x, y), value(x + 1, y), tx),
                        glm::mix(value(x, y + 1), value(x + 1, y + 1), tx),
                        ty);
    };
    const auto wood = [&](u32 corner, f32 along, f32 ahead) {
        const f32 turn =
            (static_cast<f32>(corner) + 0.5f) / static_cast<f32>(kSides);
        const f32 line = (fibre(3.0f, along * 9.0f, 7u) - 0.5f) * 0.45f;
        const f32 back = glm::smoothstep(
            0.12f, 0.40f, std::sin(turn * 6.2831853f) * ahead + line);
        const f32 at = turn * 20.0f + along * 2.5f;
        const f32 fine = fibre(at, along * 5.0f, 11u);
        const f32 broad = fibre(at * 0.35f, along * 3.0f, 23u);
        const f32 tone = 0.55f + 0.60f * fine + 0.35f * broad;
        // The dark fibres are redder.
        return glm::mix(kHeartwood, kSapwood, back) * tone *
               glm::mix(Vec3 { 1.08f, 0.94f, 0.84f }, Vec3 { 1.0f }, fine);
    };
    for (const f32 sign : { 1.0f, -1.0f }) {
        vector<Station> stave;
        vector<Station> nock;
        const auto frameOf = [&](const LimbPoint& point) {
            const Vec3 along { 0.0f, sign * std::cos(point.lean),
                               -std::sin(point.lean) };
            return Station { { 0.0f, sign * point.at.x, point.at.y }, kX,
                             glm::cross(kX, along), {} };
        };
        const auto sizeAt = [](f32 s) {
            // Half width, half depth: broad and flat at the roots, a finger
            // thick at the tips.
            const f32 swell = glm::smoothstep(0.0f, 0.10f, s);
            return Vec2 { glm::mix(0.0135f, 0.0178f, swell) *
                              glm::mix(1.0f, 0.40f, std::pow(s, 1.35f)),
                          glm::mix(0.0150f, 0.0098f, swell) *
                              glm::mix(1.0f, 0.62f, s) };
        };
        for (const LimbPoint& point : shape.limb) {
            Station station = frameOf(point);
            const Vec2 size = sizeAt(point.along);
            station.outline = ovalOutline(kSides, size.x, size.y);
            for (u32 corner = 0; corner < kSides; ++corner) {
                station.tones.push_back(
                    wood(corner, point.along * sign + 2.0f, sign));
            }
            // Handled at the root, darker where it is worked at the tip.
            station.shade =
                (1.0f - 0.35f * glm::smoothstep(0.82f, 0.95f, point.along)) *
                glm::mix(0.72f, 1.0f, glm::smoothstep(0.0f, 0.16f, point.along));
            stave.push_back(std::move(station));
        }
        addLoft(mesh, stave, [&](size_t) { return kWood; });

        // Horn over the last of the limb, notched for the string.
        const size_t last = shape.limb.size() - 1;
        const f32 swells[] = { 1.30f, 1.55f, 1.05f, 1.45f, 0.0f };
        for (size_t k = 0; k < std::size(swells); ++k) {
            const f32 back = 2.4f - 0.75f * static_cast<f32>(k);
            LimbPoint point = shape.limb[last];
            const f32 step = glm::length(shape.limb[last].at -
                                         shape.limb[last - 1].at);
            const f32 lean = shape.limb[last - 1].lean;
            point.lean = lean;
            point.at -= Vec2 { std::cos(lean), -std::sin(lean) } *
                        (step * back);
            Station station = frameOf(point);
            const Vec2 size = sizeAt(1.0f) * swells[k];
            station.outline = ovalOutline(8, size.x, size.y);
            nock.push_back(std::move(station));
        }
        addLoft(mesh, nock, [&](size_t) { return kHorn; });

        // Bindings of waxed thread: over the root of the limb, and halfway.
        for (const u32 at : { 1u, 14u, 15u }) {
            vector<Station> ring;
            for (const f32 t : { 0.0f, 0.12f, 0.5f, 0.88f, 1.0f }) {
                const LimbPoint& a = shape.limb[at];
                const LimbPoint& b = shape.limb[at + 1];
                LimbPoint point { glm::mix(a.at, b.at, t * 0.75f),
                                  glm::mix(a.lean, b.lean, t), 0.0f };
                Station station = frameOf(point);
                const f32 proud = t == 0.0f || t == 1.0f ? 0.95f : 1.10f;
                const Vec2 size =
                    sizeAt(glm::mix(a.along, b.along, t * 0.75f)) * proud;
                station.outline = ovalOutline(kSides, size.x, size.y);
                ring.push_back(std::move(station));
            }
            addLoft(mesh, ring, [&](size_t) { return kThread; });
        }

        // The string to the nocking point, thicker where it is served.
        const Vec2 tie = stringTie(shape.limb);
        const Vec3 end { 0.0f, sign * tie.x, tie.y };
        const Vec3 hook { 0.0f, shape.nock.x, shape.nock.y };
        const Vec3 served = hook + glm::normalize(end - hook) * 0.07f;
        const auto rod = [&](const Vec3& a, const Vec3& b, f32 radius,
                             const Finish& finish) {
            addRod(mesh, a, b, radius, radius, 6, finish);
        };
        rod(end, served, 0.0014f, kLinen);
        rod(served, hook, 0.0021f, kServing);
    }

    // The riser and its grip: leather wound over the wood, a raised cord
    // every turn, a shelf for the arrow above the fist.
    vector<Station> riser;
    constexpr u32 kTurns = 11;
    for (u32 i = 0; i <= kTurns * 2; ++i) {
        const f32 t = static_cast<f32>(i) / static_cast<f32>(kTurns * 2);
        const bool cord = i % 2 == 1;
        const f32 swell = 1.0f + 0.10f * std::sin(t * 3.1415927f) +
                          (cord ? 0.07f : 0.0f);
        riser.push_back({ kY * glm::mix(-kRiserHalf - 0.004f,
                                        kRiserHalf - 0.022f, t),
                          kX, kZ,
                          ovalOutline(kSides, 0.0150f * swell,
                                      0.0185f * swell),
                          cord ? 1.5f : 0.8f });
    }
    addLoft(mesh, riser, [&](size_t) { return kLeather; });
    vector<Station> shelf;
    const Vec3 shelfShape[] = { { 0.0f, 0.0f, 0.0f },
                                { 0.001f, 0.0165f, 0.019f },
                                { 0.016f, 0.0158f, 0.0178f },
                                { 0.030f, 0.0145f, 0.0160f },
                                { 0.031f, 0.0f, 0.0f } };
    for (const Vec3& s : shelfShape) {
        shelf.push_back({ kY * (kRiserHalf - 0.026f + s.x), kX, kZ,
                          ovalOutline(kSides, s.y, s.z) });
    }
    addLoft(mesh, shelf, [&](size_t) { return kHorn; });
    return mesh;
}

const core::Guid& bowMeshGuid(u32 step) {
    static const vector<core::Guid> guids = [] {
        const core::Guid rest =
            *core::Guid::fromString("a2b1ade0-0000-4000-8000-00000000501f");
        vector<core::Guid> all { rest };
        for (u32 i = 1; i <= kBowSteps; ++i) {
            char text[40];
            std::snprintf(text, sizeof(text),
                          "a2b1ade0-0000-4000-8000-0000005b0%03x", i);
            all.push_back(*core::Guid::fromString(text));
        }
        return all;
    }();
    return guids[std::min<size_t>(step, guids.size() - 1)];
}

u32 bowStep(f32 pull) {
    return static_cast<u32>(std::lround(glm::clamp(pull, 0.0f, 1.0f) *
                                        static_cast<f32>(kBowSteps)));
}

render::MeshData makeArrowMesh(f32 length) {
    const f32 total = glm::max(length, 0.3f);
    const Finish kShaft { { 0.42f, 0.27f, 0.125f }, 0.05f, 0.45f };
    const Finish kSteel { { 0.50f, 0.51f, 0.53f }, 1.0f, 0.28f };
    const Finish kEdge { { 0.80f, 0.81f, 0.83f }, 1.0f, 0.16f };
    const Finish kHorn { { 0.055f, 0.045f, 0.038f }, 0.30f, 0.28f };
    const Finish kThread { { 0.105f, 0.030f, 0.022f }, 0.0f, 1.0f };
    const Vec3 kGoose { 0.60f, 0.57f, 0.50f };
    const Vec3 kBarred { 0.16f, 0.12f, 0.085f };
    const Vec3 kCock { 0.42f, 0.075f, 0.045f };

    render::MeshData mesh;
    const f32 headLength = 0.058f;
    const f32 socket = total - headLength;
    // The nock end, the shaft a little barrelled, the thread at both ends.
    addRod(mesh, kY * 0.0f, kY * 0.013f, 0.0040f, 0.0044f, 8, kHorn);
    addRod(mesh, kY * 0.013f, kY * (total * 0.5f), 0.0039f, 0.0045f, 8,
           kShaft);
    addRod(mesh, kY * (total * 0.5f), kY * (socket + 0.004f), 0.0045f,
           0.0040f, 8, kShaft);
    addRod(mesh, kY * 0.020f, kY * 0.030f, 0.0047f, 0.0047f, 8, kThread);
    addRod(mesh, kY * 0.128f, kY * 0.138f, 0.0047f, 0.0047f, 8, kThread);
    addRod(mesh, kY * (socket - 0.022f), kY * (socket - 0.004f), 0.0049f,
           0.0049f, 8, kThread);

    // The head: a forged leaf on its socket, two ground edges.
    vector<Station> head;
    const Vec3 headShape[] = { { -0.006f, 0.0052f, 0.0052f },
                               { 0.010f, 0.0046f, 0.0040f },
                               { 0.018f, 0.0100f, 0.0028f },
                               { 0.028f, 0.0108f, 0.0025f },
                               { 0.044f, 0.0060f, 0.0018f },
                               { headLength, 0.0f, 0.0f } };
    for (const Vec3& s : headShape) {
        head.push_back({ kY * (socket + s.x), kX, kZ,
                         { { s.y, 0.0f }, { s.y * 0.55f, s.z },
                           { -s.y * 0.55f, s.z }, { -s.y, 0.0f },
                           { -s.y * 0.55f, -s.z }, { s.y * 0.55f, -s.z } } });
    }
    addLoft(mesh, head, [&](size_t side) {
        return side == 1 || side == 4 ? kSteel : kEdge;
    });

    // Three vanes, cut to a long curve; the odd one, square to the string,
    // is dyed.
    constexpr u32 kBarbs = 9;
    for (u32 vane = 0; vane < 3; ++vane) {
        const f32 angle = static_cast<f32>(vane) * 2.0943951f;
        const Vec3 out { std::cos(angle), 0.0f, std::sin(angle) };
        const Vec3 face = glm::cross(kY, out);
        for (const f32 side : { 1.0f, -1.0f }) {
            const u32 base = static_cast<u32>(mesh.vertices.size());
            for (u32 i = 0; i <= kBarbs; ++i) {
                const f32 t = static_cast<f32>(i) / static_cast<f32>(kBarbs);
                const f32 y = glm::mix(0.028f, 0.130f, t);
                const f32 high = 0.0042f + 0.0135f * (1.0f - t) *
                                               glm::smoothstep(0.0f, 0.12f, t) +
                                 0.0030f * glm::smoothstep(0.0f, 0.08f, t) *
                                     (1.0f - t);
                const Vec3 colour =
                    vane == 0 ? kCock
                              : glm::mix(kGoose, kBarred,
                                         i % 3 == 1 ? 0.75f : 0.0f);
                for (const f32 r : { 0.0030f, high }) {
                    // Barbs sweep back from the quill.
                    mesh.vertices.push_back(
                        { kY * (y - (r - 0.003f) * 0.9f) + out * r +
                              face * (0.0004f * side),
                          face * side, { 0.0f, 1.0f },
                          colour * (r > 0.0031f ? 1.0f : 0.7f) });
                }
            }
            for (u32 i = 0; i < kBarbs; ++i) {
                const u32 a = base + i * 2;
                if (side > 0.0f) {
                    mesh.indices.insert(mesh.indices.end(),
                                        { a, a + 1, a + 3, a, a + 3, a + 2 });
                } else {
                    mesh.indices.insert(mesh.indices.end(),
                                        { a, a + 3, a + 1, a, a + 2, a + 3 });
                }
            }
        }
    }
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
    vector<core::Guid> guids { swordMeshGuid(), clubMeshGuid(), bowMeshGuid(0),
                               arrowMeshGuid(), horseMeshGuid() };
    // The house furniture (building-kit.toml names these as models).
    for (u32 k = 0; k < static_cast<u32>(building::FurnitureKind::Count); ++k) {
        guids.push_back(building::furnitureMeshGuid(
            static_cast<building::FurnitureKind>(k)));
    }
    return guids;
}

} // namespace game
