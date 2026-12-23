#pragma once

#include <atomic>
#include <memory>

#include "engine/core/BakeMailbox.hpp"
#include "engine/core/Defines.hpp"
#include "engine/render/GpuProbe.hpp"
#include "engine/render/WatchedPipeline.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace core {
class JobSystem;
}
namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

// Which indirect-lighting technique the surface shaders use
// (docs/RENDERING.md). Classic = the flat sky ambient ×
// terrain light map; RadianceCascades = the GI volume (gi.glsl) with
// Classic as its far-field fallback. Runtime-switchable from the render
// panel — a deliberate parallel-technique seam (modding later).
enum class GiTechnique : u32 {
    Classic,
    RadianceCascades,
};

// Every cost-affecting parameter lives HERE and in the UI (the dev
// workflow: quality first, then a perf descent with these knobs — never
// constants). Structural fields recreate the volumes when applied values
// change (the reflectionScale pattern).
struct RcTuning {
    // Structural (recreate):
    i32 resolution { 64 };    // voxels/probes per axis, clips + cascade 0
    f32 fineVoxel { 0.5f };   // meters — interiors / near detail
    f32 coarseVoxel { 2.0f }; // meters — mid-field (span = res × voxel)
    i32 cascadeCount { 5 };   // levels (clamped so the top keeps ≥2 probes)
    // Live (RC is the default look; Classic stays one panel click away
    // and remains the automatic fallback when caps are missing):
    GiTechnique technique { GiTechnique::RadianceCascades };
    f32 intensity { 0.7f };   // indirect strength at apply
    f32 skyFactor { 0.6f };   // sky ambient folded into injected surfaces
                              // (bounce 0.5 returns sky too)
    f32 interval0 { 1.0f };   // cascade-0 interval length (m); reach =
                              // interval0 × (2^count − 1)
    f32 edgeFade { 8.0f };    // meters of blend back to Classic at the
                              // grid border
    // Flat bands between the GI floor and the classic ambient — anchored
    // to the ARTISTIC value (weather, interior, hour), never to a
    // measured scene range (the rejected-adaptive-ramp lesson,
    // docs/RENDERING.md). 0 = smooth, the default — the
    // BotW/Genshin reference keeps ambient un-banded and puts the cel
    // ramp on the direct term.
    f32 bandCount { 0.0f };
    f32 bandAa { 0.3f };      // anti-aliasing width across a band edge
    // RC never drops below this fraction of the classic ambient: kills
    // the dark ring at the apply-grid border and keeps occluded areas
    // readable, while classic ambient stays the artistic base.
    f32 giFloor { 0.7f };
    // Interval extension (§2.3.3 of the paper): levels whose full
    // march is >= 8 steps raymarch a QUARTER of their interval and
    // double it twice by shift+merge (x4 reach per marched step).
    // STRUCTURAL (recreates the scratch ping-pong textures); an
    // approximation — A/B it on the F6 rcBuild line.
    bool intervalExtension { false };
    f32 emitterBoost { 1.0f };  // radiance of the light-source blobs in
                                // the field (0 = surfaces-only, the old
                                // behavior)
    // The splat's share once the clustered DIRECT path lights every
    // surface (docs/RENDERING.md §5.1): a normal light's splat then only
    // represents its bounce — full splat would light the ground twice.
    // rcOnly lights are exempt (the field IS their lighting), and the
    // factor only applies while clustered is on.
    f32 lightSplatBounce { 0.35f };
    // Pipelined GI (docs/RENDERING.md PG2): the chain records at the END
    // of the frame, the frame consumes LAST frame's merged cascade 0 —
    // one frame of latency (invisible: the field is already temporal),
    // and the chain overlaps the composite + the next frame's front.
    bool pipelined { true };
    // Async compute (PG3, needs pipelined + caps().asyncCompute): the
    // chain runs on the second queue, concurrent with the graphics work.
    bool asyncCompute { true };
    // G7a — multi-bounce: surfaces also receive LAST frame's merged GI
    // (one extra bounce per frame, converges geometrically; adds ~a
    // frame of light latency per bounce). 0 = single bounce.
    f32 bounceFeedback { 0.5f };
    // G7b — the penumbra experiment: local lights removed from the
    // DIRECT path (locallights.glsl sees none), living only in the GI —
    // their shadows/penumbras come from the cascades, voxel-resolution.
    bool rcOnlyLights { false };
    i32 updateInterval { 1 }; // inject every N frames (1 = every frame)
    // Camera drift (fraction of the tile span) before the CPU terrain
    // tile rebakes. The tile bake is the dominant CPU worker cost while
    // moving (55% of a walk, docs/archive/chantiers/CPU-PERF.md); the old tile keeps
    // applying while the fresh one bakes, so a larger drift only lets
    // the GI ground sample lag the camera by that many meters.
    f32 tileRebakeDrift { 0.25f };
    // Tile normals from a wide ±2-texel stencil over the bake's own
    // height grid instead of 4 analytic height() per texel (4/5 of the
    // tile's sampling, ~÷4 on the bake). Per-facet texel differences
    // BANDED the grazing-sun bounce once; the wide smooth stencil was
    // A/B-validated indistinguishable from the analytic normals
    // (docs/archive/chantiers/CPU-PERF.md) — OFF remains the exact reference path.
    bool gridNormals { true };
    i32 debugView { 0 };      // 0 off, 1 fine clip, 2 coarse clip,
                              // 3 merged cascade-0 irradiance
};

