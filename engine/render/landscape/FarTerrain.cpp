#include "engine/render/landscape/FarTerrain.hpp"

#include <chrono>
#include <cmath>

#include "engine/core/Hash.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/render/MeshVertexLayout.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/terrain/PathField.hpp"
#include "engine/render/PipelinePresets.hpp"

namespace render {

namespace {
constexpr const char* kFarTerrainShader = "far_terrain";
constexpr const char* kFarTreeShader = "far_tree";
constexpr Vec3 kForestTint { 0.14f, 0.23f, 0.11f };
// Lakes and rivers past the far-water sheets' 9 km collection are
// PAINTED into the vertex colors — a sheet at those distances is under
// the pixel, the tint is what reads.
constexpr Vec3 kFarWaterTint { 0.10f, 0.16f, 0.18f };
} // namespace

void FarTerrain::create(rhi::Device& device, ShaderLibrary& shaders,
                        core::JobSystem& jobSystem, const Config& cfg) {
    config = cfg;
    mailbox.create(jobSystem, config.probeName);
    // Two rings share the shaders; load() is idempotent on a live program.
    shaders.load(kFarTerrainShader,
                 { render::kFrameUbo, render::kFarResidencyUbo },
                 { { "uCloudMap", 2 },
                   { "uTerrainLight", 7 },
                   { "uFarHorizon", 8 } });
    shaders.load(kFarTreeShader, { render::kFrameUbo },
                 { { "uCloudMap", 2 },
                   { "uTreeAtlas", kTreeAtlasUnit },
                   { "uTerrainLight", 7 },
                   { "uFarHorizon", 8 } });
    // The grid topology never changes — one static index buffer.
    const u32 gridN = config.gridN;
    vector<u32> indices;
    indices.reserve(static_cast<size_t>(gridN) * gridN * 6);
    for (u32 row = 0; row < gridN; ++row) {
        for (u32 col = 0; col < gridN; ++col) {
            const u32 a = row * (gridN + 1) + col;
            const u32 b = a + 1;
            const u32 c = a + (gridN + 1);
            const u32 d = c + 1;
            indices.insert(indices.end(), { a, c, b, b, c, d });
        }
    }
    indexCount = static_cast<u32>(indices.size());
    indexBuffer = { device, device.createBuffer(
        { .usage = rhi::BufferUsage::Index,
          .size = indices.size() * sizeof(u32) },
        indices.data()) };
    refreshPipeline(device, shaders);
}

void FarTerrain::destroy(rhi::Device& device) {
    (void)device;
    // Orphan in-flight bakes: the mailbox generation must keep moving
    // ACROSS the reset (a fresh mailbox would restart it at zero). The
    // config survives too — it is identity, not state.
    core::BakeMailbox<Baked> saved = std::move(mailbox);
    saved.reset();
    const Config savedConfig = config;
    *this = FarTerrain {};
    config = savedConfig;
    mailbox = std::move(saved);
}

void FarTerrain::refreshPipeline(rhi::Device& device,
                                 ShaderLibrary& shaders) {
    pipeline.ensure(device, shaders, [&] {
        return device.createPipeline(
            { .shader = shaders.get(kFarTerrainShader),
              .vertexBuffers = { meshVertexLayout() },
              .depth = render::kDepthOpaque,
              .cull = rhi::CullMode::Back,
              .pushConstantSize = sizeof(Vec4) }); // uFarHorizonInfo
    });
    // Impostor quads: corners from the vertex index, one instance
    // stream (the vegetation Instance layout) — no cull, a cylindrical
    // billboard's winding flips with the view side.
    treePipeline.ensure(device, shaders, [&] {
        return device.createPipeline(
            { .shader = shaders.get(kFarTreeShader),
              .vertexBuffers =
                  { { .stride = sizeof(TreeInstance),
                      .stepMode = rhi::VertexStepMode::Instance,
                      .attributes =
                          { { .location = 0,
                              .format = rhi::VertexFormat::F32x4,
                              .offset =
                                  offsetof(TreeInstance, positionScale) },
                            { .location = 1,
                              .format = rhi::VertexFormat::F32x4,
                              .offset = offsetof(TreeInstance, params) } } } },
              .depth = render::kDepthOpaque,
              .cull = rhi::CullMode::None,
              .pushConstantSize = sizeof(ImpostorPush) });
    });
}

void FarTerrain::update(rhi::Device& device, const TerrainParams& params,
                        const Vec3& focus,
                        const VegetationSystem::TreeSilhouette& trees,
                        const array<Vec3, 5>& layerAlbedos,
                        sptr<const HeightField::Snapshot> field) {
    mailbox.drain([&](Baked& done) {
        vertexBuffer = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Vertex,
              .size = done.vertices.size() * sizeof(MeshVertex) },
            done.vertices.data()) };
        if (!done.horizons.empty()) {
            // One texture, two layers of 4 azimuths, layer-major.
            const size_t texels =
                static_cast<size_t>(done.vertsN) * done.vertsN;
            if (horizonSampler.id() == 0) {
                horizonSampler = { device, device.createSampler({}) };
            }
            vector<u8> pixels(texels * kHorizonAzimuths);
            for (size_t i = 0; i < texels; ++i) {
                for (u32 k = 0; k < kHorizonAzimuths; ++k) {
                    pixels[((k / 4) * texels + i) * 4 + (k % 4)] =
                        done.horizons[i * kHorizonAzimuths + k];
                }
            }
            horizonTex = { device, device.createTexture(
                { .width = done.vertsN,
                  .height = done.vertsN,
                  .arrayLayers = 2,
                  .format = rhi::TextureFormat::RGBA8,
                  .filter = rhi::FilterMode::Linear },
                pixels.data()) };
            horizonGroup = { device, device.createBindGroup(
                { .entries = { { .binding = 8,
                                 .texture = horizonTex,
                                 .sampler = horizonSampler } } }) };
            ++horizonGen;
            horizonInfo = { done.origin.x, done.origin.y, 1.0f / done.cell,
                            1.0f / static_cast<f32>(done.vertsN) };
        }
        treeCount = static_cast<u32>(done.trees.size());
        treeBuffer = treeCount != 0
                         ? rhi::UniqueBuffer { device,
                                               device.createBuffer(
                                                   { .usage = rhi::BufferUsage::Vertex,
                                                     .size = done.trees.size() *
                                                             sizeof(TreeInstance) },
                                                   done.trees.data()) }
                         : rhi::UniqueBuffer {};
        bakedSeed = done.seed;
        bakedContentStamp = done.contentStamp;
        bakedSeaLevel = done.seaLevel;
    });
    if (mailbox.busy()) {
        return;
    }
    const Vec2 camXz { focus.x, focus.z };
    const bool contentSettled = content.settled(params.contentStamp, 1.0);
    const bool stale = mailbox.strayed(center, camXz, config.span * 0.08f) ||
                       bakedSeed != params.seed ||
                       bakedSeaLevel != params.seaLevel ||
                       (bakedContentStamp != params.contentStamp &&
                        contentSettled) ||
                       std::abs(bakedTreeHeight - trees.height) > 0.5f ||
                       !(bakedCliffRaise == cliffRaise);
    if (!stale) {
        return;
    }
    const f32 kCell = config.span / static_cast<f32>(config.gridN);
    const Vec2 want = glm::floor(camXz / kCell) * kCell;
    center = want; // draw follows the request; the bake lands async
    bakedTreeHeight = trees.height;
    bakedCliffRaise = cliffRaise;
    mailbox.kick([params, want, trees, layerAlbedos, raise = cliffRaise,
                  cfg = config,
                  field = std::move(field)](
                     Baked& baked, const std::atomic<bool>& stop) {
        using Clock = std::chrono::steady_clock;
        const auto tBake = Clock::now();
        const auto msSince = [](Clock::time_point t) {
            return std::chrono::duration<f64, std::milli>(Clock::now() - t)
                .count();
        };
        f64 halfMs = 0.0, vertexMs = 0.0, treeMs = 0.0;
        u64 treeChunks = 0, treeGrounded = 0;
        // Phase census at the end of the bake (docs/archive/chantiers/CPU-PERF.md Z3d).
        struct Census {
            const char* name;
            f64* half;
            f64* vertices;
            f64* trees;
            u64* chunks;
            u64* grounded;
            Clock::time_point start;
            const vector<TreeInstance>* emitted;
            ~Census() {
                LOG_INFO("far terrain bake ({}): half-grid {:.0f} ms | "
                         "vertices {:.0f} ms | trees {:.0f} ms ({} chunks, "
                         "{} candidates grounded, {} impostors) | total "
                         "{:.0f} ms",
                         name, *half, *vertices, *trees, *chunks, *grounded,
                         emitted->size(),
                         std::chrono::duration<f64, std::milli>(
                             Clock::now() - start)
                             .count());
            }
        } census { cfg.probeName, &halfMs,    &vertexMs,    &treeMs,
                   &treeChunks,   &treeGrounded, tBake,     &baked.trees };
        const u32 kGridN = cfg.gridN;
        const f32 kSpan = cfg.span;
        const u32 kVertsN = kGridN + 1;
        const f32 cell = kSpan / static_cast<f32>(kGridN);
        const f32 originX = want.x - kSpan * 0.5f;
        const f32 originZ = want.y - kSpan * 0.5f;
        baked.seed = params.seed;
        baked.seaLevel = params.seaLevel;
        baked.contentStamp = params.contentStamp;
        // Heights on a HALF-CELL grid: the vertex takes the MIN over its
        // quad support so the 62 m linear interpolation can never rise
        // above the fine terrain (a fixed sink cannot — on a slope the
        // interpolation overshoot exceeds any constant, and the forest
        // canopy raise ate most of it: the poke-through triangles). The
        // vertex ALSO remembers what it gave up (true-height delta +
        // canopy raise) in uv.x; the shader restores it beyond the
        // streaming ring, where the far mesh is the only geometry and
        // the crests must keep their true silhouettes.
        const u32 kHalfN = kGridN * 2 + 1;
        vector<f32> halfHeights(static_cast<size_t>(kHalfN) * kHalfN);
        for (u32 row = 0; row < kHalfN; ++row) {
            if (stop.load(std::memory_order_relaxed)) {
                return; // shutdown: the mailbox drops the partial bake
            }
            for (u32 col = 0; col < kHalfN; ++col) {
                const f32 x =
                    originX + static_cast<f32>(col) * cell * 0.5f;
                const f32 z =
                    originZ + static_cast<f32>(row) * cell * 0.5f;
                // Shared pyramid at the ring's own footprint (inner:
                // L1/L2, horizon ring: L3); exact function without a
                // snapshot. The impostor pass reads this half-grid
                // either way.
                halfHeights[static_cast<size_t>(row) * kHalfN + col] =
                    field ? field->heightCoarse(x, z, cfg.minTexel)
                          : terrain::height(params, x, z);
            }
        }
        const auto halfAt = [&](i32 row, i32 col) {
            row = glm::clamp(row, 0, static_cast<i32>(kHalfN) - 1);
            col = glm::clamp(col, 0, static_cast<i32>(kHalfN) - 1);
            return halfHeights[static_cast<size_t>(row) * kHalfN + col];
        };
        const auto minAt = [&](i32 row, i32 col) {
            f32 h = 1e9f;
            for (i32 dr = -2; dr <= 2; ++dr) {
                for (i32 dc = -2; dc <= 2; ++dc) {
                    h = glm::min(h, halfAt(row * 2 + dr, col * 2 + dc));
                }
            }
            return h;
        };
        vector<f32> heights(static_cast<size_t>(kVertsN) * kVertsN);
        for (u32 row = 0; row < kVertsN; ++row) {
            for (u32 col = 0; col < kVertsN; ++col) {
                heights[static_cast<size_t>(row) * kVertsN + col] =
                    minAt(static_cast<i32>(row), static_cast<i32>(col));
            }
        }
        halfMs = msSince(tBake);
        const auto tVertices = Clock::now();
        const auto heightAt = [&](i32 row, i32 col) {
            row = glm::clamp(row, 0, static_cast<i32>(kGridN));
            col = glm::clamp(col, 0, static_cast<i32>(kGridN));
            return heights[static_cast<size_t>(row) * kVertsN + col];
        };
        baked.vertices.resize(heights.size());
        for (u32 row = 0; row < kVertsN; ++row) {
            if (stop.load(std::memory_order_relaxed)) {
                return; // shutdown: the mailbox drops the partial bake
            }
            for (u32 col = 0; col < kVertsN; ++col) {
                const f32 x = originX + static_cast<f32>(col) * cell;
                const f32 z = originZ + static_cast<f32>(row) * cell;
                const f32 h = heightAt(row, col);
                const f32 trueH = halfAt(static_cast<i32>(row) * 2,
                                         static_cast<i32>(col) * 2);
                const Vec3 n = glm::normalize(Vec3 {
                    heightAt(row, col - 1) - heightAt(row, col + 1),
                    2.0f * cell,
                    heightAt(row - 1, col) - heightAt(row + 1, col) });
                // The shared forest mask + the real scatter's gates:
                // the fringe rises and darkens exactly where the true
                // trees grow, continuing them past the vegetation ring.
                f32 forest = forestAt(params, x, z);
                const f32 slope = 1.0f - n.y;
                const f32 line = terrain::treeLine(params);
                // Same fade as the real scatter: the fringe thins out
                // over the last band below the treeline.
                forest *=
                    1.0f - glm::smoothstep(0.82f * line, line, trueH);
                const bool underWater =
                    trueH < params.seaLevel + 3.0f ||
                    terrain::underLocalWater(params, x, z, trueH,
                                             1.0f) ||
                    terrain::underLocalWater(params, x, z,
                                             trueH - 16.0f, 1.0f);
                if (underWater || slope > 0.3f) {
                    forest = 0.0f; // no canopy raise/tint on water
                }
                // The REAL weight rule paints the far vertex with the
                // splat layers' mean albedos — biome snow line, scree
                // aprons and beach rules included: the horizon is the
                // same world as the streamed ground.
                const terrain::MaterialWeights mw =
                    terrain::materialWeightsAt(params, x, z, trueH, n);
                const f32 total = glm::max(mw.grass + mw.rock + mw.snow +
                                               mw.sand + mw.cliff,
                                           1.0e-4f);
                Vec3 color = (layerAlbedos[0] * mw.grass +
                              layerAlbedos[1] * mw.rock +
                              layerAlbedos[2] * mw.snow +
                              layerAlbedos[3] * mw.sand +
                              layerAlbedos[4] * mw.cliff) /
                             total;
                color = glm::mix(color, kForestTint, forest * 0.85f);
                // Water past the far-water sheets' collection reads as
                // vertex tint (under the sheets where they exist — the
                // mesh sits below everything).
                if (underWater && trueH >= params.seaLevel + 3.0f) {
                    color = glm::mix(color, kFarWaterTint, 0.85f);
                }
                // Canopy mass = ~60% of the measured tree height (the
                // impostor crowns emerge above it) — applied by the
                // shader beyond the ring, with the true-height delta.
                // extraSink lowers the ring for good (never restored):
                // its z-separation from the ring above.
                baked.vertices[static_cast<size_t>(row) * kVertsN + col] =
                    MeshVertex { { x, h - cfg.extraSink, z },
                                 n,
                                 { (trueH - h) +
                                       forest * (trees.height * 0.6f) +
                                       (underWater
                                            ? 0.0f
                                            : raise.height *
                                                  glm::smoothstep(
                                                      raise.slopeMin * 0.5f,
                                                      raise.slopeMin,
                                                      slope)),
                                   0.0f },
                                 color };
            }
        }
        {
            vector<f32> trueHeights(heights.size());
            for (u32 row = 0; row < kVertsN; ++row) {
                for (u32 col = 0; col < kVertsN; ++col) {
                    trueHeights[static_cast<size_t>(row) * kVertsN + col] =
                        halfAt(static_cast<i32>(row) * 2,
                               static_cast<i32>(col) * 2);
                }
            }
            baked.horizons = bakeHorizons(trueHeights, kVertsN, cell);
            baked.origin = { originX, originZ };
            baked.cell = cell;
            baked.vertsN = kVertsN;
        }
        vertexMs = msSince(tVertices);
        // Tree impostors: the real scatter's mask and gates, ~3.5x the
        // real spacing (silhouettes, not a forest sim), over the ring
        // where they can ever be visible. The horizon ring opts out
        // (treeFar 0): past 5 km the canopy raise + forest tint ARE
        // the trees.
        if (cfg.treeFar <= 0.0f) {
            return;
        }
        const auto tTrees = Clock::now();
        const f32 kTreeFar = cfg.treeFar;
        // Grid grounding: bilinear height and a central-difference
        // slope from the bake's own half-grid (35 m) — the whole
        // impostor band sits inside its span. Sub-texel placement
        // shifts vs the analytic function; the 0.3-slope gate at
        // billboard range does not care.
        const f32 halfStep = cell * 0.5f;
        const auto gridHeight = [&](f32 wx, f32 wz) {
            const f32 u = (wx - originX) / halfStep;
            const f32 v = (wz - originZ) / halfStep;
            const i32 c0 = static_cast<i32>(std::floor(u));
            const i32 r0 = static_cast<i32>(std::floor(v));
            const f32 tu = u - std::floor(u);
            const f32 tv = v - std::floor(v);
            const f32 a = glm::mix(halfAt(r0, c0), halfAt(r0, c0 + 1), tu);
            const f32 b = glm::mix(halfAt(r0 + 1, c0),
                                   halfAt(r0 + 1, c0 + 1), tu);
            return glm::mix(a, b, tv);
        };
        const auto gridSlope = [&](f32 wx, f32 wz) {
            const f32 hl = gridHeight(wx - halfStep, wz);
            const f32 hr = gridHeight(wx + halfStep, wz);
            const f32 hd = gridHeight(wx, wz - halfStep);
            const f32 hu = gridHeight(wx, wz + halfStep);
            const f32 ny =
                2.0f * halfStep /
                std::sqrt((hl - hr) * (hl - hr) +
                          4.0f * halfStep * halfStep + (hd - hu) * (hd - hu));
            return 1.0f - ny;
        };
        const auto ground = [&](f32 x, f32 z) {
            return TreeReplayGround { gridHeight(x, z), gridSlope(x, z) };
        };
        // Same rule as the near scatter: no impostor on lakes/rivers
        // (the far-water sheets made the stragglers visible). The
        // second, LOWER probe covers narrow gorges: the ~35 m grid
        // height averages the banks in, so the probe at h sat too far
        // above the river for the plausibility window and billboards
        // stood mid-water.
        // Both probes on the CHUNK's water subset (the near scatter's
        // E1.5 rect + the segment runs): bit-identical to the full scan
        // for the chunk's own candidates, and the walk no longer covers
        // every course of the map twice per candidate (the bake's
        // dominant, measured: docs/archive/chantiers/CPU-PERF.md Z3d).
        terrain::WaterBodiesSubset chunkWater;
        const auto underWater = [&](f32 x, f32 z, f32 h, f32 margin) {
            return terrain::underLocalWater(params, chunkWater, x, z, h,
                                            margin) ||
                   terrain::underLocalWater(params, chunkWater, x, z,
                                            h - 16.0f, margin) ||
                   terrain::onPath(params, x, z, kPathClearance + margin);
        };
        // The impostors ARE the real trees (kFullReplay / kThinnedBy /
        // kThinnedKeep: FarTerrain.hpp).
        constexpr f32 kChunk = TerrainSystem::kChunkSize;
        const i32 cx0 =
            static_cast<i32>(std::floor((want.x - kTreeFar) / kChunk));
        const i32 cx1 =
            static_cast<i32>(std::floor((want.x + kTreeFar) / kChunk));
        const i32 cz0 =
            static_cast<i32>(std::floor((want.y - kTreeFar) / kChunk));
        const i32 cz1 =
            static_cast<i32>(std::floor((want.y + kTreeFar) / kChunk));
        baked.trees.reserve(32768);
        constexpr u32 kBroadleaf = VegetationSystem::kBroadleafVariants;
        constexpr u32 kAll = VegetationSystem::kTreeVariants;
        for (i32 cz = cz0; cz <= cz1; ++cz) {
            if (stop.load(std::memory_order_relaxed)) {
                return; // shutdown: the mailbox drops the partial bake
            }
            for (i32 cx = cx0; cx <= cx1; ++cx) {
                const Vec2 centre { (static_cast<f32>(cx) + 0.5f) * kChunk,
                                    (static_cast<f32>(cz) + 0.5f) * kChunk };
                const f32 keepFraction =
                    1.0f - (1.0f - kThinnedKeep) *
                               glm::smoothstep(kFullReplay, kThinnedBy,
                                               glm::length(centre - want));
                const u32 chunkHash = core::hashU32(
                    static_cast<u32>(cx * 83492791 ^ cz * 297121507) ^
                    0x3c6ef372u);
                const auto keep = [&](u32 index) {
                    return keepFraction >= 1.0f ||
                           core::HashRng { core::hashU32(chunkHash ^ index) }
                                   .next() < keepFraction;
                };
                const f32 chunkMinX = static_cast<f32>(cx) * kChunk;
                const f32 chunkMinZ = static_cast<f32>(cz) * kChunk;
                chunkWater =
                    params.water
                        ? terrain::waterBodiesInRect(
                              *params.water, chunkMinX - 8.0f,
                              chunkMinZ - 8.0f, chunkMinX + kChunk + 8.0f,
                              chunkMinZ + kChunk + 8.0f)
                        : terrain::WaterBodiesSubset {};
                ++treeChunks;
                replayTreeScatter(
                    params, cx, cz, keep,
                    [&](f32 x, f32 z) {
                        ++treeGrounded;
                        return ground(x, z);
                    },
                    underWater,
                    [&](const VegetationSystem::Instance& tree, u32 variant) {
                        if (variant >= kAll) {
                            return; // krummholz bush
                        }
                        // A NEGATIVE width ratio flags the conical
                        // silhouette to far_tree.frag (analytic look);
                        // the variant rides the integer part of the
                        // tint lane (atlas look), the jitter its
                        // fraction.
                        const bool conifer = variant >= kBroadleaf;
                        const f32 width = conifer ? -trees.widthRatio * 0.55f
                                                  : trees.widthRatio;
                        baked.trees.push_back(
                            { { tree.positionScale.x, tree.positionScale.y,
                                tree.positionScale.z,
                                trees.heights[variant] *
                                    tree.positionScale.w },
                              { tree.params.z * 10.0f,
                                static_cast<f32>(variant) +
                                    tree.params.y * 0.999f,
                                width, trees.trunkFraction } });
                    });
            }
        }
        treeMs = msSince(tTrees);
    });
}

