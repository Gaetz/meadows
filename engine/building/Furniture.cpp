#include "engine/building/Furniture.hpp"

#include <algorithm>
#include <cmath>

#include "engine/building/BuildingLayers.hpp"
#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"

namespace building {

namespace {

constexpr f32 kPi = 3.14159265358979f;

// Half the ground a piece covers, along its own x and z.
constexpr Vec2 kFootprint[] = {
    { 0.95f, 0.45f }, // bed
    { 0.70f, 0.36f }, // table
    { 0.60f, 0.15f }, // bench
    { 0.18f, 0.18f }, // stool
    { 0.45f, 0.26f }, // chest
};
static_assert(sizeof(kFootprint) / sizeof(kFootprint[0]) ==
              static_cast<size_t>(FurnitureKind::Count));

f32 hash01(u32 seed, u32 salt) {
    return static_cast<f32>(core::hashU32(seed ^ (salt * 0x9e3779b9u)) &
                            0xffffffu) /
           static_cast<f32>(0x1000000);
}

// A box of one material, its faces flat; nothing under it. `lean` slides
// its top along x: nothing a village joiner made stands square.
void box(render::MeshData& mesh, const Vec3& low, const Vec3& high,
         BuildingLayer layer, BuildingLayer repair, f32 shade,
         f32 lean = 0.0f) {
    const Vec2 layers { static_cast<f32>(layer), static_cast<f32>(repair) };
    const Vec3 channels { shade, 0.35f, 0.15f };
    const auto corner = [&](u32 k) {
        const bool top = (k & 2u) != 0;
        return Vec3 { ((k & 1u) != 0 ? high.x : low.x) + (top ? lean : 0.0f),
                      top ? high.y : low.y, (k & 4u) != 0 ? high.z : low.z };
    };
    // Four corners per face, counter-clockwise seen from outside.
    constexpr u32 kFaces[5][4] = { { 2, 6, 7, 3 },   // top
                                   { 0, 2, 3, 1 },   // -z
                                   { 5, 7, 6, 4 },   // +z
                                   { 4, 6, 2, 0 },   // -x
                                   { 1, 3, 7, 5 } }; // +x
    for (const auto& face : kFaces) {
        const u32 first = static_cast<u32>(mesh.vertices.size());
        const Vec3 a = corner(face[0]);
        const Vec3 normal = glm::normalize(
            glm::cross(corner(face[1]) - a, corner(face[3]) - a));
        for (const u32 k : face) {
            mesh.vertices.push_back({ corner(k), normal, layers, channels });
        }
        mesh.indices.insert(mesh.indices.end(), { first, first + 1, first + 2,
                                                  first, first + 2,
                                                  first + 3 });
    }
}

// A point of a room's floor at least `margin` inside its walls, the
// rounded corners of its plan included.
bool inside(const Room& room, const Vec2& p, f32 margin) {
    const f32 hx = room.halfX - margin;
    const f32 hz = room.halfZ - margin;
    const f32 x = std::abs(p.x), z = std::abs(p.y);
    if (x > hx || z > hz) {
        return false;
    }
    const f32 radius =
        glm::min(room.cornerRadius, glm::min(room.halfX, room.halfZ));
    const f32 cx = room.halfX - radius, cz = room.halfZ - radius;
    if (radius > 0.0f && x > cx && z > cz) {
        return glm::length(Vec2 { x - cx, z - cz }) <= radius - margin;
    }
    return true;
}

// One piece placed, as the ground it covers in its room's frame.
struct Placed {
    Vec2 centre;
    Vec2 half;
};

f32 gap(const Placed& a, const Vec2& p) {
    const Vec2 d = glm::max(glm::abs(p - a.centre) - a.half, Vec2 { 0.0f });
    return glm::length(d);
}

struct RoomPlan {
    const Room& room;
    vector<Vec2> clear;  // kept free, each to kClear around it
    vector<Placed> placed;
};
constexpr f32 kClear = 1.0f;
constexpr f32 kToWall = 0.14f; // a wall bellies: nothing stands flush
constexpr f32 kPassage = 0.3f; // between two pieces

bool fits(const RoomPlan& plan, const Placed& piece) {
    for (const f32 sx : { -1.0f, 1.0f }) {
        for (const f32 sz : { -1.0f, 1.0f }) {
            if (!inside(plan.room,
                        piece.centre + piece.half * Vec2 { sx, sz },
                        kToWall - 0.02f)) {
                return false;
            }
        }
    }
    for (const Vec2& point : plan.clear) {
        if (gap(piece, point) < kClear) {
            return false;
        }
    }
    for (const Placed& other : plan.placed) {
        const Vec2 d = glm::abs(piece.centre - other.centre) - piece.half -
                       other.half;
        if (glm::max(d.x, d.y) < kPassage) {
            return false;
        }
    }
    return true;
}

// The ground a piece covers once turned by quarter turns.
Vec2 turnedHalf(FurnitureKind kind, u32 quarter) {
    const Vec2 half = kFootprint[static_cast<size_t>(kind)];
    return (quarter & 1u) != 0 ? Vec2 { half.y, half.x } : half;
}

void commit(RoomPlan& plan, vector<Furnishing>& out, FurnitureKind kind,
            const Vec2& centre, u32 quarter) {
    plan.placed.push_back({ centre, turnedHalf(kind, quarter) });
    out.push_back({ kind,
                    plan.room.centre + Vec3 { centre.x, 0.0f, centre.y },
                    static_cast<f32>(quarter) * kPi * 0.5f });
}

// A piece against a wall, its back to it, as far from the doors as the
// room allows. `salt` breaks the ties, so two houses do not match.
bool againstWall(RoomPlan& plan, vector<Furnishing>& out, FurnitureKind kind,
                 u32 seed, u32 salt) {
    const Room& room = plan.room;
    f32 best = -1.0f;
    Vec2 bestCentre { 0.0f };
    u32 bestQuarter = 0;
    constexpr u32 kSteps = 9;
    // Quarter q looks along (sin, cos) of q * 90 degrees: the wall behind
    // the piece is the opposite one.
    // A rounded wall leaves no room flush against it: the piece then
    // stands a little off, as near as its corners allow.
    for (u32 pass = 0; pass < 4 * 5; ++pass) {
        const u32 quarter = pass % 4;
        const f32 off = kToWall + 0.2f * static_cast<f32>(pass / 4);
        const Vec2 half = turnedHalf(kind, quarter);
        const bool alongX = (quarter & 1u) == 0;
        const f32 run = (alongX ? room.halfX : room.halfZ) -
                        (alongX ? half.x : half.y) - kToWall;
        if (run < 0.0f) {
            continue;
        }
        for (u32 step = 0; step < kSteps; ++step) {
            const f32 along =
                glm::mix(-run, run,
                         static_cast<f32>(step) / static_cast<f32>(kSteps - 1));
            Vec2 centre;
            switch (quarter) {
            case 0: centre = { along, -room.halfZ + off + half.y }; break;
            case 1: centre = { -room.halfX + off + half.x, along }; break;
            case 2: centre = { along, room.halfZ - off - half.y }; break;
            default: centre = { room.halfX - off - half.x, along }; break;
            }
            const Placed piece { centre, half };
            if (!fits(plan, piece)) {
                continue;
            }
            f32 score = 6.0f;
            for (const Vec2& point : plan.clear) {
                score = glm::min(score, gap(piece, point));
            }
            score += 0.4f * hash01(seed, salt + quarter * 16 + step) -
                     3.0f * (off - kToWall);
            if (score > best) {
                best = score;
                bestCentre = centre;
                bestQuarter = quarter;
            }
        }
    }
    if (best < 0.0f) {
        return false;
    }
    commit(plan, out, kind, bestCentre, bestQuarter);
    return true;
}

// A table out in the room, as near its middle as it fits, and a bench
// along it.
bool tableAndBench(RoomPlan& plan, vector<Furnishing>& out, u32 seed) {
    const Room& room = plan.room;
    const u32 first = hash01(seed, 70) < 0.5f ? 0u : 1u;
    f32 best = 1.0e9f;
    Vec2 bestCentre { 0.0f };
    u32 bestQuarter = 0;
    for (u32 turn = 0; turn < 2; ++turn) {
        const u32 quarter = first ^ turn;
        const Vec2 half = turnedHalf(FurnitureKind::Table, quarter);
        for (i32 ix = -3; ix <= 3; ++ix) {
            for (i32 iz = -3; iz <= 3; ++iz) {
                const Vec2 centre { static_cast<f32>(ix) * room.halfX / 4.0f,
                                    static_cast<f32>(iz) * room.halfZ / 4.0f };
                // Room to walk round it and to sit at it.
                const Placed around { centre, half + Vec2 { 0.45f } };
                if (!fits(plan, around)) {
                    continue;
                }
                const f32 score = glm::length(centre) +
                                  static_cast<f32>(turn) * 0.3f;
                if (score < best) {
                    best = score;
                    bestCentre = centre;
                    bestQuarter = quarter;
                }
            }
        }
    }
    if (best > 1.0e8f) {
        return false;
    }
    commit(plan, out, FurnitureKind::Table, bestCentre, bestQuarter);
    // The bench on one long side, turned to the table.
    const Vec2 tableHalf = turnedHalf(FurnitureKind::Table, bestQuarter);
    const bool alongX = (bestQuarter & 1u) == 0;
    const f32 side = hash01(seed, 71) < 0.5f ? -1.0f : 1.0f;
    const f32 reach = (alongX ? tableHalf.y : tableHalf.x) + 0.12f +
                      kFootprint[static_cast<size_t>(FurnitureKind::Bench)].y;
    const Vec2 centre =
        bestCentre + (alongX ? Vec2 { 0.0f, side * reach }
                             : Vec2 { side * reach, 0.0f });
    // Its +z side looks at the table.
    const u32 quarter = alongX ? (side < 0.0f ? 0u : 2u)
                               : (side < 0.0f ? 1u : 3u);
    plan.placed.push_back(
        { centre, turnedHalf(FurnitureKind::Bench, quarter) });
    out.push_back({ FurnitureKind::Bench,
                    room.centre + Vec3 { centre.x, 0.0f, centre.y },
                    static_cast<f32>(quarter) * kPi * 0.5f });
    return true;
}

} // namespace

render::MeshData furnitureMesh(FurnitureKind kind) {
    render::MeshData mesh;
    const Vec2 half = kFootprint[static_cast<size_t>(kind)];
    switch (kind) {
    case FurnitureKind::Bed: {
        // Four posts, a frame, a straw mattress, a board at the head.
        for (const f32 sx : { -1.0f, 1.0f }) {
            for (const f32 sz : { -1.0f, 1.0f }) {
                const Vec3 at { sx * (half.x - 0.05f), 0.0f,
                                sz * (half.y - 0.05f) };
                box(mesh, at - Vec3 { 0.05f, 0.0f, 0.05f },
                    at + Vec3 { 0.05f, sx < 0.0f ? 0.8f : 0.5f, 0.05f },
                    Layer_Timber, Layer_PlanksPatch, 0.9f, sx * 0.015f);
            }
        }
        box(mesh, { -half.x, 0.22f, -half.y }, { half.x, 0.38f, half.y },
            Layer_PlanksDark, Layer_Planks, 0.95f);
        box(mesh, { -half.x + 0.06f, 0.38f, -half.y + 0.05f },
            { half.x - 0.06f, 0.5f, half.y - 0.05f }, Layer_RoofThatch,
            Layer_RoofThatch, 1.0f);
        box(mesh, { -half.x - 0.01f, 0.38f, -half.y + 0.04f },
            { -half.x + 0.03f, 0.74f, half.y - 0.04f }, Layer_Planks,
            Layer_PlanksPatch, 0.95f);
        break;
    }
    case FurnitureKind::Table: {
        for (const f32 sx : { -1.0f, 1.0f }) {
            for (const f32 sz : { -1.0f, 1.0f }) {
                const Vec3 at { sx * (half.x - 0.1f), 0.0f,
                                sz * (half.y - 0.08f) };
                box(mesh, at - Vec3 { 0.04f, 0.0f, 0.04f },
                    at + Vec3 { 0.04f, 0.72f, 0.04f }, Layer_Timber,
                    Layer_PlanksPatch, 0.9f, -sx * 0.03f);
            }
        }
        box(mesh, { -half.x, 0.72f, -half.y }, { half.x, 0.78f, half.y },
            Layer_Planks, Layer_PlanksPatch, 1.0f);
        break;
    }
    case FurnitureKind::Bench:
    case FurnitureKind::Stool: {
        const f32 seat = kind == FurnitureKind::Bench ? 0.44f : 0.4f;
        for (const f32 sx : { -1.0f, 1.0f }) {
            const f32 x = sx * (half.x - 0.08f);
            box(mesh, { x - 0.025f, 0.0f, -half.y + 0.02f },
                { x + 0.025f, seat, half.y - 0.02f }, Layer_PlanksDark,
                Layer_Planks, 0.9f, -sx * 0.03f);
        }
        box(mesh, { -half.x, seat, -half.y }, { half.x, seat + 0.05f, half.y },
            Layer_Planks, Layer_PlanksPatch, 1.0f);
        break;
    }
    case FurnitureKind::Chest: {
        box(mesh, { -half.x, 0.0f, -half.y }, { half.x, 0.4f, half.y },
            Layer_PlanksDark, Layer_Planks, 0.95f);
        box(mesh, { -half.x - 0.02f, 0.4f, -half.y - 0.02f },
            { half.x + 0.02f, 0.52f, half.y + 0.02f }, Layer_Planks,
            Layer_PlanksPatch, 1.0f);
        // The iron of its lock, on the side it opens to.
        box(mesh, { -0.06f, 0.3f, half.y }, { 0.06f, 0.46f, half.y + 0.035f },
            Layer_Timber, Layer_Timber, 0.45f);
        break;
    }
    case FurnitureKind::Count: break;
    }
    return mesh;
}

core::Guid furnitureMeshGuid(FurnitureKind kind) {
    return core::Guid { 0xb6f0'0000'0000'4000ull,
                        0x8000'0000'0000'0100ull + static_cast<u64>(kind) };
}

vector<Furnishing> furnish(const BuildingBake& bake, u32 seed, bool dwelling) {
    vector<Furnishing> out;
    bool first = true;
    for (size_t r = 0; r < bake.rooms.size(); ++r) {
        const Room& room = bake.rooms[r];
        if (room.storey != 0) {
            continue;
        }
        RoomPlan plan { room, {}, {} };
        const auto local = [&](const Vec3& p) {
            return Vec2 { p.x - room.centre.x, p.z - room.centre.z };
        };
        bool entered = false;
        for (const Anchor& anchor : bake.anchors) {
            const Vec3 outward { dmath::sin(anchor.yaw), 0.0f,
                                 dmath::cos(anchor.yaw) };
            if (anchor.kind == Anchor::Kind::Door) {
                // The anchor stands 0.6 m outside the wall's face.
                const f32 through = 0.6f + anchor.thickness;
                const Vec2 in =
                    local(anchor.position - outward * (through + 0.5f));
                if (std::abs(in.x) < room.halfX && std::abs(in.y) < room.halfZ) {
                    entered = true;
                    plan.clear.push_back(in);
                    plan.clear.push_back(
                        local(anchor.position - outward * (through + 1.0f)));
                }
            } else if (anchor.kind == Anchor::Kind::Hearth) {
                plan.clear.push_back(local(anchor.position));
            }
        }
        if (!entered) {
            continue;
        }
        const u32 rseed = core::hashU32(seed ^ (0x51a7f000u + static_cast<u32>(r)));
        if (dwelling && first) {
            againstWall(plan, out, FurnitureKind::Bed, rseed, 100);
            againstWall(plan, out, FurnitureKind::Chest, rseed, 200);
            if (!tableAndBench(plan, out, rseed)) {
                againstWall(plan, out, FurnitureKind::Stool, rseed, 300);
            }
        } else if (dwelling) {
            // A room added on: a second bed, or somewhere to sit.
            if (hash01(rseed, 1) < 0.5f) {
                againstWall(plan, out, FurnitureKind::Bed, rseed, 100);
            } else if (!tableAndBench(plan, out, rseed)) {
                againstWall(plan, out, FurnitureKind::Bench, rseed, 300);
            }
        } else {
            againstWall(plan, out, FurnitureKind::Bench, rseed, 300);
            if (first && hash01(rseed, 2) < 0.4f) {
                againstWall(plan, out, FurnitureKind::Chest, rseed, 200);
            }
        }
        first = false;
    }
    return out;
}

} // namespace building