// One world-space occluder/emitter BOX for the injection (G3): props,
// kit modules, NPCs — built by the renderer from the snapshot (the
// engine never sees the game's caches). v1 boxes occlude as their AABB
// (assumed stylized; real triangles are a later brick).
struct RcBox {
    Vec4 boundsMin;      // xyz; w = opacity (1 = solid, <1 = the interval
                         //     march filters through — tree canopies)
    Vec4 boundsMax;      // xyz; w unused
    Vec4 albedoEmissive; // rgb = albedo proxy, a = emissive multiplier
};

// A local light splatted into the volume (G3): torches, lamps, spells.
struct RcLight {
    Vec4 positionRadius; // xyz = world position, w = radius (m)
    Vec4 color;          // rgb premultiplied by intensity; w unused
};

// Radiance cascades GI — G2 scope: the camera-centered voxel CLIPMAP
// (2 levels) fed by an analytic terrain height/albedo tile (worker-baked,
// the TerrainLightMap pattern — patch/sculpt-aware since terrain::height
// runs on the CPU) + per-voxel sun via the CSM, re-injected in compute
// every frame (single-shot: fully dynamic, zero invalidation). Cascades
// (G4), merge (G5) and the gi.glsl apply (G6) build on these volumes.
class RadianceCascades {
public:
    static constexpr u32 kTileSize = 256; // height/albedo bake tile (texels)
    static constexpr u32 kMaxBoxes = 256; // per-frame injected AABBs (G3)
    // The GI takes the 24 NEAREST of the scene's (larger, importance-
    // selected) light budget — its fine window is ~32 m, distant lights
    // never reach it (docs/RENDERING.md §5.1).
    static constexpr u32 kMaxLights = 24;

    // Macro-tint strength of the terrain look, synced from the view by
    // WorldRenderer: the baked albedo tile must bounce the tinted ground.
    f32 terrainTintStrength { 0.3f };

    void create(rhi::Device& device, ShaderLibrary& shaders,
                core::JobSystem& jobs);
    void destroy(rhi::Device& device);
    void refreshPipelines(rhi::Device& device, ShaderLibrary& shaders);

    // Call BEFORE composing the frame UBO: decides whether this frame
    // re-injects (updateInterval) and, if so, snaps the clip origins the
    // frame will use — giGridInfo() then matches the volume content the
    // apply samples (composing with LAST frame's origin displaced light
    // opposite to the camera motion for a frame).
    void prepare(const Vec3& cameraPos);

    // Main thread, once per frame, OUTSIDE any render pass (compute):
    // pumps the tile bake, recreates volumes on knob changes, uploads the
    // RC UBO and dispatches the injection. Requires the frame UBO already
    // uploaded and the CSM rendered (the inject samples uShadowMap).
    // `terrainLightGroup` may be null (far-sun falls back to the CSM only).
    // `bakeTerrain` = false (interiors) keeps the "no terrain" placeholder
    // tile — the kit boxes and lights carry the room.
    void update(rhi::Device& device, rhi::CommandBuffer& cmd,
                const TerrainParams& params, const Vec3& cameraPos,
                const vector<RcBox>& boxes, const vector<RcLight>& lights,
                bool bakeTerrain, rhi::BindGroupHandle frameBindGroup,
                rhi::BindGroupHandle shadowBindGroup,
                rhi::BindGroupHandle terrainLightGroup,
                rhi::Device* probeDevice = nullptr,
                GpuProbe* probe = nullptr);

    // Fullscreen raymarch of the selected clip volume (tuning.debugView),
    // recorded INSIDE the composite pass, after the tonemap draw.
    void drawDebug(rhi::CommandBuffer& cmd,
                   rhi::BindGroupHandle frameBindGroup);

    bool ready() const { return tileUploaded && clipFine.id() != 0; }

