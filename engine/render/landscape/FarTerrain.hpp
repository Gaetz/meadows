#pragma once

#include "engine/core/Clock.hpp"
#include "engine/core/Defines.hpp"
#include "engine/assets/MeshData.hpp"
#include "engine/render/landscape/HeightField.hpp"
#include "engine/core/BakeMailbox.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/WatchedPipeline.hpp"

namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

class ShaderLibrary;

// Distant landscape silhouettes (docs/RENDERING.md §3.6): ONE coarse
// worker-baked grid around the camera (span per Config: 18 km inner
// ring, 57.6 km horizon ring), drawn UNDER the
// streamed near terrain — the same height function sampled at ~62 m
// cells, painted through the REAL weight rule with the splat layers'
// mean albedos (the horizon matches the ground), and raised +
// darkened by the shared forestMask so a canopy fringe silhouettes the
// far ridges. The mesh sinks a few meters inside the streaming ring
// (vertex shader) so its coarse sampling never pokes through the exact
// near chunks; applyFog's horizon closure moves out to reach().
class FarTerrain {
public:
    // Tree impostors: one billboard per REAL tree — the vegetation
    // scatter's tree rule replayed chunk by chunk (replayTreeScatter),
    // so each impostor stands where its tree will, sized and yawed like
    // it; the handoff at the ring edge (~880 m) is complementary tree for
    // tree. Past kFullReplay the candidates thin to a stable hash subset
    // (kThinnedKeep by kThinnedBy): the same trees whatever the bake
    // origin, a quarter of the worker's candidates to ground.
    static constexpr f32 kTreeNear = 700.0f;
    static constexpr f32 kFullReplay = 1200.0f;
    static constexpr f32 kThinnedBy = 2600.0f;
    static constexpr f32 kThinnedKeep = 0.25f;

    // One FarTerrain = one camera-centered ring. The defaults are the
    // historical inner ring; the HORIZON outer ring runs the same code
    // at a wider span (see WorldRenderer::farHorizon).
    struct Config {
        f32 span { 18000.0f };  // meters covered (~70 m cells at 256)
        u32 gridN { 256 };      // cells per side
        // Impostor reach (0 = none). far_tree.vert hard-fades at
        // 4200..5200 to match — change both together.
        f32 treeFar { 5200.0f };
        // Constant extra lowering baked into the vertices and NEVER
        // restored: the outer ring rides this far under the inner one
        // so the two never z-fight (invisible at its distances).
        f32 extraSink { 0.0f };
        f32 minTexel { 16.0f }; // heightCoarse footprint for the bake
        const char* probeName { "farTerrain" }; // JobProbe row
    };

    void create(rhi::Device& device, ShaderLibrary& shaders,
                core::JobSystem& jobs, const Config& cfg);
    void destroy(rhi::Device& device);
    void refreshPipeline(rhi::Device& device, ShaderLibrary& shaders);

    // Pump finished bakes + kick a rebake when the camera strays past
    // an eighth of the span or the terrain inputs change.
    // `trees` = the measured real-tree silhouette (VegetationSystem)
    // — impostor size/shape and the canopy raise derive from it.
    // `layerAlbedos` = the semantic layer means
    // (TerrainSystem::layerAlbedoBase) — the far vertices are painted
    // through the REAL weight rule with them, so the horizon matches
    // the streamed ground materials.
    // `field` (nullable): the shared height pyramid — the half-cell
    // grid samples it (L1 where it covers, L2 beyond) instead of the
    // pointwise function; the tree impostors read the half-grid either
    // way. Null = exact path.
    // What the cliffs' blocks add to the steep ground, in the mean: the
    // far vertices of ground at least `slopeMin` steep (1 - normal.y)
    // rise by `height` where the far mesh is the only geometry.
    // 0 = none. A change rebakes.
    struct CliffRaise {
        f32 height { 0.0f };
        f32 slopeMin { 0.357f };
        bool operator==(const CliffRaise&) const = default;
    };
    CliffRaise cliffRaise {};
    void update(rhi::Device& device, const TerrainParams& params,
                const Vec3& focus,
                const VegetationSystem::TreeSilhouette& trees,
                const array<Vec3, 5>& layerAlbedos,
                sptr<const HeightField::Snapshot> field = nullptr);

