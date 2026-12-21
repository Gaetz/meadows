#include "engine/dungeon/DungeonStages.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/DetMath.hpp"
#include "engine/terrain/Noise.hpp"

namespace dungeon {

namespace {

constexpr i32 kProbeCount = 14;

// Fixed probe directions (a hemisphere when mirrored onto a normal): a
// small golden-spiral set, the same for every vertex so bakes replay.
void probeDirections(Vec3 dirs[kProbeCount]) {
    const f32 golden = 2.399963f;
    for (i32 i = 0; i < kProbeCount; ++i) {
        const f32 t = (static_cast<f32>(i) + 0.5f) / kProbeCount;
        const f32 y = 1.0f - 2.0f * t;
        const f32 r = std::sqrt(glm::max(0.0f, 1.0f - y * y));
        const f32 a = golden * static_cast<f32>(i);
        dirs[i] = { r * dmath::cos(a), y, r * dmath::sin(a) };
    }
}

// AO in [0, 1] (1 = open) by probing the field itself around the vertex.
f32 fieldOcclusion(const DensityField& field, const Vec3& pos,
                   const Vec3& normal, const Vec3 dirs[kProbeCount]) {
    i32 open = 0;
    i32 total = 0;
    for (i32 i = 0; i < kProbeCount; ++i) {
        const Vec3 dir = glm::dot(dirs[i], normal) < 0.0f ? -dirs[i] : dirs[i];
        for (const f32 radius : { 0.7f, 1.6f }) {
            ++total;
            open += field.sample(pos + normal * 0.25f + dir * radius) < 0.0f
                        ? 1
                        : 0;
        }
    }
    return static_cast<f32>(open) / static_cast<f32>(total);
}

} // namespace

void occludeMesh(render::MeshData& mesh, const DensityField& field) {
    Vec3 dirs[kProbeCount];
    probeDirections(dirs);
    for (render::MeshVertex& v : mesh.vertices) {
        v.color.r = 0.3f + 0.7f * fieldOcclusion(field, v.position, v.normal,
                                                 dirs);
    }
}

void shadeMesh(render::MeshData& mesh, const DensityField& field,
               const SpaceGraph& space, const ShadeParams& shade, u32 seed) {
    Vec3 dirs[kProbeCount];
    probeDirections(dirs);
    for (render::MeshVertex& v : mesh.vertices) {
        // A floor is one of the plan's exact planes: level. Anything that
        // merely leans — the foot of a wall, a pile of rubble — is wall,
        // or floor texture climbs the walls in teeth.
        const bool floor = v.normal.y > 0.93f;
        v.uv = floor ? Vec2 { static_cast<f32>(shade.floor),
                              static_cast<f32>(shade.floorPatch) }
                     : Vec2 { static_cast<f32>(shade.wall),
                              static_cast<f32>(shade.wallPatch) };
        const f32 ao = fieldOcclusion(field, v.position, v.normal, dirs);
        // Patches follow slow bands through the rock: strata.
        const f32 strata = render::noise::fbm3(
            seed ^ 0xC0104u, v.position * Vec3 { 0.05f, 0.22f, 0.05f }, 1.0f,
            2, 2.0f, 0.5f);
        f32 damp = shade.damp *
                   (0.4f + 0.6f * render::noise::fbm3(seed ^ 0xDA3Bu,
                                                      v.position * 0.09f,
                                                      1.0f, 2, 2.0f, 0.5f));
        for (const Space& flooded : space.spaces) {
            if (flooded.flooded() && v.position.x > flooded.boxMin.x - 4.0f &&
                v.position.x < flooded.boxMax.x + 4.0f &&
                v.position.z > flooded.boxMin.z - 4.0f &&
                v.position.z < flooded.boxMax.z + 4.0f) {
                // Soaked at the water line, drying over three meters up.
                const f32 above = v.position.y - flooded.waterY;
                damp = std::max(damp, 1.0f - glm::clamp(above / 3.0f, 0.0f,
                                                        1.0f));
            }
        }
        v.color = { 0.3f + 0.7f * ao, strata, glm::clamp(damp, 0.0f, 1.0f) };
    }
}

} // namespace dungeon