    // --- G6 apply: what the surface shaders consume ----------------------
    // The merged cascade-0 sampler (binding 11), bound once per main pass.
    rhi::BindGroupHandle applyGroup() const { return applyGroup_; }
    // uGiInfo — technique forced to Classic until the volumes are live.
    Vec4 giInfo() const {
        const bool active = tuning.technique == GiTechnique::RadianceCascades
                            && ready() && !levels.empty();
        return { active ? 1.0f : 0.0f, tuning.intensity, tuning.edgeFade,
                 static_cast<f32>(appliedResolution) };
    }
    // uGiGridInfo — the origin of the cascade CONTENT this frame reads.
    // The chain records at frame END (pipelined N−1): a frame always
    // samples the PREVIOUS inject, so the UBO must carry that inject's
    // origin. Publishing this frame's snap (lastFineOrigin) shifted the
    // whole sampled field by one voxel for one frame on every camera
    // step — the "GI blinks while walking" bug. Before the first inject
    // (fresh volumes) fall back to the snap; giInfo()'s ready gate makes
    // that window a boot-only glitch.
    Vec4 giGridInfo() const {
        return havePrev ? Vec4 { prevFineOrigin, prevFineSpacing }
                        : Vec4 { lastFineOrigin, appliedFineVoxel };
    }

    RcTuning tuning;

private:
    void createVolumes(rhi::Device& device);
    // Rebinds ONLY the groups referencing the tile textures (per-level
    // build + inject) — a tile landing keeps the cascade radiance.
    void rebuildTileGroups(rhi::Device& device);
    void makePlaceholderTile(rhi::Device& device); // "no terrain" (interiors)
    void pumpTileBake(rhi::Device& device, const TerrainParams& params,
                      const Vec3& cameraPos);

    struct BakedTile {
        vector<f32> height; // kTileSize², meters
        vector<u8> normal;  // kTileSize², RGBA8, rg = analytic (nx, nz)
                            //   in [-1,1]->[0,1] — smooth; deriving
                            //   from the bilinear height FACETS per
                            //   texel (sunset bands along slopes)
        vector<u8> albedo;  // kTileSize², RGBA8 (a unused)
        Vec2 center {};
        u64 gen { 0 };
    };
    // Everything the tile bake reads, copied on the main thread when the
    // bake is kicked: the worker owns its inputs and never touches `this`.
    struct TileInputs {
        TerrainParams params;
        Vec2 focus {};             // tile center (world XZ)
        f32 span { 0.0f };         // meters covered by kTileSize texels
        f32 tintStrength { 0.0f }; // macro tint folded into the albedo
        bool gridNormals { false };
    };
    // The worker: analytic height / normal / albedo of one tile, headless
    // (no GPU, no member access — testable on its own). Polls `stop` per
    // row; a stopped bake returns a partial tile the mailbox drops.
    static BakedTile bakeTile(const TileInputs& in,
                              const std::atomic<bool>& stop);

    // Snaps this frame's clip origins and per-cascade lattice origins
    // around the camera from the APPLIED structural knobs (see
    // cascadeOrigins below). prepare() calls it on inject frames; update()
    // re-calls it right after a volume recreate.
    void snapOrigins(const Vec3& cameraPos);

    // update()'s stages, in recording order. All record on `cmd` (the
    // async-compute buffer when routed there, the frame buffer otherwise).
    void logApplyState();
    void uploadUniforms(rhi::Device& device, u32 res,
                        const vector<RcBox>& boxes,
                        const vector<RcLight>& lights);
    void recordInject(rhi::CommandBuffer& cmd, u32 res, bool onAsyncQueue,
                      rhi::BindGroupHandle frameBindGroup,
                      rhi::BindGroupHandle shadowBindGroup,
                      rhi::BindGroupHandle terrainLightGroup,
                      rhi::Device* probeDevice, GpuProbe* probe);
    void recordBuild(rhi::CommandBuffer& cmd,
                     rhi::BindGroupHandle frameBindGroup,
                     rhi::Device* probeDevice, GpuProbe* probe);
    void recordExtend(rhi::CommandBuffer& cmd,
                      rhi::BindGroupHandle frameBindGroup,
                      rhi::Device* probeDevice, GpuProbe* probe);
    void recordMerge(rhi::CommandBuffer& cmd,
                     rhi::BindGroupHandle frameBindGroup,
                     rhi::Device* probeDevice, GpuProbe* probe);
    void recordProbe(rhi::Device& device, rhi::CommandBuffer& cmd,
                     rhi::BindGroupHandle frameBindGroup);
    // Push-constant block of the per-cascade passes (defined in the .cpp,
    // the std140 mirror of RcCascadeUbo).
    struct CascadeUniforms;
    CascadeUniforms levelUniforms(size_t i, f32 flagB) const;
    // Interval-extension eligibility of level i at this frame's knobs.
    bool extendedLevel(size_t i) const;