void FarTerrain::draw(rhi::CommandBuffer& cmd,
                      rhi::BindGroupHandle frameBindGroup,
                      rhi::BindGroupHandle cloudMapGroup,
                      rhi::BindGroupHandle residencyGroup,
                      rhi::BindGroupHandle treeAtlasGroup,
                      const ImpostorPush& impostors, bool reliefLight) {
    if (!mailbox.ready() || pipeline.id() == 0) {
        return;
    }
    const Vec4 horizon = reliefLight && horizonGroup.id() != 0
                             ? horizonInfo
                             : Vec4 { 0.0f };
    cmd.setPipeline(pipeline);
    cmd.setPushConstants(&horizon, sizeof(horizon));
    cmd.setBindGroup(0, frameBindGroup);
    if (horizonGroup.id() != 0) {
        cmd.setBindGroup(2, horizonGroup);
    }
    if (residencyGroup.id != 0) {
        cmd.setBindGroup(1, residencyGroup);
    }
    if (cloudMapGroup.id != 0) {
        cmd.setBindGroup(3, cloudMapGroup);
    }
    cmd.setVertexBuffer(0, vertexBuffer, 0);
    cmd.setIndexBuffer(indexBuffer, rhi::IndexFormat::U32);
    cmd.drawIndexed(indexCount);
    if (treeCount != 0 && treePipeline.id() != 0) {
        cmd.setPipeline(treePipeline);
        ImpostorPush push = impostors;
        push.horizon = horizon;
        cmd.setPushConstants(&push, sizeof(push));
        cmd.setBindGroup(0, frameBindGroup);
        if (horizonGroup.id() != 0) {
            cmd.setBindGroup(2, horizonGroup);
        }
        if (treeAtlasGroup.id != 0) {
            cmd.setBindGroup(1, treeAtlasGroup);
        }
        if (cloudMapGroup.id != 0) {
            cmd.setBindGroup(3, cloudMapGroup);
        }
        cmd.setVertexBuffer(0, treeBuffer, 0);
        cmd.draw(6, treeCount);
    }
}