    // far_tree's push block (mirrors ImpostorPush in the shaders, change
    // both together): info.x = the baked atlas look (0 = analytic
    // discs, the A/B), y = azimuths, z = elevation rings, w = ring step
    // (rad); variants from TreeSilhouette::variants.
    struct ImpostorPush {
        Vec4 info {};
        // Two variants a vector: fit / height, crown start / height.
        array<Vec4, (VegetationSystem::kTreeVariants + 1) / 2> variants {};
        Vec4 horizon {}; // far_horizon.glsl's info; draw() fills it
    };
    // The ring's relief light (far_horizon.glsl): the terrain's horizon
    // in kHorizonAzimuths directions per vertex, baked with the mesh —
    // sun-independent, so the mountains' long shadows follow the hours
    // without a rebake. One two-layer RGBA8 texture (unit 8), bound by
    // draw() at set 2 of both pipelines; the near terrain reads the inner
    // ring's past its own light map (horizonTexture/Info, the stamp moves
    // with every bake).
    rhi::TextureHandle horizonTexture() const { return horizonTex; }
    rhi::SamplerHandle horizonSamplerHandle() const { return horizonSampler; }
    Vec4 horizonInfoBaked() const { return horizonInfo; }
    u32 horizonStamp() const { return horizonGen; }
    static constexpr u32 kHorizonAzimuths = 8;
    static constexpr f32 kHorizonTanMax = 2.0f;
    // `horizons`: kHorizonAzimuths bytes per vertex of the n x n grid of
    // true heights (row-major, z then x), sqrt(tan(elevation) /
    // kHorizonTanMax) over 255.
    static vector<u8> bakeHorizons(const vector<f32>& heights, u32 n,
                                   f32 cell);
    static constexpr u32 kTreeAtlasUnit = 6; // uTreeAtlas (far_tree.frag)
    // Draw in the main opaque pass, AFTER the near opaques (they reject
    // most of its fragments). `cloudMapGroup` at its own slot (the Vulkan rule).
    // `residencyGroup`: the FarResidencyUbo (kFarResidencyUbo) — the
    // resident near chunks the far ground is cut under; 0 = no cut.
    // `treeAtlasGroup`: the impostor atlas (TreeImpostorAtlas) at set 1
    // of the tree pipeline, 0 = none; `impostors`: its push block.
    void draw(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup,
              rhi::BindGroupHandle cloudMapGroup,
              rhi::BindGroupHandle residencyGroup,
              rhi::BindGroupHandle treeAtlasGroup,
              const ImpostorPush& impostors, bool reliefLight = true);

    bool ready() const { return mailbox.ready(); }
    // The horizon-closure distance this mesh supports (conservative:
    // half-span minus the rebake stray).
    f32 reach() const { return config.span * 0.42f; }

    struct TreeInstance {
        Vec4 positionScale; // xyz = ground point, w = tree height (m)
        Vec4 params;        // x = crown seed, y = variant + tint jitter,
                            // z = width ratio (< 0 = conifer),
                            // w = trunk fraction
    };

private:
    struct Baked {
        vector<MeshVertex> vertices;
        vector<TreeInstance> trees;
        vector<u8> horizons; // bakeHorizons
        Vec2 origin { 0.0f }; // the grid's first vertex (m)
        f32 cell { 0.0f };
        u32 vertsN { 0 };
        u32 seed { 0 };
        f32 seaLevel { 0.0f };
        u64 contentStamp { 0 };
        u64 gen { 0 };
    };

    Config config;
    core::BakeMailbox<Baked> mailbox;
    rhi::UniqueBuffer vertexBuffer;
    rhi::UniqueTexture horizonTex;
    u32 horizonGen { 0 };
    rhi::UniqueSampler horizonSampler;
    rhi::UniqueBindGroup horizonGroup;
    Vec4 horizonInfo { 0.0f }; // of the bake being drawn
    rhi::UniqueBuffer indexBuffer;
    rhi::UniqueBuffer treeBuffer;
    WatchedPipeline pipeline;
    WatchedPipeline treePipeline;
    u32 indexCount { 0 };
    u32 treeCount { 0 };
    Vec2 center {};
    u32 bakedSeed { 0 };
    u64 bakedContentStamp { 0 };
    f32 bakedTreeHeight { 0.0f };
    CliffRaise bakedCliffRaise {};
    f32 bakedSeaLevel { 0.0f };
    // Content-stamp coalescing: a publish burst bumps the stamp once
    // per tile — this 18 km bake waits for a second of stamp quiet and
    // fires ONCE per burst (stray/seed/sea stay immediate).
    core::QuietStamp content;
};

} // namespace render