    core::JobSystem* jobs { nullptr };
    core::BakeMailbox<BakedTile> tiles;
    rhi::UniqueTexture heightTex;  // R32F — GPU-side terrain height
    rhi::UniqueTexture normalTex;  // RGBA8 — analytic surface normal xz
    rhi::UniqueTexture albedoTex;  // RGBA8 — material proxy colors
    rhi::UniqueSampler tileSampler;
    rhi::UniqueSampler volumeSampler;
    Vec2 tileCenter {};
    f32 tileSpan { 0.0f };
    // Macro-tint strength of the LAST baked tile — the GI must bounce the
    // tinted ground (an ocher canyon bounces ocher). WorldRenderer syncs
    // the live value below; a change re-bakes the tile.
    f32 bakedTintStrength { -1.0f };
    bool bakedGridNormals { false };
    // A tile is on the GPU: a landed bake or the placeholder.
    bool tileUploaded { false };
    bool tileIsPlaceholder { true }; // "no terrain" tile (interiors/boot)

    rhi::UniqueTexture clipFine;   // res³ RGBA16F: rgb radiance, a occupancy
    rhi::UniqueTexture clipCoarse;
    rhi::UniqueBuffer rcUbo;
    rhi::UniqueBuffer boxBuffer;   // G3: SSBO of RcBox, kMaxBoxes
    rhi::UniqueBindGroup injectGroup;
    rhi::UniqueBindGroup debugGroup;
    // Compute chain + debug view; each pipeline hot-reloads its own
    // program through refreshPipelines().
    WatchedPipeline injectPipeline;
    WatchedPipeline debugPipeline;
    WatchedPipeline buildPipeline;  // G4
    WatchedPipeline mergePipeline;  // G5
    WatchedPipeline extendPipeline; // G7c

    // G4/G5: one texture + one build group per cascade; merge groups pair
    // level i (image) with level i+1 (sampled src). Level layouts per
    // docs/RENDERING.md §2.2 (c0 dir-major, c1+ dir-tiled).
    struct CascadeLevel {
        rhi::UniqueTexture texture;
        rhi::UniqueBindGroup buildGroup;
        rhi::UniqueBindGroup mergeGroup;
        u32 probes { 0 };  // per axis
        u32 dirsW { 0 };   // octahedral direction grid
        u32 dirsH { 0 };
        u32 width { 0 };   // texture dims
        u32 height { 0 };
        u32 depth { 0 };
        // G7c: extension ping-pong (texture -> scratch -> texture).
        bool extended { false }; // full march >= 8 steps at these knobs
        rhi::UniqueTexture scratch;
        rhi::UniqueBindGroup extendToScratch;
        rhi::UniqueBindGroup extendToTexture;
    };
    vector<CascadeLevel> levels;
    i32 appliedCascadeCount { 0 };
    bool appliedExtension { false };
    rhi::UniqueBindGroup applyGroup_; // G6: cascade 0 at binding 11
    Vec3 lastFineOrigin { 0.0f };     // this frame's grid origin (prepare)
    Vec3 lastCoarseOrigin { 0.0f };
    // Per-cascade probe-lattice origins, EACH snapped to its own
    // spacing (fineVoxel·2^i) so recenters land every level's probes
    // back on a world-fixed lattice: a shared fine-granular origin
    // translated the upper cascades by fractions of their spacing —
    // the "GI ripple while moving" artifact. [0] == lastFineOrigin
    // (the fine window keeps its smooth 0.5 m creep, so the apply's
    // border fade stays progressive).
    array<Vec3, 8> cascadeOrigins {};
    bool injectThisFrame { true };    // prepare()'s updateInterval verdict
    // G7a: where LAST inject's merged cascade 0 lives (bounce feedback);
    // false until one full inject+merge exists (fresh textures = garbage).
    Vec3 prevFineOrigin { 0.0f };
    f32 prevFineSpacing { 0.0f };
    bool havePrev { false };
    // GI health probe (rc_probe.comp): one-shot readback of the merged
    // cascade 0, logged at boot.
    WatchedPipeline probePipeline;
    rhi::UniqueBuffer probeBuffer;
    rhi::UniqueBindGroup probeGroup;
    bool probeLogged { false };
    u32 probeFrame { 0 };
    // Pipeline value trace (update() logs apply-state flips + knob moves).
    bool lastLoggedActive { false };
    f32 lastLoggedIntensity { -1.0f };
    f32 lastLoggedSkyFactor { -1.0f };
    f32 lastLoggedFloor { -1.0f };
    u32 knobLogThrottle { 0 };

    // Applied structural knobs (recreate when the tuning diverges).
    i32 appliedResolution { 0 };
    f32 appliedFineVoxel { 0.0f };
    f32 appliedCoarseVoxel { 0.0f };
    u32 frameCounter { 0 };
};

} // namespace render
