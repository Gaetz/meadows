#include "engine/dungeon/DungeonLayers.hpp"
#include "engine/dungeon/DungeonKit.hpp"

#include <initializer_list>
#include <algorithm>
#include <cmath>
#include <string>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/dungeon/DensityField.hpp"
#include "engine/rock/Rock.hpp"

namespace dungeon {

namespace {

constexpr f32 kPi = 3.14159265f;

// A local frame: where a block sits in its piece, and how it is turned.
struct Frame {
    Vec3 origin { 0.0f };
    Vec3 x { 1.0f, 0.0f, 0.0f };
    Vec3 y { 0.0f, 1.0f, 0.0f };
    Vec3 z { 0.0f, 0.0f, 1.0f };
};

// A frame turned by `angle` about its own z (the arch's plane) or y.
Frame turnedZ(const Vec3& origin, f32 angle) {
    const f32 c = dmath::cos(angle);
    const f32 s = dmath::sin(angle);
    return { origin, { c, s, 0.0f }, { -s, c, 0.0f }, { 0.0f, 0.0f, 1.0f } };
}

Frame turnedY(const Vec3& origin, f32 angle) {
    const f32 c = dmath::cos(angle);
    const f32 s = dmath::sin(angle);
    return { origin, { c, 0.0f, -s }, { 0.0f, 1.0f, 0.0f }, { s, 0.0f, c } };
}

// The baked channels of a block: shade, where patches gather, how damp —
// a little different from one block to the next.
Vec3 channelsOf(u32 seed, u32 block) {
    const u32 h = core::hashU32(seed ^ (block * 0x9E3779B9u));
    return { 0.82f + core::roll01(h, 1) * 0.16f, core::roll01(h, 2) * 0.7f,
             0.25f + core::roll01(h, 3) * 0.4f };
}

// A block in a frame: six flat faces, the building vertex contract.
void appendBlock(render::MeshData& mesh, const Frame& frame, const Vec3& lo,
                 const Vec3& hi, const Vec2& layers, const Vec3& channels) {
    static constexpr f32 kFaces[6][3] = {
        { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 },
        { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    const Vec3 centre = (lo + hi) * 0.5f;
    const Vec3 half = (hi - lo) * 0.5f;
    const auto place = [&](const Vec3& local) {
        return frame.origin + frame.x * local.x + frame.y * local.y +
               frame.z * local.z;
    };
    const auto turn = [&](const Vec3& local) {
        return frame.x * local.x + frame.y * local.y + frame.z * local.z;
    };
    for (const auto& face : kFaces) {
        const Vec3 n { face[0], face[1], face[2] };
        const Vec3 u = std::abs(n.y) > 0.5f ? Vec3 { 1.0f, 0.0f, 0.0f }
                                            : Vec3 { 0.0f, 1.0f, 0.0f };
        const Vec3 v = glm::cross(n, u);
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (const auto& corner :
             { Vec2 { -1, -1 }, Vec2 { 1, -1 }, Vec2 { 1, 1 }, Vec2 { -1, 1 } }) {
            render::MeshVertex vertex;
            vertex.position =
                place(centre + (n + u * corner.x + v * corner.y) * half);
            vertex.normal = turn(n);
            vertex.uv = layers;
            vertex.color = channels;
            mesh.vertices.push_back(vertex);
        }
        mesh.indices.insert(mesh.indices.end(),
                            { base, base + 1, base + 2, base, base + 2,
                              base + 3 });
    }
}

// A stack of courses filling a box: `courses` blocks high, each a little
// off true — a jamb, a pier.
void appendStack(render::MeshData& mesh, const Vec3& lo, const Vec3& hi,
                 i32 courses, const KitLook& look, u32 salt) {
    const f32 rise = (hi.y - lo.y) / static_cast<f32>(courses);
    for (i32 c = 0; c < courses; ++c) {
        const u32 h = core::hashU32(look.seed ^ salt ^
                                    (static_cast<u32>(c) * 0x85EBCA6Bu));
        const Vec3 shift { (core::roll01(h, 1) - 0.5f) * 0.05f, 0.0f,
                           (core::roll01(h, 2) - 0.5f) * 0.05f };
        const f32 y0 = lo.y + rise * static_cast<f32>(c);
        appendBlock(mesh, Frame {},
                    Vec3 { lo.x, y0, lo.z } + shift,
                    Vec3 { hi.x, y0 + rise - 0.015f, hi.z } + shift,
                    look.layers, channelsOf(look.seed, salt + static_cast<u32>(c)));
    }
}

// The two jambs of a doorway, to `spring` high.
void appendJambs(render::MeshData& mesh, f32 width, f32 spring, f32 depth,
                 f32 thick, const KitLook& look) {
    const i32 courses = std::max(2, static_cast<i32>(spring / 0.55f));
    for (const f32 side : { -1.0f, 1.0f }) {
        const f32 inner = side * width * 0.5f;
        const f32 outer = side * (width * 0.5f + thick);
        appendStack(mesh,
                    { std::min(inner, outer), 0.0f, -depth * 0.5f },
                    { std::max(inner, outer), spring, depth * 0.5f }, courses,
                    look, side > 0.0f ? 100u : 200u);
    }
}

// A surface of revolution about the frame's y: `profile` is (radius, y)
// from one end to the other, a radius of 0 closing it. Flat facets.
void appendLathe(render::MeshData& mesh, const Frame& frame,
                 std::initializer_list<Vec2> profile, i32 sides,
                 const Vec2& layers, const Vec3& channels) {
    const auto place = [&](f32 radius, f32 y, f32 angle) {
        return frame.origin + frame.x * (dmath::cos(angle) * radius) +
               frame.y * y + frame.z * (dmath::sin(angle) * radius);
    };
    const Vec2* previous = nullptr;
    for (const Vec2& point : profile) {
        if (previous) {
            const Vec2 from = *previous;
            for (i32 s = 0; s < sides; ++s) {
                const f32 a0 = 2.0f * kPi * static_cast<f32>(s) / sides;
                const f32 a1 = 2.0f * kPi * static_cast<f32>(s + 1) / sides;
                const Vec3 corners[4] = { place(from.x, from.y, a0),
                                          place(point.x, point.y, a0),
                                          place(point.x, point.y, a1),
                                          place(from.x, from.y, a1) };
                // Two edge pairs: one of them survives a closed end.
                const Vec3 facet =
                    glm::cross(corners[1] - corners[0], corners[3] - corners[0]) +
                    glm::cross(corners[2] - corners[3], corners[2] - corners[1]);
                const f32 size = glm::length(facet);
                if (size < 1e-9f) {
                    continue;
                }
                const u32 base = static_cast<u32>(mesh.vertices.size());
                for (const Vec3& corner : corners) {
                    render::MeshVertex v;
                    v.position = corner;
                    v.normal = facet / size;
                    v.uv = layers;
                    v.color = channels;
                    mesh.vertices.push_back(v);
                }
                if (from.x > 1e-5f && point.x > 1e-5f) {
                    mesh.indices.insert(mesh.indices.end(),
                                        { base, base + 1, base + 2, base,
                                          base + 2, base + 3 });
                } else if (from.x > 1e-5f) {
                    mesh.indices.insert(mesh.indices.end(),
                                        { base, base + 1, base + 3 });
                } else {
                    mesh.indices.insert(mesh.indices.end(),
                                        { base, base + 1, base + 2 });
                }
            }
        }
        previous = &point;
    }
}

// A frame whose y (a lathe's axis) lies along the piece's x.
Frame lyingX(const Vec3& origin) {
    return { origin, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f },
             { 0.0f, 1.0f, 0.0f } };
}

// A frame hanging down: y toward the floor.
Frame hanging(const Vec3& origin) {
    return { origin, { 1.0f, 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
             { 0.0f, 0.0f, -1.0f } };
}

} // namespace

render::MeshData vaultMesh(f32 width, f32 height, f32 depth,
                           const KitLook& look) {
    render::MeshData mesh;
    const f32 radius = width * 0.5f;
    const f32 spring = std::max(0.4f, height - radius);
    // Deep enough to fill the corners of the square passage it lines.
    const f32 deep = radius * 0.42f;
    const i32 stones = std::max(7, static_cast<i32>(kPi * radius / 0.5f) | 1);
    const f32 step = kPi / static_cast<f32>(stones);
    for (i32 i = 0; i < stones; ++i) {
        const f32 angle = (static_cast<f32>(i) + 0.5f) * step;
        const Vec3 at { dmath::cos(angle) * (radius + deep * 0.5f),
                        spring + dmath::sin(angle) * (radius + deep * 0.5f),
                        0.0f };
        const Frame frame = turnedZ(at, angle + kPi * 0.5f);
        const f32 along = (radius + deep * 0.5f) * step * 0.5f * 1.04f;
        appendBlock(mesh, frame, { -along, -deep * 0.5f, -depth * 0.5f },
                    { along, deep * 0.5f, depth * 0.5f }, look.layers,
                    channelsOf(look.seed, 320u + static_cast<u32>(i)));
    }
    return mesh;
}

render::MeshData railsMesh(f32 length, const KitLook& look) {
    render::MeshData mesh;
    const Vec2 iron { static_cast<f32>(Layer_Iron),
                      static_cast<f32>(Layer_Iron) };
    const f32 half = length * 0.5f;
    const i32 sleepers = std::max(2, static_cast<i32>(length / 0.55f));
    for (i32 i = 0; i < sleepers; ++i) {
        const u32 h = core::hashU32(look.seed ^ (static_cast<u32>(i) * 0x27D4EB2Fu));
        const f32 z = -half + length * (static_cast<f32>(i) + 0.5f) /
                                  static_cast<f32>(sleepers);
        // Laid by hand: none quite square to the track.
        const Frame frame =
            turnedY({ 0.0f, 0.0f, z }, (core::roll01(h, 1) - 0.5f) * 0.12f);
        appendBlock(mesh, frame, { -0.52f, 0.0f, -0.085f },
                    { 0.52f, 0.09f, 0.085f }, look.layers,
                    channelsOf(look.seed, 900u + static_cast<u32>(i)));
    }
    for (const f32 side : { -0.3f, 0.3f }) {
        appendBlock(mesh, Frame {}, { side - 0.028f, 0.09f, -half },
                    { side + 0.028f, 0.165f, half }, iron,
                    { 0.9f, 0.3f, 0.3f });
    }
    return mesh;
}

render::MeshData cartMesh(const KitLook& look) {
    render::MeshData mesh;
    const Vec2 iron { static_cast<f32>(Layer_Iron),
                      static_cast<f32>(Layer_Iron) };
    const f32 floor = 0.3f;
    const f32 top = 0.92f;
    const f32 halfW = 0.36f;
    const f32 halfL = 0.6f;
    const f32 plank = 0.05f;
    u32 block = 950u;
    const auto wood = [&](const Vec3& lo, const Vec3& hi) {
        appendBlock(mesh, Frame {}, lo, hi, look.layers,
                    channelsOf(look.seed, block++));
    };
    wood({ -halfW, floor, -halfL }, { halfW, floor + plank, halfL });
    wood({ -halfW, floor, -halfL }, { -halfW + plank, top, halfL });
    wood({ halfW - plank, floor, -halfL }, { halfW, top, halfL });
    wood({ -halfW, floor, -halfL }, { halfW, top, -halfL + plank });
    wood({ -halfW, floor, halfL - plank }, { halfW, top, halfL });
    // Straps round the body, and the frame it rides on.
    for (const f32 z : { -0.34f, 0.34f }) {
        appendBlock(mesh, Frame {}, { -halfW - 0.012f, floor, z - 0.03f },
                    { halfW + 0.012f, top + 0.012f, z + 0.03f }, iron,
                    { 0.85f, 0.3f, 0.3f });
    }
    appendBlock(mesh, Frame {}, { -0.3f, 0.17f, -halfL + 0.08f },
                { 0.3f, floor, halfL - 0.08f }, iron, { 0.7f, 0.3f, 0.3f });
    for (const f32 z : { -0.36f, 0.36f }) {
        for (const f32 x : { -0.33f, 0.27f }) {
            appendLathe(mesh, lyingX({ x, 0.17f, z }),
                        { { 0.0f, 0.0f }, { 0.17f, 0.0f }, { 0.17f, 0.06f },
                          { 0.0f, 0.06f } },
                        10, iron, { 0.8f, 0.3f, 0.3f });
        }
    }
    return mesh;
}

render::MeshData urnMesh(const KitLook& look) {
    render::MeshData mesh;
    const u32 h = core::hashU32(look.seed ^ 0x0A51u);
    const i32 count = 1 + static_cast<i32>(core::roll01(h, 1) * 2.99f);
    for (i32 i = 0; i < count; ++i) {
        const u32 hi = core::hashU32(h ^ (static_cast<u32>(i) * 0x165667B1u));
        const f32 size = 0.75f + core::roll01(hi, 1) * 0.7f;
        const f32 fat = 0.85f + core::roll01(hi, 2) * 0.35f;
        const f32 turn = core::roll01(hi, 3) * 2.0f * kPi;
        const f32 out = i == 0 ? 0.0f : 0.32f + core::roll01(hi, 4) * 0.2f;
        Frame frame = turnedY(
            { dmath::cos(turn) * out, 0.0f, dmath::sin(turn) * out * 0.6f },
            turn);
        // One in four lies where it was knocked over.
        const bool fallen = i > 0 && core::roll01(hi, 5) < 0.25f;
        if (fallen) {
            frame = lyingX(frame.origin + Vec3 { 0.0f, 0.24f * size * fat, 0.0f });
        }
        const f32 r = size * fat;
        appendLathe(mesh, frame,
                    { { 0.0f, 0.0f },
                      { 0.1f * r, 0.0f },
                      { 0.13f * r, 0.04f * size },
                      { 0.24f * r, 0.26f * size },
                      { 0.22f * r, 0.4f * size },
                      { 0.1f * r, 0.52f * size },
                      { 0.09f * r, 0.58f * size },
                      { 0.14f * r, 0.62f * size },
                      { 0.0f, 0.62f * size } },
                    9, look.layers,
                    channelsOf(look.seed, 1000u + static_cast<u32>(i)));
    }
    return mesh;
}

render::MeshData bonesMesh(const KitLook& look) {
    render::MeshData mesh;
    const u32 h = core::hashU32(look.seed ^ 0xB04Eu);
    // The skull: a rounded lump, a narrower jaw before it.
    const f32 skullTurn = core::roll01(h, 1) * 2.0f * kPi;
    const Vec3 skullAt { (core::roll01(h, 2) - 0.5f) * 0.3f, 0.0f,
                         (core::roll01(h, 3) - 0.5f) * 0.2f };
    const Vec3 pale { 0.95f, 0.15f, 0.2f };
    appendLathe(mesh, turnedY(skullAt, skullTurn),
                { { 0.0f, 0.0f }, { 0.07f, 0.01f }, { 0.1f, 0.07f },
                  { 0.095f, 0.14f }, { 0.055f, 0.19f }, { 0.0f, 0.2f } },
                7, look.layers, pale);
    appendBlock(mesh, turnedY(skullAt, skullTurn), { -0.045f, 0.0f, 0.07f },
                { 0.045f, 0.07f, 0.15f }, look.layers, pale * 0.92f);
    const i32 bones = 5 + static_cast<i32>(core::roll01(h, 4) * 4.99f);
    for (i32 i = 0; i < bones; ++i) {
        const u32 hi = core::hashU32(h ^ (static_cast<u32>(i + 1) * 0xC2B2AE35u));
        const f32 length = 0.22f + core::roll01(hi, 1) * 0.26f;
        const f32 thick = 0.018f + core::roll01(hi, 2) * 0.014f;
        const Vec3 at { (core::roll01(hi, 3) - 0.5f) * 0.9f,
                        core::roll01(hi, 4) * 0.03f,
                        (core::roll01(hi, 5) - 0.5f) * 0.6f };
        const Frame frame = turnedY(at, core::roll01(hi, 6) * 2.0f * kPi);
        const Vec3 shade = pale * (0.85f + core::roll01(hi, 7) * 0.15f);
        appendBlock(mesh, frame, { -length * 0.5f, 0.0f, -thick },
                    { length * 0.5f, thick * 2.0f, thick }, look.layers, shade);
        // The knuckle at each end.
        for (const f32 end : { -1.0f, 1.0f }) {
            appendBlock(mesh, frame,
                        { end * length * 0.5f - thick * 1.4f, -0.002f,
                          -thick * 1.5f },
                        { end * length * 0.5f + thick * 1.4f, thick * 2.4f,
                          thick * 1.5f },
                        look.layers, shade);
        }
    }
    // Ribs: a row of thin hoops half sunk.
    if (core::roll01(h, 5) < 0.6f) {
        const Frame spine = turnedY({ (core::roll01(h, 6) - 0.5f) * 0.4f, 0.04f,
                                      0.18f },
                                    core::roll01(h, 7) * 2.0f * kPi);
        for (i32 i = 0; i < 5; ++i) {
            const Frame rib { spine.origin + spine.x * (0.07f * static_cast<f32>(i)),
                              spine.z, spine.x, spine.y };
            appendLathe(mesh,
                        { rib.origin, rib.x, rib.y, rib.z },
                        { { 0.12f, 0.0f }, { 0.135f, 0.012f }, { 0.12f, 0.024f } },
                        7, look.layers, pale * 0.9f);
        }
    }
    return mesh;
}

render::MeshData mushroomsMesh(const KitLook& look) {
    render::MeshData mesh;
    const u32 h = core::hashU32(look.seed ^ 0x5407u);
    const i32 count = 4 + static_cast<i32>(core::roll01(h, 1) * 5.99f);
    for (i32 i = 0; i < count; ++i) {
        const u32 hi = core::hashU32(h ^ (static_cast<u32>(i) * 0x85EBCA6Bu));
        const f32 turn = core::roll01(hi, 1) * 2.0f * kPi;
        const f32 out = core::roll01(hi, 2) * 0.45f;
        const f32 tall = 0.08f + core::roll01(hi, 3) * 0.22f;
        const f32 cap = 0.06f + core::roll01(hi, 4) * 0.11f;
        const f32 stem = cap * 0.28f;
        // Leaning out from the middle of the clump.
        Frame frame = turnedY(
            { dmath::cos(turn) * out, 0.0f, dmath::sin(turn) * out }, turn);
        const f32 lean = 0.25f * core::roll01(hi, 5);
        frame.y = glm::normalize(frame.y + frame.x * lean);
        frame.x = glm::normalize(glm::cross(frame.y, frame.z));
        const Vec3 channels { 0.8f + core::roll01(hi, 6) * 0.2f,
                              core::roll01(hi, 7) * 0.5f, 0.6f };
        appendLathe(mesh, frame,
                    { { stem, -0.02f },
                      { stem * 0.8f, tall },
                      { cap, tall },
                      { cap * 0.8f, tall + cap * 0.35f },
                      { cap * 0.35f, tall + cap * 0.58f },
                      { 0.0f, tall + cap * 0.62f } },
                    7, look.layers, channels);
    }
    return mesh;
}

render::MeshData iciclesMesh(const KitLook& look) {
    render::MeshData mesh;
    const u32 h = core::hashU32(look.seed ^ 0x1C1Eu);
    const i32 count = 5 + static_cast<i32>(core::roll01(h, 1) * 5.99f);
    for (i32 i = 0; i < count; ++i) {
        const u32 hi = core::hashU32(h ^ (static_cast<u32>(i) * 0x9E3779B9u));
        const f32 turn = core::roll01(hi, 1) * 2.0f * kPi;
        const f32 out = core::roll01(hi, 2) * 0.7f;
        // The long ones in the middle of the cluster.
        const f32 length = (0.3f + core::roll01(hi, 3) * 1.1f) *
                           (1.0f - out * 0.6f);
        const f32 root = 0.05f + length * 0.09f;
        const Frame frame = hanging(
            { dmath::cos(turn) * out, 0.3f, dmath::sin(turn) * out });
        appendLathe(mesh, frame,
                    { { root * 1.5f, 0.0f },
                      { root, 0.3f },
                      { root * 0.5f, 0.3f + length * 0.55f },
                      { 0.0f, 0.3f + length } },
                    6, look.layers,
                    { 0.85f + core::roll01(hi, 4) * 0.15f,
                      core::roll01(hi, 5) * 0.6f, 0.7f });
    }
    return mesh;
}

render::MeshData drumsMesh(f32 radius, const KitLook& look) {
    render::MeshData mesh;
    const u32 h = core::hashU32(look.seed ^ 0xD207u);
    const i32 drums = 2 + static_cast<i32>(core::roll01(h, 1) * 1.99f);
    f32 x = -0.55f * static_cast<f32>(drums);
    for (i32 d = 0; d < drums; ++d) {
        const u32 hd = core::hashU32(h ^ (static_cast<u32>(d + 1) * 0x27D4EB2Fu));
        const f32 length = 0.85f + core::roll01(hd, 1) * 0.3f;
        // Each rolled a little off the line of the fall.
        Frame frame = lyingX({ x, radius, (core::roll01(hd, 2) - 0.5f) * 0.5f });
        const f32 yaw = (core::roll01(hd, 3) - 0.5f) * 0.5f;
        const Frame turned = turnedY(frame.origin, yaw);
        frame.x = turned.z;
        frame.y = turned.x;
        appendLathe(mesh, frame,
                    { { 0.0f, 0.0f }, { radius, 0.0f }, { radius, length },
                      { 0.0f, length } },
                    8, look.layers,
                    channelsOf(look.seed, 1100u + static_cast<u32>(d)));
        x += length + 0.12f + core::roll01(hd, 4) * 0.25f;
    }
    // The capital, landed on a corner.
    Frame cap = turnedY({ x + 0.3f, 0.12f, 0.25f }, 0.6f);
    cap.y = glm::normalize(cap.y + cap.x * 0.3f);
    cap.x = glm::normalize(glm::cross(cap.y, cap.z));
    const f32 foot = radius * 1.4f;
    appendBlock(mesh, cap, { -foot, -0.05f, -foot }, { foot, 0.3f, foot },
                look.layers, channelsOf(look.seed, 1110u));
    return mesh;
}

render::MeshData archMesh(f32 width, f32 height, f32 depth,
                          const KitLook& look) {
    render::MeshData mesh;
    const f32 thick = std::clamp(width * 0.14f, 0.28f, 0.5f);
    const f32 radius = width * 0.5f;
    // Where the round begins: the crown is one radius above it.
    const f32 spring = std::max(0.4f, height - radius);
    appendJambs(mesh, width, spring, depth, thick, look);
    // Voussoirs round the half circle, the keystone a little proud.
    const i32 stones = std::max(7, static_cast<i32>(kPi * radius / 0.42f) | 1);
    const f32 step = kPi / static_cast<f32>(stones);
    for (i32 i = 0; i < stones; ++i) {
        const f32 angle = (static_cast<f32>(i) + 0.5f) * step;
        const bool key = i == stones / 2;
        const f32 deep = key ? thick * 1.25f : thick;
        const Vec3 at { dmath::cos(angle) * (radius + deep * 0.5f),
                        spring + dmath::sin(angle) * (radius + deep * 0.5f),
                        0.0f };
        // Turned so the block's x runs along the arc.
        const Frame frame = turnedZ(at, angle + kPi * 0.5f);
        const f32 along = (radius + deep * 0.5f) * step * 0.5f * 1.04f;
        appendBlock(mesh, frame, { -along, -deep * 0.5f, -depth * 0.5f },
                    { along, deep * 0.5f, depth * 0.5f }, look.layers,
                    channelsOf(look.seed, 300u + static_cast<u32>(i)));
    }
    return mesh;
}

render::MeshData lintelMesh(f32 width, f32 height, f32 depth,
                            const KitLook& look) {
    render::MeshData mesh;
    const f32 thick = std::clamp(width * 0.16f, 0.3f, 0.55f);
    appendJambs(mesh, width, height, depth, thick, look);
    appendBlock(mesh, Frame {},
                { -width * 0.5f - thick - 0.18f, height, -depth * 0.5f - 0.04f },
                { width * 0.5f + thick + 0.18f, height + thick * 1.1f,
                  depth * 0.5f + 0.04f },
                look.layers, channelsOf(look.seed, 400u));
    return mesh;
}

render::MeshData columnMesh(f32 height, f32 radius, const KitLook& look) {
    render::MeshData mesh;
    const f32 foot = radius * 1.35f;
    const f32 plinth = std::min(0.32f, height * 0.08f);
    const f32 cap = std::min(0.38f, height * 0.1f);
    appendBlock(mesh, Frame {}, { -foot, 0.0f, -foot }, { foot, plinth, foot },
                look.layers, channelsOf(look.seed, 1u));
    appendBlock(mesh, Frame {}, { -foot * 1.05f, height - cap, -foot * 1.05f },
                { foot * 1.05f, height, foot * 1.05f }, look.layers,
                channelsOf(look.seed, 2u));
    // The shaft: eight sides, in drums, narrowing a little toward the top.
    const i32 sides = 8;
    const i32 drums = std::max(2, static_cast<i32>((height - plinth - cap) / 1.1f));
    const f32 rise = (height - plinth - cap) / static_cast<f32>(drums);
    for (i32 d = 0; d < drums; ++d) {
        const f32 y0 = plinth + rise * static_cast<f32>(d);
        const f32 r0 = radius * (1.0f - 0.12f * static_cast<f32>(d) /
                                            static_cast<f32>(drums));
        const f32 r1 = radius * (1.0f - 0.12f * static_cast<f32>(d + 1) /
                                            static_cast<f32>(drums));
        const Vec3 channels = channelsOf(look.seed, 10u + static_cast<u32>(d));
        for (i32 s = 0; s < sides; ++s) {
            const f32 a0 = 2.0f * kPi * static_cast<f32>(s) / sides;
            const f32 a1 = 2.0f * kPi * static_cast<f32>(s + 1) / sides;
            const f32 mid = (a0 + a1) * 0.5f;
            const Vec3 normal { dmath::cos(mid), 0.0f, dmath::sin(mid) };
            const Vec3 corners[4] = {
                { dmath::cos(a0) * r0, y0, dmath::sin(a0) * r0 },
                { dmath::cos(a0) * r1, y0 + rise - 0.012f,
                  dmath::sin(a0) * r1 },
                { dmath::cos(a1) * r1, y0 + rise - 0.012f,
                  dmath::sin(a1) * r1 },
                { dmath::cos(a1) * r0, y0, dmath::sin(a1) * r0 },
            };
            const u32 base = static_cast<u32>(mesh.vertices.size());
            for (const Vec3& corner : corners) {
                render::MeshVertex v;
                v.position = corner;
                v.normal = normal;
                v.uv = look.layers;
                v.color = channels;
                mesh.vertices.push_back(v);
            }
            mesh.indices.insert(mesh.indices.end(),
                                { base, base + 1, base + 2, base, base + 2,
                                  base + 3 });
        }
    }
    return mesh;
}

render::MeshData pierMesh(f32 height, f32 width, const KitLook& look) {
    render::MeshData mesh;
    const f32 half = width * 0.5f;
    appendStack(mesh, { -half, 0.0f, -half }, { half, height, half },
                std::max(3, static_cast<i32>(height / 0.6f)), look, 500u);
    return mesh;
}

render::MeshData parapetMesh(f32 length, const KitLook& look) {
    render::MeshData mesh;
    // Two courses of stones, the upper one breaking the joints of the
    // lower; the ends left ragged.
    const f32 thick = 0.4f;
    for (i32 course = 0; course < 2; ++course) {
        const f32 y0 = 0.42f * static_cast<f32>(course);
        f32 x = -length * 0.5f + (course == 1 ? 0.3f : 0.0f);
        u32 stone = 0;
        while (x < length * 0.5f - 0.2f) {
            const u32 h = core::hashU32(look.seed ^ (stone * 0x27D4EB2Fu) ^
                                        static_cast<u32>(course));
            const f32 run = 0.5f + core::roll01(h, 1) * 0.35f;
            const f32 end = std::min(x + run, length * 0.5f);
            appendBlock(mesh, Frame {},
                        { x + 0.012f, y0, -thick * 0.5f +
                                              (core::roll01(h, 2) - 0.5f) * 0.05f },
                        { end - 0.012f, y0 + 0.36f + core::roll01(h, 3) * 0.08f,
                          thick * 0.5f },
                        look.layers,
                        channelsOf(look.seed, 600u + stone + 37u * static_cast<u32>(course)));
            x = end;
            ++stone;
        }
    }
    return mesh;
}

render::MeshData sarcophagusMesh(const KitLook& look) {
    render::MeshData mesh;
    appendBlock(mesh, Frame {}, { -1.25f, 0.0f, -0.62f }, { 1.25f, 0.22f, 0.62f },
                look.layers, channelsOf(look.seed, 700u));
    appendBlock(mesh, Frame {}, { -1.08f, 0.22f, -0.46f },
                { 1.08f, 0.9f, 0.46f }, look.layers,
                channelsOf(look.seed, 701u));
    // The lid, set a little askew: somebody has been here.
    const Frame lid = turnedY({ 0.04f, 0.9f, 0.03f }, 0.05f);
    appendBlock(mesh, lid, { -1.16f, 0.0f, -0.53f }, { 1.16f, 0.16f, 0.53f },
                look.layers, channelsOf(look.seed, 702u));
    appendBlock(mesh, lid, { -1.0f, 0.16f, -0.3f }, { 1.0f, 0.27f, 0.3f },
                look.layers, channelsOf(look.seed, 703u));
    return mesh;
}

render::MeshData altarMesh(const KitLook& look) {
    render::MeshData mesh;
    for (const f32 side : { -0.72f, 0.72f }) {
        appendBlock(mesh, Frame {}, { side - 0.2f, 0.0f, -0.42f },
                    { side + 0.2f, 0.82f, 0.42f }, look.layers,
                    channelsOf(look.seed, side > 0.0f ? 800u : 801u));
    }
    appendBlock(mesh, Frame {}, { -1.15f, 0.82f, -0.55f }, { 1.15f, 1.0f, 0.55f },
                look.layers, channelsOf(look.seed, 802u));
    appendBlock(mesh, Frame {}, { -1.3f, -0.02f, -0.7f }, { 1.3f, 0.1f, 0.7f },
                look.layers, channelsOf(look.seed, 803u));
    return mesh;
}

render::MeshData rubbleMesh(const KitLook& look) {
    render::MeshData mesh;
    for (u32 i = 0; i < 7; ++i) {
        const u32 h = core::hashU32(look.seed ^ (i * 0x165667B1u));
        const Vec3 at { (core::roll01(h, 1) - 0.5f) * 2.2f, 0.0f,
                        (core::roll01(h, 2) - 0.5f) * 1.4f };
        const Vec3 size { 0.18f + core::roll01(h, 3) * 0.28f,
                          0.1f + core::roll01(h, 4) * 0.16f,
                          0.14f + core::roll01(h, 5) * 0.2f };
        // Lying as it fell: turned any way, tipped a little.
        Frame frame = turnedY(at, core::roll01(h, 6) * 2.0f * kPi);
        const f32 tip = (core::roll01(h, 7) - 0.5f) * 0.5f;
        frame.y = glm::normalize(frame.y + frame.x * tip);
        frame.x = glm::normalize(glm::cross(frame.y, frame.z));
        frame.z = glm::cross(frame.x, frame.y);
        appendBlock(mesh, frame, { -size.x, 0.0f, -size.z },
                    { size.x, size.y * 2.0f, size.z }, look.layers,
                    channelsOf(look.seed, 900u + i));
    }
    return mesh;
}

render::MeshData boulderMesh(f32 radius, const KitLook& look) {
    rock::RockType type = rock::baseType(rock::RockShape::Boulder);
    type.radiusMin = radius * 0.85f;
    type.radiusMax = radius * 1.15f;
    type.heightMin = radius * 0.7f;
    type.heightMax = radius * 1.2f;
    type.rootDepth = 0.4f;
    render::MeshData mesh = rock::bakeRock(rock::paramsFor(type, look.seed), 1);
    for (render::MeshVertex& v : mesh.vertices) {
        v.uv = look.layers;
        // Occluded where it meets the ground.
        const f32 up = glm::clamp(v.position.y / (radius * 0.8f), 0.0f, 1.0f);
        v.color = { 0.55f + 0.4f * up, 0.5f, 0.5f };
    }
    return mesh;
}

render::MeshData doorMesh(const DoorParams& params, u32 seed) {
    render::MeshData mesh;
    const Vec2 iron { static_cast<f32>(Layer_Iron),
                      static_cast<f32>(Layer_Iron) };
    const f32 half = params.width * 0.5f;
    // How high the opening is at x: flat, or under the round of its arch.
    const f32 spring = std::max(0.4f, params.height - half);
    const auto headAt = [&](f32 x) {
        if (!params.arch) {
            return params.height;
        }
        const f32 in = std::min(std::abs(x), half * 0.999f);
        return spring + std::sqrt(half * half - in * in);
    };
    if (params.style == DoorStyle::Slab) {
        // One great stone stood across the way, leaning back a little, and
        // the stones that chock its foot.
        Frame lean = turnedY({ 0.0f, -0.05f, 0.0f },
                             (core::roll01(seed, 1) - 0.5f) * 0.08f);
        lean.y = glm::normalize(lean.y - lean.z * 0.06f);
        lean.z = glm::normalize(glm::cross(lean.x, lean.y));
        appendBlock(mesh, lean, { -half - 0.12f, 0.0f, -0.13f },
                    { half + 0.12f, params.height + 0.1f, 0.13f },
                    params.layers, channelsOf(seed, 1300u));
        for (u32 i = 0; i < 3; ++i) {
            const u32 h = core::hashU32(seed ^ (i * 0x9E3779B9u));
            const f32 x = (core::roll01(h, 1) - 0.5f) * params.width * 0.8f;
            const f32 size = 0.16f + core::roll01(h, 2) * 0.14f;
            appendBlock(mesh, turnedY({ x, 0.0f, 0.22f }, core::roll01(h, 3)),
                        { -size, -0.05f, -size * 0.7f },
                        { size, size * 1.1f, size * 0.7f }, params.layers,
                        channelsOf(seed, 1301u + i));
        }
        return mesh;
    }
    if (params.style == DoorStyle::Grille) {
        // Upright bars to the head of the opening, flats across them.
        const f32 bar = 0.02f;
        const i32 bars = std::max(3, static_cast<i32>(params.width / 0.15f));
        for (i32 i = 0; i < bars; ++i) {
            const f32 x = -half + params.width * (static_cast<f32>(i) + 0.5f) /
                                      static_cast<f32>(bars);
            appendBlock(mesh, Frame {}, { x - bar, 0.0f, -bar },
                        { x + bar, headAt(x) - 0.03f, bar }, iron,
                        { 0.85f, 0.4f, 0.4f });
        }
        for (const f32 y : { 0.18f, spring * 0.55f, spring - 0.05f }) {
            appendBlock(mesh, Frame {}, { -half, y - 0.03f, -0.012f - bar },
                        { half, y + 0.03f, -bar }, iron, { 0.8f, 0.4f, 0.4f });
        }
        return mesh;
    }
    // Boards, none quite the width or the shade of its neighbour, held by
    // two iron straps and their hinges' side.
    const i32 boards = std::max(3, static_cast<i32>(params.width / 0.24f));
    const f32 each = params.width / static_cast<f32>(boards);
    for (i32 i = 0; i < boards; ++i) {
        const u32 h = core::hashU32(seed ^ (static_cast<u32>(i) * 0x85EBCA6Bu));
        const f32 x0 = -half + each * static_cast<f32>(i) + 0.006f;
        const f32 x1 = x0 + each - 0.012f;
        // The lower of its two corners under an arch: a board is sawn square.
        const f32 top = std::min(headAt(x0), headAt(x1)) - 0.02f -
                        core::roll01(h, 1) * 0.025f;
        appendBlock(mesh, Frame {}, { x0, 0.02f, -0.03f },
                    { x1, top, 0.03f + core::roll01(h, 2) * 0.008f },
                    params.layers, channelsOf(seed, 1320u + static_cast<u32>(i)));
    }
    for (const f32 y : { spring * 0.22f, spring * 0.82f }) {
        appendBlock(mesh, Frame {}, { -half + 0.02f, y - 0.05f, 0.03f },
                    { half - 0.02f, y + 0.05f, 0.052f }, iron,
                    { 0.8f, 0.4f, 0.4f });
    }
    // The ring to pull it by.
    appendBlock(mesh, Frame {}, { half - 0.26f, spring * 0.5f - 0.07f, 0.03f },
                { half - 0.16f, spring * 0.5f + 0.07f, 0.075f }, iron,
                { 0.75f, 0.4f, 0.4f });
    return mesh;
}

render::MeshData entranceMesh(const EntranceParams& params, u32 seed) {
    const KitLook frameLook { params.frameLayers, seed ^ 0xE27Au };
    const f32 depth = 1.0f;
    render::MeshData mesh =
        params.arch ? archMesh(params.width, params.height, depth, frameLook)
                    : lintelMesh(params.width, params.height, depth, frameLook);
    const auto append = [&](const render::MeshData& part, const Vec3& offset) {
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (render::MeshVertex v : part.vertices) {
            v.position += offset;
            mesh.vertices.push_back(v);
        }
        for (const u32 index : part.indices) {
            mesh.indices.push_back(base + index);
        }
    };
    // The passage behind the doorway, walled and roofed, running back
    // under whatever covers it — and down, for ground that falls away.
    const f32 thick = 0.45f;
    const f32 back = std::max(2.2f, params.mound * 0.9f);
    const f32 half = params.width * 0.5f;
    const f32 top = params.height + (params.arch ? 0.2f : 0.1f);
    u32 block = 1200u;
    for (const f32 side : { -1.0f, 1.0f }) {
        const f32 inner = side * half;
        const f32 outer = side * (half + thick);
        appendBlock(mesh, Frame {},
                    { std::min(inner, outer), -1.5f, -back },
                    { std::max(inner, outer), top, -depth * 0.5f },
                    params.frameLayers, channelsOf(seed, block++));
    }
    appendBlock(mesh, Frame {}, { -half - thick, top, -back },
                { half + thick, top + thick, -depth * 0.5f },
                params.frameLayers, channelsOf(seed, block++));
    appendBlock(mesh, Frame {}, { -half - thick, -1.5f, -back - thick },
                { half + thick, top + thick, -back }, params.frameLayers,
                channelsOf(seed, block++));
    // The sill, so the doorway has a foot on a slope.
    appendBlock(mesh, Frame {}, { -half - thick, -1.5f, -depth * 0.5f },
                { half + thick, 0.0f, depth * 0.5f + 0.4f }, params.frameLayers,
                channelsOf(seed, block++));
    if (params.mound <= 0.0f) {
        return mesh;
    }
    // Behind the doorway, its near edge at the frame: the door stands
    // proud of what it leads under.
    const Vec3 centre { 0.0f, 0.0f, -params.mound * 0.93f };
    if (params.rock) {
        // Blocks of the place's rock over and beside the passage.
        const KitLook rockLook { params.moundLayers, seed ^ 0x0C7Bu };
        append(boulderMesh(params.mound, rockLook),
               centre - Vec3 { 0.0f, params.mound * 0.25f, 0.0f });
        for (const f32 side : { -1.0f, 1.0f }) {
            const KitLook wing { params.moundLayers,
                                 seed ^ (side > 0.0f ? 0x51DEu : 0x1EF7u) };
            append(boulderMesh(params.mound * 0.5f, wing),
                   { side * (half + thick + params.mound * 0.3f),
                     -params.mound * 0.12f, -back * 0.35f });
        }
        return mesh;
    }
    // A round heap: steep at the foot, flat on top, sunk a good way.
    const f32 r = params.mound;
    const f32 h = std::max(top + thick + 0.5f, r * 0.62f);
    appendLathe(mesh, Frame { centre },
                { { r * 1.08f, -2.0f },
                  { r, 0.0f },
                  { r * 0.93f, h * 0.38f },
                  { r * 0.78f, h * 0.68f },
                  { r * 0.52f, h * 0.9f },
                  { r * 0.24f, h * 0.99f },
                  { 0.0f, h } },
                16, params.moundLayers, { 0.92f, 0.45f, 0.55f });
    return mesh;
}

// --- Standing the kit ------------------------------------------------------

namespace {

struct Standing {
    DungeonBakeResult& result;
    const DungeonParams& params;
    const DensityField& field;
    core::Rng& rng;
};

// The piece named `name`, made by `make` the first time it is asked for.
template <typename Make>
i32 pieceOf(DungeonBakeResult& result, const str& name, bool collides,
            Make&& make) {
    for (size_t i = 0; i < result.pieces.size(); ++i) {
        if (result.pieces[i].name == name) {
            return static_cast<i32>(i);
        }
    }
    result.pieces.push_back({ name, make(), collides });
    return static_cast<i32>(result.pieces.size() - 1);
}

void stand(Standing& ctx, i32 piece, const Vec3& at, f32 yawDeg) {
    DungeonBakeResult::Anchor anchor;
    anchor.kind = AnchorKind::Piece;
    anchor.position = at;
    anchor.yawDeg = yawDeg;
    anchor.piece = piece;
    ctx.result.anchors.push_back(anchor);
}

f32 yawOf(const Vec3& dir) {
    return glm::degrees(dmath::atan2(dir.x, dir.z));
}

// Quantized to the quarter meter: pieces of near sizes share a mesh.
f32 quarter(f32 value) {
    return std::round(value * 4.0f) * 0.25f;
}

str sized(const char* what, const KitRule& rule, f32 a, f32 b) {
    return str { what } + "_" + std::to_string(static_cast<i32>(a * 100.0f)) +
           "_" + std::to_string(static_cast<i32>(b * 100.0f)) + "_" +
           std::to_string(static_cast<i32>(rule.layers.x)) + "_" +
           std::to_string(static_cast<i32>(rule.layers.y));
}

// A doorway piece of the rule, `width` x `height` clear.
i32 doorwayPiece(Standing& ctx, const KitRule& rule, f32 width, f32 height) {
    const bool arch = rule.piece == KitPiece::Arch;
    const KitLook look { rule.layers, ctx.params.seed ^ 0xA2C4u };
    return pieceOf(ctx.result, sized(arch ? "arch" : "lintel", rule, width, height),
                   false, [&] {
                       return arch ? archMesh(width, height, 0.7f, look)
                                   : lintelMesh(width, height, 0.7f, look);
                   });
}

// The clear width and height of a link where it meets a station.
void openingOf(const DungeonParams& params, const Link& link, f32& width,
               f32& height) {
    const f32 scale = edgeTraits(link.kind).radiusScale;
    if (params.carve.built) {
        width = params.carve.corridorWidth * scale;
        height = params.carve.corridorHeight;
    } else {
        // A round tunnel riding low on its floor: the piece stands inside
        // its section.
        const f32 radius = params.carve.tunnelRadius * scale;
        width = radius * 1.55f;
        height = radius * 1.3f;
    }
    width = quarter(width);
    height = quarter(height);
}

void standMouths(Standing& ctx, const KitRule& rule) {
    const SpaceGraph& space = ctx.result.space;
    for (const Link& link : space.links) {
        if (link.via != LinkKind::Tunnel || link.points.size() < 2) {
            continue;
        }
        f32 width = 0.0f;
        f32 height = 0.0f;
        openingOf(ctx.params, link, width, height);
        for (const bool atA : { true, false }) {
            const Station& station = space.stations[atA ? link.a : link.b];
            const Vec3& next =
                atA ? link.points[1] : link.points[link.points.size() - 2];
            Vec3 dir { next.x - station.floor.x, 0.0f,
                       next.z - station.floor.z };
            // A tunnel that leaves by a drop or a ladder has no doorway;
            // nor does the roll that says no.
            if (glm::length(dir) < 1.0f ||
                std::abs(next.y - station.floor.y) > 1.5f ||
                !ctx.rng.chance(rule.chance)) {
                continue;
            }
            dir = glm::normalize(dir);
            const Vec3 at = station.floor + dir * (station.radius + 0.6f);
            stand(ctx, doorwayPiece(ctx, rule, width, height),
                  { at.x, station.floor.y, at.z }, yawOf(dir));
        }
    }
}

// What a Rib rule stands across or along a passage `width` x `height`.
i32 ribPiece(Standing& ctx, const KitRule& rule, f32 width, f32 height) {
    if (rule.piece == KitPiece::Vault) {
        const KitLook look { rule.layers, ctx.params.seed ^ 0x7A17u };
        return pieceOf(ctx.result, sized("vault", rule, width, height), false,
                       [&] {
                           return vaultMesh(width, height, rule.spacing, look);
                       });
    }
    if (rule.piece == KitPiece::Rails) {
        const KitLook look { rule.layers, ctx.params.seed ^ 0x4A11u };
        return pieceOf(ctx.result, sized("rails", rule, rule.spacing, 0.0f),
                       false,
                       [&] { return railsMesh(rule.spacing, look); });
    }
    return doorwayPiece(ctx, rule, width, height);
}

void standRibs(Standing& ctx, const KitRule& rule) {
    // A vault lines a built passage: a tunnel in the rock has its own roof.
    if (rule.piece == KitPiece::Vault && !ctx.params.carve.built) {
        return;
    }
    for (const Link& link : ctx.result.space.links) {
        if (link.via != LinkKind::Tunnel) {
            continue;
        }
        f32 width = 0.0f;
        f32 height = 0.0f;
        openingOf(ctx.params, link, width, height);
        f32 left = rule.spacing * 0.5f;
        for (size_t i = 1; i < link.points.size(); ++i) {
            const Vec3& a = link.points[i - 1];
            const Vec3 seg = link.points[i] - a;
            const f32 run = std::sqrt(seg.x * seg.x + seg.z * seg.z);
            if (run < 0.5f || std::abs(seg.y) > 1.5f) {
                continue; // level stretches only
            }
            const Vec3 dir = seg / glm::length(seg);
            f32 travelled = 0.0f;
            while (travelled + left < run) {
                travelled += left;
                left = rule.spacing;
                const Vec3 at = a + dir * travelled;
                // In the tunnel, not in the rooms it joins.
                const Station& from = ctx.result.space.stations[link.a];
                const Station& to = ctx.result.space.stations[link.b];
                if (glm::length(at - from.floor) < from.radius + 1.5f ||
                    glm::length(at - to.floor) < to.radius + 1.5f) {
                    continue;
                }
                if (ctx.rng.chance(rule.chance)) {
                    Vec3 foot = at;
                    if (rule.piece == KitPiece::Rails) {
                        // Bedded in the floor the rock really has here.
                        foot.y += 0.4f;
                        for (i32 step = 0; step < 24 &&
                                           ctx.field.sample(foot) < 0.0f;
                             ++step) {
                            foot.y -= 0.05f;
                        }
                        foot.y -= 0.04f;
                    }
                    stand(ctx, ribPiece(ctx, rule, width, height), foot,
                          yawOf(dir));
                }
            }
            left -= run - travelled;
        }
    }
}

void standBridges(Standing& ctx, const KitRule& rule) {
    const KitLook look { rule.layers, ctx.params.seed ^ 0xB71Du };
    const f32 length = 2.0f;
    for (const Link& link : ctx.result.space.links) {
        if (link.via != LinkKind::Bridge) {
            continue;
        }
        const f32 edge = ctx.params.carve.bridgeRadius *
                         (link.kind == EdgeKind::Dangerous ? 0.6f : 1.0f) *
                         0.78f;
        const i32 piece = pieceOf(ctx.result, sized("parapet", rule, length, 0.0f),
                                  false,
                                  [&] { return parapetMesh(length, look); });
        // The level run each side of the slope, and a level span whole.
        for (size_t i = 2; i + 1 < link.points.size(); ++i) {
            const Vec3& a = link.points[i - 1];
            const Vec3 seg = link.points[i] - a;
            const f32 run = std::sqrt(seg.x * seg.x + seg.z * seg.z);
            if (run < length || std::abs(seg.y) > 0.05f) {
                continue;
            }
            const Vec3 dir = seg / run;
            const Vec3 side { dir.z, 0.0f, -dir.x };
            for (f32 s = length * 0.5f; s + length * 0.5f <= run; s += length) {
                if (!ctx.rng.chance(rule.chance)) {
                    continue; // a stretch that has gone into the void
                }
                for (const f32 which : { -1.0f, 1.0f }) {
                    stand(ctx, piece, a + dir * s + side * (edge * which),
                          yawOf(side) + 90.0f);
                }
            }
        }
    }
}

bool stationFits(const Standing& ctx, const KitRule& rule, u32 index) {
    const Station& station = ctx.result.space.stations[index];
    const MissionNode& node = ctx.result.mission.nodes[station.missionNode];
    switch (rule.station) {
    case SetpieceSite::Any: return true;
    case SetpieceSite::DeadEnd: {
        u32 degree = 0;
        for (const Link& link : ctx.result.space.links) {
            degree += (link.a == index || link.b == index) ? 1 : 0;
        }
        return node.kind == NodeKind::Room && degree <= 1;
    }
    case SetpieceSite::Reward: return node.kind == NodeKind::Reward;
    case SetpieceSite::Obstacle: return node.kind == NodeKind::Obstacle;
    case SetpieceSite::Heart: return node.role == NodeRole::Heart;
    case SetpieceSite::Antechamber: return node.role == NodeRole::Antechamber;
    case SetpieceSite::Vault: return node.role == NodeRole::Vault;
    case SetpieceSite::Rim: return station.space >= 0;
    }
    return false;
}

// How far `at` lies from every way in or out of the station, in XZ.
f32 clearOfWays(const SpaceGraph& space, u32 index, const Vec3& at) {
    const Station& station = space.stations[index];
    f32 nearest = 1e9f;
    const auto toLine = [&](const Vec3& end) {
        const Vec3 ab { end.x - station.floor.x, 0.0f, end.z - station.floor.z };
        const Vec3 ap { at.x - station.floor.x, 0.0f, at.z - station.floor.z };
        const f32 len2 = glm::dot(ab, ab);
        const f32 t = len2 > 1e-4f
                          ? glm::clamp(glm::dot(ap, ab) / len2, 0.0f, 1.0f)
                          : 0.0f;
        nearest = std::min(nearest, glm::length(ap - ab * t));
    };
    for (const Link& link : space.links) {
        if (link.a == index) {
            toLine(link.points[1]);
        }
        if (link.b == index) {
            toLine(link.points[link.points.size() - 2]);
        }
    }
    if (station.space >= 0) {
        toLine(station.floor + station.mouth * (station.radius * 2.0f));
    }
    return nearest;
}

// The air above a floor point, to the roof (0 when the point is in rock).
f32 headroom(const DensityField& field, const Vec3& floor) {
    f32 up = 0.4f;
    if (field.sample(floor + Vec3 { 0.0f, up, 0.0f }) >= 0.0f) {
        return 0.0f;
    }
    while (up < 14.0f &&
           field.sample(floor + Vec3 { 0.0f, up + 0.25f, 0.0f }) < 0.0f) {
        up += 0.25f;
    }
    return up;
}

void standRing(Standing& ctx, const KitRule& rule, u32 index) {
    const Station& station = ctx.result.space.stations[index];
    const bool column = rule.piece == KitPiece::Column;
    const KitLook look { rule.layers, ctx.params.seed ^ 0xC01Fu };
    static constexpr f32 kCorners[4][2] = {
        { 1, 1 }, { -1, 1 }, { -1, -1 }, { 1, -1 } };
    for (const auto& corner : kCorners) {
        const Vec3 at = station.floor +
                        Vec3 { corner[0], 0.0f, corner[1] } *
                            (station.radius * 0.52f);
        if (clearOfWays(ctx.result.space, index, at) < 1.9f) {
            continue;
        }
        // Floor to roof, sunk a hand into each.
        const f32 height = quarter(headroom(ctx.field, at)) + 0.25f;
        if (height < 2.4f) {
            continue;
        }
        const f32 girth = column ? 0.36f : 0.8f;
        const i32 piece = pieceOf(
            ctx.result, sized(column ? "column" : "pier", rule, height, girth),
            true, [&] {
                return column ? columnMesh(height, girth, look)
                              : pierMesh(height, girth, look);
            });
        stand(ctx, piece, at - Vec3 { 0.0f, 0.1f, 0.0f }, 0.0f);
    }
}

// A floor point against the station's wall, off its ways; false when no
// try finds one.
bool wallSpot(Standing& ctx, u32 index, f32 inset, Vec3& at, Vec3& outward) {
    const Station& station = ctx.result.space.stations[index];
    for (i32 attempt = 0; attempt < 10; ++attempt) {
        const f32 turn = static_cast<f32>(ctx.rng.unit()) * 2.0f * kPi;
        outward = { dmath::cos(turn), 0.0f, dmath::sin(turn) };
        const Vec3 chest = station.floor + Vec3 { 0.0f, 1.0f, 0.0f };
        f32 out = 0.0f;
        while (out < station.radius + 3.0f &&
               ctx.field.sample(chest + outward * (out + 0.25f)) < 0.0f) {
            out += 0.25f;
        }
        at = station.floor + outward * std::max(0.0f, out - inset);
        if (out > 1.5f && out < station.radius + 3.0f &&
            clearOfWays(ctx.result.space, index, at) > 2.0f &&
            ctx.field.sample(at + Vec3 { 0.0f, 0.5f, 0.0f }) < 0.0f) {
            return true;
        }
    }
    return false;
}

void standInStation(Standing& ctx, const KitRule& rule, u32 index) {
    const Station& station = ctx.result.space.stations[index];
    const KitLook look { rule.layers,
                         ctx.params.seed ^ (index * 0x9E3779B9u) };
    const auto fixed = [&](const char* name, bool collides, auto make) {
        return pieceOf(ctx.result,
                       sized(name, rule, static_cast<f32>(index % 3), 0.0f),
                       collides, make);
    };
    if (rule.site == KitSite::Centre) {
        const i32 piece =
            rule.piece == KitPiece::Altar
                ? fixed("altar", true, [&] { return altarMesh(look); })
                : fixed("sarcophagus", true,
                        [&] { return sarcophagusMesh(look); });
        stand(ctx, piece, station.floor,
              static_cast<f32>(ctx.rng.range(0, 3)) * 90.0f);
        return;
    }
    const i32 count = ctx.rng.range(rule.countMin, rule.countMax);
    for (i32 i = 0; i < count; ++i) {
        Vec3 at;
        Vec3 outward;
        const bool boulder = rule.piece == KitPiece::Boulder;
        if (!wallSpot(ctx, index, boulder ? 1.0f : 0.9f, at, outward)) {
            continue;
        }
        i32 piece = -1;
        const u32 variant = static_cast<u32>(ctx.rng.range(0, 2));
        if (boulder) {
            const f32 radius = 0.6f + 0.3f * static_cast<f32>(variant);
            const KitLook rockLook { rule.layers,
                                     ctx.params.seed ^ (variant * 0x51u) };
            piece = pieceOf(ctx.result, sized("boulder", rule, radius, 0.0f),
                            true,
                            [&] { return boulderMesh(radius, rockLook); });
        } else if (rule.piece == KitPiece::Sarcophagus) {
            piece = fixed("sarcophagus", true,
                          [&] { return sarcophagusMesh(look); });
        } else if (rule.piece == KitPiece::Altar) {
            piece = fixed("altar", true, [&] { return altarMesh(look); });
        } else if (rule.piece == KitPiece::Cart || rule.piece == KitPiece::Urn ||
                   rule.piece == KitPiece::Bones ||
                   rule.piece == KitPiece::Mushrooms ||
                   rule.piece == KitPiece::Icicles ||
                   rule.piece == KitPiece::Drums) {
            // A few of each to a dungeon, by the draw.
            const KitLook drawn { rule.layers,
                                  ctx.params.seed ^ (variant * 0x3Du + 7u) };
            const f32 v = static_cast<f32>(variant);
            switch (rule.piece) {
            case KitPiece::Cart:
                piece = pieceOf(ctx.result, sized("cart", rule, 0.0f, 0.0f),
                                true, [&] { return cartMesh(drawn); });
                break;
            case KitPiece::Urn:
                piece = pieceOf(ctx.result, sized("urn", rule, v, 0.0f), false,
                                [&] { return urnMesh(drawn); });
                break;
            case KitPiece::Bones:
                piece = pieceOf(ctx.result, sized("bones", rule, v, 0.0f),
                                false, [&] { return bonesMesh(drawn); });
                break;
            case KitPiece::Mushrooms:
                piece = pieceOf(ctx.result, sized("mushrooms", rule, v, 0.0f),
                                false, [&] { return mushroomsMesh(drawn); });
                break;
            case KitPiece::Drums:
                piece = pieceOf(ctx.result, sized("drums", rule, v, 0.0f), true,
                                [&] { return drumsMesh(0.36f, drawn); });
                break;
            default: {
                // From the roof: nothing where it would hang in a face.
                const f32 roof = headroom(ctx.field, at);
                if (roof < 2.6f) {
                    continue;
                }
                at.y += roof;
                piece = pieceOf(ctx.result, sized("icicles", rule, v, 0.0f),
                                false, [&] { return iciclesMesh(drawn); });
                break;
            }
            }
        } else {
            const KitLook rubbleLook { rule.layers,
                                       ctx.params.seed ^ (variant * 0x77u) };
            piece = pieceOf(ctx.result,
                            sized("rubble", rule, static_cast<f32>(variant),
                                  0.0f),
                            false,
                            [&] { return rubbleMesh(rubbleLook); });
        }
        // Backed onto the wall, facing the room.
        stand(ctx, piece, at, yawOf(-outward));
    }
}

} // namespace

void placeKit(DungeonBakeResult& result, const DungeonParams& params,
              const DensityField& field, core::Rng& rng) {
    Standing ctx { result, params, field, rng };
    for (const KitRule& rule : params.kit) {
        switch (rule.site) {
        case KitSite::Mouth:
            standMouths(ctx, rule);
            break;
        case KitSite::Rib:
            standRibs(ctx, rule);
            break;
        case KitSite::Bridge:
            standBridges(ctx, rule);
            break;
        case KitSite::Ring:
        case KitSite::Centre:
        case KitSite::Wall:
            for (u32 s = 0; s < result.space.stations.size(); ++s) {
                if (s == result.space.entrance || !stationFits(ctx, rule, s) ||
                    !rng.chance(rule.chance)) {
                    continue;
                }
                if (rule.site == KitSite::Ring) {
                    standRing(ctx, rule, s);
                } else {
                    standInStation(ctx, rule, s);
                }
            }
            break;
        case KitSite::Count:
            break;
        }
    }
}

} // namespace dungeon
