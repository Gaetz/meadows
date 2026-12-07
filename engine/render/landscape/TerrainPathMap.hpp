#pragma once

#include "engine/core/BakeMailbox.hpp"
#include "engine/core/Defines.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace rhi {
class Device;
}

namespace render {

// The look of a trodden path on the ground (shaders/pathmap.glsl reads
// it through uPathLook / uPathLook2). Live knobs: the render panel's
// "Paths" section.
struct PathLook {
    bool enabled { true };    // off = the ground as if no path existed
    f32 halfWidth { 1.45f };  // m, the bare trodden strip
    f32 vergeWidth { 1.7f };  // m, the worn-grass band beyond it
    f32 stones { 0.65f };     // 0..1, stones gathered along the border
    f32 centreGrass { 0.5f }; // 0..1, the grassy ribbon between the ruts
    f32 edgeWobble { 0.55f }; // m, how far the border wanders
    f32 ruts { 0.5f };        // 0..1, how marked the two wheel tracks are
    f32 grassClear { 1.0f };  // 0..1, how firmly the blades are cleared
    f32 variation { 1.0f };   // 0..1.5, how much it changes along its way
};

// The paths of TerrainParams::paths (PathField) as a texture over the
// camera's surroundings, worker-baked like the TerrainShadeMap: one
// RGBA8 map, r = distance to the nearest centre line (0..1 over
// PathField::kReach), g = the path's presence there (0 at an end .. 1),
// b = the slope of the ground the path was cut in (0..1 over
// PathField::kCountrySlopeMax), a free. The ground shader deposits the
// path's materials from it and the grass shrinks its blades on it — one
// field, bilinear-filtered, so
// the border is finer than its 2 m texels.
class TerrainPathMap {
public:
    static constexpr u32 kSize = 2048;
    static constexpr f32 kSpan = 4096.0f;

    PathLook look;

    void create(rhi::Device& device, core::JobSystem& jobs);
    void destroy(rhi::Device& device);

    // Pump a finished bake (upload) + kick a new one when the focus
    // strayed or the published path set changed.
    void update(rhi::Device& device, const TerrainParams& params,
                const Vec3& focus);

    // {centerX, centerZ, 1/span, valid} — valid only once a bake of a
    // non-empty path set has landed and the look is enabled.
    Vec4 info() const {
        return { center.x, center.y, 1.0f / kSpan,
                 (hasPaths && look.enabled) ? 1.0f : 0.0f };
    }
    // Always bindable: a blank texel stands in until the first bake.
    rhi::BindGroupHandle bindGroup() const { return group; }

private:
    struct Baked {
        vector<u8> texels;
        Vec2 center {};
        sptr<const PathField> field;
        u64 gen { 0 };
    };
    void bind(rhi::Device& device, const u8* pixels, u32 size);

    core::BakeMailbox<Baked> mailbox;
    // Owning handles; the group is declared last so it releases before
    // the texture/sampler it references.
    rhi::UniqueTexture texture;
    rhi::UniqueSampler sampler;
    rhi::UniqueBindGroup group;
    Vec2 center {};
    sptr<const PathField> bakedField; // the set the texture shows
    bool hasPaths { false };
};

} // namespace render
