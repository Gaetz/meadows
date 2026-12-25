#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/render/Frustum.hpp"
#include "engine/core/ChunkStreamer.hpp"
#include "engine/render/landscape/GrassSpecies.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/WatchedPipeline.hpp"

namespace core {
class JobSystem;
}
namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

class ShaderLibrary;
struct CliffTops; // CliffDressing.hpp

// Grass tuning, exposed in the render
// panel's "Grass" category. The RENDER half is live — uploaded into the
// FrameUbo every frame (uGrassShapeInfo/uGrassLodInfo/uGrass*Color) and
// read by GrassSystem::draw()'s density prefix, which MUST stay on the
// same curve as grass.vert's clip.
struct GrassRenderTuning {
    // Over every species' own height and blade width.
    f32 heightScale { 1.0f };
    f32 widthScale { 1.0f };
    f32 detailNear { 12.5f };     // full shading inside (m)...
    f32 detailFar { 25.0f };      // ...the ground's own beyond
    f32 thinStart { 10.0f };      // density LOD: thinning begins (m)
    f32 thinEnd { 70.0f };        // ...bottoms out at farDensity (m)
    f32 farDensity { 0.20f };     // fraction of tufts kept at thinEnd
    f32 widthCompensation { 1.7f }; // far blades widen (same visual mass)
    f32 fadeStart { 140.0f };     // tufts start sinking (m)
    f32 fadeEnd { 190.0f };       // gone — must match draw()'s cull (m)
    f32 turfReach { 34.0f };      // the short sward's own end (m)
    // Tints MULTIPLY the ground's colour baked at each root (one color
    // source with the terrain splat) and the species' own shift of it.
    Vec3 baseTint { 1.0f, 1.0f, 1.0f };
    Vec3 tipTint { 1.0f, 1.0f, 1.0f };
    // Shading knobs (uGrassShadeInfo/uGrassBladeInfo lanes).
    f32 rootShade { 0.5f };     // brightness at the foot of a blade: the
                                //   dark of the sward
    f32 sheen { 0.5f };         // tip sheen strength (sun-facing spec)
    f32 roundness { 0.45f };    // how far a near blade turns the light by
                                //   its own shape (0 = as the ground does)
    f32 brightMin { 0.85f };    // brightness from clump to clump
    f32 brightMax { 1.15f };
};

// The colours of what the climate lays on the green ground
// (terrain_grass.glsl's stages), display space.
enum GrassGroundStage : u32 {
    GrassGroundStage_Dry,
    GrassGroundStage_Turf,
    GrassGroundStage_Meadow,
    GrassGroundStage_Frost,
    GrassGroundStage_Snow,
    GrassGroundStage_Count,
};

// The SCATTER half is baked per chunk on the workers — the panel triggers
// a re-scatter (GrassSystem::regenerate) when one of these moves.
struct GrassScatterTuning {
    f32 spacing { 0.15f };          // meters between tall tufts (in-patch)
    f32 turfSpacing { 0.17f };      // ...between tufts of the short sward
    f32 patchBroadScale { 21.0f };  // broad patch-mask noise period (m)
    f32 patchDetailScale { 6.0f };  // clump detail noise period (m)
    f32 patchThresholdLo { 0.47f }; // mask smoothstep window: below = bare
    f32 patchThresholdHi { 0.60f }; // ...above = heart of a patch
    f32 presenceLo { 0.08f };       // patch -> presence window (rim...)
    f32 presenceHi { 0.40f };       // ...to solid-volume interior
    f32 materialCutoff { 0.72f };   // min grass splat weight to grow
    // Splat tiling (tiles/meter) for the root-albedo bake — NOT a panel
    // knob: WorldRenderer syncs it from the view every frame (a change
    // regenerates, same policy as the other scatter knobs).
    f32 splatUvScale { 0.25f };
    // Macro-tint strength for the same bake (the ONE ground-color source
    // contract: blades inherit the tinted ground). Synced like
    // splatUvScale; a change regenerates.
    f32 tintStrength { 0.3f };
    // Per-variant mean root albedo of the ACTIVE material set (synced
    // from TerrainSystem::grassAlbedoBase — flips with the cooked A/B
    // and regenerates). Display space.
    array<Vec3, 4> rootAlbedoBase { Vec3 { 0.434f, 0.633f, 0.375f },
                                    Vec3 { 0.62f, 0.55f, 0.32f },
                                    Vec3 { 0.42f, 0.29f, 0.15f },
                                    Vec3 { 0.43f, 0.36f, 0.27f } };
    array<Vec3, GrassGroundStage_Count> stageAlbedo {
        Vec3 { 0.62f, 0.55f, 0.34f }, Vec3 { 0.50f, 0.48f, 0.26f },
        Vec3 { 0.56f, 0.52f, 0.26f }, Vec3 { 0.70f, 0.72f, 0.66f },
        Vec3 { 0.93f, 0.95f, 0.97f }
    };
    // Where the subalpine stages start and settle, metres under the snow
    // line (FrameUniforms::heathInfo). Synced like splatUvScale.
    Vec4 heath { 260.0f, 140.0f, 170.0f, 50.0f };
    // What grows (world::buildGrassFlora); null = nothing.
    sptr<const GrassFlora> flora;
    // The region's fields sampled on a coarse ~8 m sub-lattice and bilerped
    // to the corners instead of one regionShadingAt (whose fbm its own
    // header bans from hot paths) per 0.6 m corner — they drift over tens
    // of metres, the lattice cannot show. OFF = exact per-corner reference
    // path (A/B).
    bool coarseTint { true };
};

