#include "engine/dungeon/DungeonStages.hpp"

#include <cmath>

#include "engine/building/BuildingLayers.hpp"

namespace dungeon {

namespace {

// How far from the shaft's axis a ladder stands, short of its wall, and how
// far past it the climber steps off at the top.
constexpr f32 kLadderInset = 0.45f;
constexpr f32 kLadderStepOff = 1.3f;
constexpr f32 kRailReach = 1.0f; // rails standing past the top

// An axis-aligned box as twenty-four vertices: flat faces, the building
// vertex contract (two material layers in the uv, baked channels in the
// colour).
void appendBox(render::MeshData& mesh, const Vec3& lo, const Vec3& hi,
               const Vec2& layers, const Vec3& channels) {
    static constexpr f32 kFaces[6][3] = {
        { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 },
        { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    const Vec3 centre = (lo + hi) * 0.5f;
    const Vec3 half = (hi - lo) * 0.5f;
    for (const auto& face : kFaces) {
        const Vec3 n { face[0], face[1], face[2] };
        // Two axes spanning the face, wound so the triangles face out.
        const Vec3 u = std::abs(n.y) > 0.5f ? Vec3 { 1.0f, 0.0f, 0.0f }
                                            : Vec3 { 0.0f, 1.0f, 0.0f };
        const Vec3 v = glm::cross(n, u);
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (const auto& corner :
             { Vec2 { -1, -1 }, Vec2 { 1, -1 }, Vec2 { 1, 1 }, Vec2 { -1, 1 } }) {
            render::MeshVertex vertex;
            vertex.position =
                centre + (n + u * corner.x + v * corner.y) * half;
            vertex.normal = n;
            vertex.uv = layers;
            vertex.color = channels;
            mesh.vertices.push_back(vertex);
        }
        mesh.indices.insert(mesh.indices.end(),
                            { base, base + 1, base + 2, base, base + 2,
                              base + 3 });
    }
}

} // namespace

Vec3 ladderTop(const Ladder& ladder) {
    return ladder.foot + ladder.facing * kLadderStepOff +
           Vec3 { 0.0f, ladder.height, 0.0f };
}

vector<Ladder> laddersOf(const SpaceGraph& space, const CarveParams& carve) {
    vector<Ladder> ladders;
    for (const Link& link : space.links) {
        if (link.via != LinkKind::Tunnel || link.oneWay) {
            continue;
        }
        const f32 radius =
            carve.tunnelRadius * edgeTraits(link.kind).radiusScale;
        for (size_t i = 1; i < link.cells.size(); ++i) {
            const GridPos& p = link.cells[i - 1];
            const GridPos& q = link.cells[i];
            if (p.x != q.x || p.z != q.z || p.floor == q.floor) {
                continue;
            }
            // The upper end, and the cell the tunnel reaches it from: the
            // ladder stands on that side of the shaft, the climber steps
            // off toward it.
            const bool firstIsTop = link.points[i - 1].y > link.points[i].y;
            const size_t top = firstIsTop ? i - 1 : i;
            const size_t low = firstIsTop ? i : i - 1;
            const size_t beyond = firstIsTop ? (top > 0 ? top - 1 : top)
                                             : (top + 1 < link.points.size()
                                                    ? top + 1
                                                    : top);
            Vec3 toward { link.points[beyond].x - link.points[top].x, 0.0f,
                          link.points[beyond].z - link.points[top].z };
            toward = glm::length(toward) > 0.5f ? glm::normalize(toward)
                                                : Vec3 { 1.0f, 0.0f, 0.0f };
            Ladder ladder;
            ladder.facing = toward;
            ladder.foot = link.points[low] + toward * (radius - kLadderInset);
            ladder.foot.y = link.points[low].y;
            ladder.height = link.points[top].y - link.points[low].y;
            ladders.push_back(ladder);
        }
    }
    return ladders;
}

render::MeshData ladderMesh(f32 height) {
    render::MeshData mesh;
    const Vec2 wood { static_cast<f32>(building::Layer_Timber),
                      static_cast<f32>(building::Layer_Planks) };
    const Vec3 channels { 0.9f, 0.3f, 0.25f };
    const f32 half = 0.3f;  // half the width between the rails
    const f32 rail = 0.045f;
    for (const f32 side : { -half, half }) {
        appendBox(mesh, { side - rail, 0.0f, -rail },
                  { side + rail, height + kRailReach, rail }, wood, channels);
    }
    const f32 spacing = 0.32f;
    for (f32 y = spacing; y < height + 0.05f; y += spacing) {
        appendBox(mesh, { -half, y - 0.025f, -0.025f },
                  { half, y + 0.025f, 0.025f }, wood, channels);
    }
    return mesh;
}

} // namespace dungeon
