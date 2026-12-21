#include "engine/dungeon/BlockMesh.hpp"

#include <cmath>

#include "engine/terrain/Noise.hpp"

namespace dungeon {

namespace {

// The six neighbours of a cell, and for each the face's four corners as
// offsets (in cells) wound to face the air cell.
struct Side {
    i32 dx, dy, dz;
    f32 corners[4][3];
    f32 normal[3]; // toward the air
};
constexpr Side kSides[6] = {
    { 1, 0, 0, { { 1, 0, 0 }, { 1, 1, 0 }, { 1, 1, 1 }, { 1, 0, 1 } },
      { -1, 0, 0 } },
    { -1, 0, 0, { { 0, 0, 1 }, { 0, 1, 1 }, { 0, 1, 0 }, { 0, 0, 0 } },
      { 1, 0, 0 } },
    { 0, 0, 1, { { 1, 0, 1 }, { 1, 1, 1 }, { 0, 1, 1 }, { 0, 0, 1 } },
      { 0, 0, -1 } },
    { 0, 0, -1, { { 0, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 1, 0, 0 } },
      { 0, 0, 1 } },
    { 0, 1, 0, { { 0, 1, 0 }, { 0, 1, 1 }, { 1, 1, 1 }, { 1, 1, 0 } },
      { 0, -1, 0 } },
    { 0, -1, 0, { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 } },
      { 0, 1, 0 } },
};

} // namespace