// Animated grass. A chunk ring around the camera scatters TUFTS on worker
// threads — deterministic (seeded hash per chunk), so revisited meadows are
// identical — and draws each as REAL GEOMETRY: a handful of fine blades,
// curved, tapered and wind-blown in the vertex shader, with an ear, a plume or
// a flower on those that bear one; no alpha test at all. Two tiers: the tall
// grass gathers in patches, the turf is the ground's short sward, near the
// camera only. What grows is the flora's (GrassSpecies.hpp), chosen by the
// climate; how much, the terrain material's. Same streaming skeleton as
// TerrainSystem (queue, budget, eviction, generation).
class GrassSystem {
public:
    static constexpr i32 kViewRadius = 3;  // chunks — fade hides the edge
    static constexpr i32 kEvictRadius = 4;
    // Scatter jobs are budgeted (a border crossing used to dump a whole
    // ring edge of dense scatters on the workers at once — part of the
    // fast-travel stutter; see TerrainSystem): this many per frame on a
    // small machine, more with the workers
    // (ChunkStreamer::requestBudget). Uploads go by frame time.
    static constexpr u32 kMinRequestsPerFrame = 2;

    void create(rhi::Device& device, ShaderLibrary& shaders,
                core::JobSystem& jobSystem);
    void destroy(rhi::Device& device);

    // Streaming pump — main thread, once per frame (top of render).
    // `holdRequests`: keep the ring from scattering (sandbox boot, before
    // the base regions are published — see TerrainSystem::update).
    // `cliffTops(cx, cz)`: the masoned cliffs' blocks as far as they are
    // there (VegetationSystem::cliffTops). Grass never waits for them: it
    // stands on the bare ground first, and a chunk is grown again, the old
    // tufts drawn meanwhile, when its blocks arrive.
    using CliffsAt = std::function<sptr<const CliffTops>(i32 cx, i32 cz)>;
    void update(rhi::Device& device, const TerrainParams& params,
                const Vec3& cameraPos, bool holdRequests,
                const CliffsAt& cliffTops);

    // Drops every chunk (terrain seed changed).
    void regenerate(rhi::Device& device);

    // Drops only these chunks (cx,cz keys) so update() re-scatters them onto
    // the current terrain — the sculpt path. Non-resident chunks are left to
    // finish streaming. Keys share the terrain chunk grid (keyOf).
    void invalidateChunks(rhi::Device& device, const vector<u64>& keys);

    void refreshPipeline(rhi::Device& device, ShaderLibrary& shaders);

    // Records instanced blade draws into the current render pass (opaque —
    // draw with the other opaques, before the sky). Grass receives shadows
    // (shadowBindGroup) but does not cast them. cameraPos drives the
    // metric density LOD: instances are sorted by the keep key grass.vert
    // clips against, so each chunk draws exactly the prefix the shader
    // keeps at its nearest distance (fewer, wider blades far away);
    // chunks are emitted front-to-back for early-z.
    void draw(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup,
              rhi::BindGroupHandle shadowBindGroup, const Vec3& cameraPos,
              const Frustum* frustum = nullptr);

    u32 instanceTotal() const { return instances; }
    // CPU-side geometry counters for the frame's culled+thinned draw
    // (mid-pass GPU timestamps are meaningless on Metal).
    u32 indicesThisFrame() const { return frameIndices; }
    u32 bladesThisFrame() const { return frameBlades; }
    // Nothing of this system is drawn this frame (an interior): the
    // counters say so instead of keeping the last exterior frame's.
    void clearFrameCounters() {
        frameIndices = 0;
        frameBlades = 0;
    }

    // The render panel's "Grass" category writes both; renderTuning is
    // live (FrameUbo + draw()'s prefix), scatterTuning applies on the
    // next regenerate()/re-scatter.
    GrassRenderTuning renderTuning;
    GrassScatterTuning scatterTuning;