vector<u8> FarTerrain::bakeHorizons(const vector<f32>& heights, u32 n,
                                    f32 cell) {
    // Unit (x, z) steps of the 8 azimuths, k * 45 degrees.
    constexpr f32 kDiag = 0.70710678f;
    constexpr f32 kDirs[kHorizonAzimuths][2] = {
        { 1.0f, 0.0f },  { kDiag, kDiag },   { 0.0f, 1.0f },  { -kDiag, kDiag },
        { -1.0f, 0.0f }, { -kDiag, -kDiag }, { 0.0f, -1.0f }, { kDiag, -kDiag }
    };
    // Cells walked along each azimuth: dense near (the slope's own
    // shadow), geometric far (a summit kilometres away).
    constexpr i32 kSteps[] = { 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64 };
    const i32 side = static_cast<i32>(n);
    vector<u8> out(heights.size() * kHorizonAzimuths);
    for (i32 row = 0; row < side; ++row) {
        for (i32 col = 0; col < side; ++col) {
            const size_t at = static_cast<size_t>(row) * n + col;
            const f32 here = heights[at];
            for (u32 k = 0; k < kHorizonAzimuths; ++k) {
                f32 rise = 0.0f;
                for (const i32 step : kSteps) {
                    const i32 c = col + static_cast<i32>(std::lround(
                                            kDirs[k][0] * static_cast<f32>(step)));
                    const i32 r = row + static_cast<i32>(std::lround(
                                            kDirs[k][1] * static_cast<f32>(step)));
                    if (c < 0 || r < 0 || c >= side || r >= side) {
                        break;
                    }
                    const f32 there =
                        heights[static_cast<size_t>(r) * n + c];
                    rise = glm::max(rise, (there - here) /
                                              (static_cast<f32>(step) * cell));
                }
                out[at * kHorizonAzimuths + k] = static_cast<u8>(
                    std::sqrt(glm::min(rise / kHorizonTanMax, 1.0f)) * 255.0f +
                    0.5f);
            }
        }
    }
    return out;
}

} // namespace render
