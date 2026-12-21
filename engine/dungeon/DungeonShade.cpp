#include "engine/dungeon/DungeonStages.hpp"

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

void bakeVertexColors(render::MeshData& mesh, const DensityField& field,
                      u32 seed) {
    Vec3 dirs[kProbeCount];
    probeDirections(dirs);
    const Vec3 baseRock { 0.44f, 0.40f, 0.36f };
    const Vec3 paleRock { 0.55f, 0.52f, 0.46f };
    for (render::MeshVertex& v : mesh.vertices) {
        const f32 strata = render::noise::fbm3(
            seed ^ 0xC0104u, v.position * 0.12f, 1.0f, 2, 2.0f, 0.5f);
        const f32 ao = fieldOcclusion(field, v.position, v.normal, dirs);
        v.color = glm::mix(baseRock, paleRock, strata) * (0.35f + 0.65f * ao);
    }
}

} // namespace dungeon
