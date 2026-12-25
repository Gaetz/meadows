#pragma once

#include <optional>

#include "engine/core/BakeMailbox.hpp"
#include "engine/core/Defines.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace rhi {
class Device;
}

namespace render {

struct CliffTops; // CliffDressing.hpp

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
// PathField::kCountrySlopeMax), a = the TALUS at the foot of the masoned
// cliffs (CliffTops::talusAt), round the blocks that are there. The ground
// shader deposits the path's materials from it and the grass shrinks its
// blades on it — one field, bilinear-filtered, so
// the border is finer than its 2 m texels. The paths land first, the talus
// with a second bake, once the blocks have settled; it reads them, it never
// builds any.
class TerrainPathMap {
public:
    static constexpr u32 kSize = 2048;
    static constexpr f32 kSpan = 4096.0f;
    static constexpr f32 kStray = kSpan * 0.2f; // m walked before a new bake
    static constexpr f32 kTalusStray = 200.0f;  // ...before a new talus

    PathLook look;

    void create(rhi::Device& device, core::JobSystem& jobs);
    void destroy(rhi::Device& device);

    // Pump a finished bake (upload) + kick a new one when the focus
    // strayed or the published path set changed.
    // `cliffs`: the blocks whose talus is painted, once they have settled,
    // of the set `generation` (VegetationSystem::settledCliffTops).
    using Cliffs = vector<sptr<const CliffTops>>;
    void update(rhi::Device& device, const TerrainParams& params,
                const Vec3& focus, const std::optional<Cliffs>& cliffs,
                u32 generation);

    // {centerX, centerZ, 1/span, what}: 0 nothing baked, 1 the talus alone
    // (no path, or their look is off), 2 the paths as well.
    Vec4 info() const {
        return { center.x, center.y, 1.0f / kSpan,
                 !mailbox.ready()               ? 0.0f
                 : hasPaths && look.enabled ? 2.0f
                                            : 1.0f };
    }
    // Always bindable: a blank texel stands in until the first bake.
    rhi::BindGroupHandle bindGroup() const { return group; }

private:
    struct Baked {
        sptr<const vector<u8>> texels;
        Vec2 center {};
        sptr<const PathField> field;
        bool talus { false }; // the second bake
        u64 gen { 0 };
    };
    void bind(rhi::Device& device, const u8* pixels, u32 size);
    void kickPaths(sptr<const PathField> paths, const Vec2& want);

    core::BakeMailbox<Baked> mailbox;
    // Owning handles; the group is declared last so it releases before
    // the texture/sampler it references.
    rhi::UniqueTexture texture;
    rhi::UniqueSampler sampler;
    rhi::UniqueBindGroup group;
    Vec2 center {};
    sptr<const PathField> bakedField; // the set the texture shows
    bool hasPaths { false };
    // What the second bake paints over.
    sptr<const vector<u8>> pathTexels;
    // Where the talus was last painted, and round which blocks.
    Vec2 talusAt { 1.0e9f };
    u32 talusGeneration { ~0u };
};

} // namespace render