render::MeshData extractBlockMesh(const DensityFn& density,
                                  const Vec3& chunkMin, const Vec3& chunkMax,
                                  const BlockParams& params) {
    render::MeshData mesh;
    const f32 cx = params.cellXZ;
    const f32 cy = params.cellY;
    // Cells whose centre lies in the chunk, plus one cell of apron to read
    // their neighbours.
    const auto first = [](f32 lo, f32 cell) {
        return static_cast<i32>(std::ceil(lo / cell - 0.5f));
    };
    const i32 x0 = first(chunkMin.x, cx);
    const i32 y0 = first(chunkMin.y, cy);
    const i32 z0 = first(chunkMin.z, cx);
    const i32 x1 = first(chunkMax.x, cx); // exclusive
    const i32 y1 = first(chunkMax.y, cy);
    const i32 z1 = first(chunkMax.z, cx);
    if (x1 <= x0 || y1 <= y0 || z1 <= z0) {
        return mesh;
    }
    const i32 nx = x1 - x0 + 2;
    const i32 ny = y1 - y0 + 2;
    const i32 nz = z1 - z0 + 2;
    vector<u8> air(static_cast<size_t>(nx) * ny * nz);
    const auto at = [&](i32 x, i32 y, i32 z) -> u8& {
        return air[(static_cast<size_t>(z - z0 + 1) * ny +
                    static_cast<size_t>(y - y0 + 1)) *
                       nx +
                   static_cast<size_t>(x - x0 + 1)];
    };
    for (i32 z = z0 - 1; z <= z1; ++z) {
        for (i32 y = y0 - 1; y <= y1; ++y) {
            for (i32 x = x0 - 1; x <= x1; ++x) {
                at(x, y, z) =
                    density({ (static_cast<f32>(x) + 0.5f) * cx,
                              (static_cast<f32>(y) + 0.5f) * cy,
                              (static_cast<f32>(z) + 0.5f) * cx }) < 0.0f
                        ? 1
                        : 0;
            }
        }
    }

    const auto corner = [&](i32 x, i32 y, i32 z) {
        Vec3 p { static_cast<f32>(x) * cx, static_cast<f32>(y) * cy,
                 static_cast<f32>(z) * cx };
        if (params.wear > 0.0f) {
            const Vec3 q = p * 0.9f;
            p += (Vec3 { render::noise::value3(params.seed, q.x, q.y, q.z),
                         render::noise::value3(params.seed ^ 0x51u, q.x, q.y,
                                               q.z),
                         render::noise::value3(params.seed ^ 0xA7u, q.x, q.y,
                                               q.z) } -
                  Vec3 { 0.5f }) *
                 (2.0f * params.wear);
        }
        return p;
    };
    // One quad: the air cell (x, y, z), its side, and how many cells up the
    // face runs (walls merge up their column; floors and ceilings are one
    // cell).
    const auto emit = [&](i32 x, i32 y, i32 z, const Side& side, i32 tall,
                          f32 floorY) {
        const u32 base = static_cast<u32>(mesh.vertices.size());
        const Vec3 normal { side.normal[0], side.normal[1], side.normal[2] };
        for (const auto& c : side.corners) {
            render::MeshVertex v;
            const i32 up = c[1] > 0.5f ? tall : 0;
            v.position = corner(x + static_cast<i32>(c[0]), y + up,
                                z + static_cast<i32>(c[2]));
            v.normal = normal;
            if (side.dy == -1) {
                v.uv = params.floorLayers;
            } else if (side.dy == 1) {
                v.uv = params.ceilingLayers;
            } else {
                // A wall's foot: within a meter of the floor under it.
                v.uv = v.position.y - floorY < 1.0f ? params.footLayers
                                                    : params.wallLayers;
            }
            const f32 patches = render::noise::fbm3(
                params.seed ^ 0xC0104u, v.position * 0.21f, 1.0f, 2, 2.0f,
                0.5f);
            const f32 damp = render::noise::fbm3(params.seed ^ 0xDA3Bu,
                                                 v.position * 0.13f, 1.0f, 2,
                                                 2.0f, 0.5f);
            v.color = { 1.0f, patches, damp };
            mesh.vertices.push_back(v);
        }
        // Wound so the face's own normal is the one it carries.
        const Vec3 geometric = glm::cross(
            mesh.vertices[base + 1].position - mesh.vertices[base].position,
            mesh.vertices[base + 2].position - mesh.vertices[base].position);
        if (glm::dot(geometric, normal) >= 0.0f) {
            mesh.indices.insert(mesh.indices.end(),
                                { base, base + 1, base + 2, base, base + 2,
                                  base + 3 });
        } else {
            mesh.indices.insert(mesh.indices.end(),
                                { base, base + 2, base + 1, base, base + 3,
                                  base + 2 });
        }
    };

    for (i32 z = z0; z < z1; ++z) {
        for (i32 x = x0; x < x1; ++x) {
            // Floors and ceilings: one quad per cell.
            for (i32 y = y0; y < y1; ++y) {
                if (!at(x, y, z)) {
                    continue;
                }
                const f32 here = static_cast<f32>(y) * cy;
                if (!at(x, y - 1, z)) {
                    emit(x, y, z, kSides[5], 1, here);
                }
                if (!at(x, y + 1, z)) {
                    emit(x, y, z, kSides[4], 1, here);
                }
            }
            // Walls: each side merged up its run of cells. A run restarts
            // at every floor of the air column, so a wall's foot is told
            // from the floor it stands on.
            for (i32 s = 0; s < 4; ++s) {
                const Side& side = kSides[s];
                i32 y = y0;
                while (y < y1) {
                    if (!at(x, y, z) || at(x + side.dx, y, z + side.dz)) {
                        ++y;
                        continue;
                    }
                    // The floor under this column of air.
                    i32 floorCell = y;
                    while (floorCell > y0 - 1 && at(x, floorCell - 1, z)) {
                        --floorCell;
                    }
                    const f32 floorY = static_cast<f32>(floorCell) * cy;
                    // The foot and the rest of the wall are two quads: the
                    // layers are per face.
                    const i32 footTop = static_cast<i32>(
                        std::ceil((floorY + 1.0f) / cy));
                    const bool inFoot = y < footTop;
                    i32 end = y;
                    while (end < y1 && at(x, end, z) &&
                           !at(x + side.dx, end, z + side.dz) &&
                           (end < footTop) == inFoot) {
                        ++end;
                    }
                    emit(x, y, z, side, end - y, floorY);
                    y = end;
                }
            }
        }
    }
    return mesh;
}

} // namespace dungeon
