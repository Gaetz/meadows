#include "engine/dungeon/DungeonKit.hpp"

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

} // namespace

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
i32 pieceOf(DungeonBakeResult& result, const str& name, bool rock,
            bool collides, Make&& make) {
    for (size_t i = 0; i < result.pieces.size(); ++i) {
        if (result.pieces[i].name == name) {
            return static_cast<i32>(i);
        }
    }
    result.pieces.push_back({ name, make(), rock, collides });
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
                   false, false, [&] {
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

void standRibs(Standing& ctx, const KitRule& rule) {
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
                    stand(ctx, doorwayPiece(ctx, rule, width, height), at,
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
                                  false, false,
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
            false, true, [&] {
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
                       false, collides, make);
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
                            true, true,
                            [&] { return boulderMesh(radius, rockLook); });
        } else if (rule.piece == KitPiece::Sarcophagus) {
            piece = fixed("sarcophagus", true,
                          [&] { return sarcophagusMesh(look); });
        } else if (rule.piece == KitPiece::Altar) {
            piece = fixed("altar", true, [&] { return altarMesh(look); });
        } else {
            const KitLook rubbleLook { rule.layers,
                                       ctx.params.seed ^ (variant * 0x77u) };
            piece = pieceOf(ctx.result,
                            sized("rubble", rule, static_cast<f32>(variant),
                                  0.0f),
                            false, false,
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