    // One scattered tuft: 32 bytes, for a meadow holds millions. Layout
    // mirrors the grass.vert instance attributes.
    struct Instance {
        Vec4 root; // xyz = terrain point, w = height of the tuft (m)
        // Whole numbers under 2^24, exact in a float:
        //   x = the ground's colour there, sRGB, 8 bits a channel;
        //   y = the ground's normal, x then z, 12 bits each;
        //   z = the density keep key, then a jitter, 12 bits each;
        //   w = species (4), bears a head (1), a path is near (1), turf (1),
        //       clump shade (8), lean (8).
        Vec4 packed;
    };

private:
    // A chunk's tufts go tier by tier, cell by cell (kCells per chunk side), each
    // cell sorted by the density-LOD keep key: draw() culls and cuts the
    // prefix per cell, with the cell's own nearest distance. A 64 m
    // chunk is a third of the grass's reach — judged whole, the camera's
    // chunk draws every blade behind the camera at full density.
    static constexpr u32 kCells = 8;
    // The turf's: its richest mesh is only worth drawing a few metres away.
    static constexpr u32 kTurfCells = 8;
    // kept[j] = the cell's blades whose key passes a density of
    // j / kDensitySteps: the prefix for a density is read one step up,
    // a superset of what grass.vert keeps, never a blade short.
    static constexpr u32 kDensitySteps = 32;
    struct Cell {
        u32 first { 0 };
        u32 count { 0 };
        bool turf { false };
        Vec3 lo {}; // the roots
        Vec3 hi {};
        f32 tallest { 0.0f }; // tuft height (m)
        array<u32, kDensitySteps + 1> kept {};
    };
    static u32 cellOf(const Instance& instance, i32 cx, i32 cz);
    // Orders a scattered chunk cell by cell, the key order kept inside
    // each cell (worker side).
    static void sortByCell(vector<Instance>& blades, i32 cx, i32 cz);

    struct Chunk {
        bool resident { false };
        // Invalidated mid-flight (tile published): discard on landing
        // and re-request — same contract as VegetationSystem::Chunk.
        bool stale { false };
        rhi::UniqueBuffer instanceBuffer;
        u32 instanceCount { 0 };
        vector<Cell> cells; // the non-empty ones
        sptr<const CliffTops> cliffs; // what it was grown round
        bool growing { false };       // ...and is being grown again
    };
    struct Draw {
        f32 nearest { 0.0f };
        const Chunk* chunk { nullptr };
        u32 first { 0 };
        u32 count { 0 };
        bool turf { false };
    };
    vector<Draw> drawScratch; // draw()'s list, reused per frame

    // The shared ring mechanics (audit U3-1): map + generation-stamped
    // queue + budgeted request/evict live in core::ChunkStreamer.
    struct Grown {
        vector<Instance> blades;
        sptr<const CliffTops> cliffs;
    };
    core::ChunkStreamer<Chunk, Grown> streamer;
    u32 instances { 0 };
    u32 frameIndices { 0 }; // reset in update(), summed by draw()
    u32 frameBlades { 0 };

    rhi::UniqueBuffer tuftVertexBuffer; // every mesh of TuftMeshes
    rhi::UniqueBuffer tuftIndexBuffer;
    WatchedPipeline pipeline;
};

// Phase census of one chunk's grass scatter (the bench's instrument,
// `cooker scatter-bench --grass`): the corner lattice, the cell pass
// (patch mask, fields, weights, water) and the blade loop, with the
// counts behind them. Null = no timing, no cost.
struct GrassTiming {
    f64 latticeMs { 0.0 };
    f64 cellsMs { 0.0 };  // sampleCell over every cell
    f64 bladesMs { 0.0 }; // scatterCell over the grown cells
    f64 sortMs { 0.0 };
    u64 corners { 0 }; // corners actually sampled (lazy lattice)
    u64 cells { 0 };
    u64 cellsInPatch { 0 }; // presence >= 0.02
    u64 cellsGrown { 0 };   // a CellGround came back
    u64 candidates { 0 };
    u64 blades { 0 };
};

// Pure CPU scatter for one chunk, runs on worker threads. Deterministic:
// the same params, tuning and coords always produce the same tufts. With
// `cliffs`, on the ledges of the chunk's blocks and not inside them.
vector<GrassSystem::Instance> scatterGrass(const TerrainParams& params,
                                           const GrassScatterTuning& tuning,
                                           i32 cx, i32 cz,
                                           GrassTiming* timing = nullptr,
                                           const CliffTops* cliffs = nullptr);

} // namespace render
