// The render trade: pipelines, LOD selection (canopyLevel/levelMesh),
// the three draw paths (main, indirect, depth) and the GI prop
// collection. The scatter / assets / streaming trades live in their
// own TUs (VegetationScatter/Assets/Streaming.cpp).
#include "engine/render/landscape/VegetationSystem.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/Hash.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/render/MeshVertexLayout.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/assets/VertexAoCache.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/render/PipelinePresets.hpp"


namespace render {

namespace {
// Wood's parallax amplitude (uv units), hand-tuned.
constexpr f32 kBarkParallax = 0.045f;
} // namespace

// Mirrors prop_triplanar.glsl BarkPush field for field. A zero tile
// density tells the shader the slot's material is not resident.
namespace {
// A replay slot no other group of the prop passes takes.
constexpr u32 kGroundTexturesSlot = 11;
} // namespace

VegetationSystem::MatterPush
VegetationSystem::matterPushFor(u32 variant) const {
    const RockSlot& rock = rockSlots[variant];
    if (rock.declared) {
        return stonePush(rock);
    }
    static const TreeSpeciesParams kPlain;
    const TreeSpeciesParams* grown = grownAt(variant);
    const TreeSpeciesParams& tree = grown != nullptr ? *grown : kPlain;
    return { Vec4(tree.barkTint, barkLoaded() ? tree.barkTileScale : 0.0f),
             Vec4(tree.barkHexCell, tree.barkHexSharpness, 0.0f, 0.0f),
             Vec4(0.0f, kBarkParallax, 0.0f, 0.0f), Vec4(0.0f), Vec4(0.0f),
             Vec4(0.0f) };
}

VegetationSystem::MatterPush
VegetationSystem::stonePush(const RockSlot& rock) const {
    {
        const u32 set = glm::min(rock.stoneSet, kStoneSets - 1);
        const StoneLook& stone = rockLook.stones[set];
        const bool resident =
            barkTextures[kFirstStoneSet + set].get().id != 0;
        return { Vec4(stone.tint, resident ? stone.tilesPerMeter *
                                                 rock.textureScale
                                           : 0.0f),
                 Vec4(rockLook.hexCell, rockLook.hexSharpness, rock.tiltRad,
                      glm::radians(stone.bandTurnDeg)),
                 Vec4(rock.turf > 0.0f && rockLook.cliffGroundGrass &&
                              groundTextures.id != 0
                          ? 2.0f
                          : 1.0f,
                      rockLook.parallax, rockLook.depositStrength,
                      rockLook.depositSlope),
                 Vec4(rockLook.snowStrength, rockLook.mossShare,
                      rockLook.depositSoften, rock.groundTint),
                 Vec4(rock.form > 0.0f ? rockLook.formScale : 0.0f,
                      rockLook.formNormal * rock.form,
                      rockLook.formShade * rock.form,
                      rockLook.cliffTurf * rock.turf),
                 Vec4(rockLook.cliffStreaks, rockLook.cliffPatches,
                      rockLook.cliffStrata, rockLook.cliffContact) *
                     rock.face };
    }
}



const TreeSpeciesParams* VegetationSystem::grownAt(u32 variant) const {
    const std::optional<TreeSpecies>* slot = nullptr;
    if (variant < kTreeVariants) {
        slot = &treeSpecies[variant];
    } else if (familyOf(variant) == PropFamily::Bush) {
        slot = &bushSpecies[variant - kFirstBush];
    }
    return slot != nullptr && *slot ? (*slot)->grown.get() : nullptr;
}

void VegetationSystem::buildPipeline(rhi::Device& device,
                                     ShaderLibrary& shaders) {
    for (size_t kind = 0; kind < surfacePipelines.size(); ++kind) {
        surfacePipelines[kind].ensure(device, shaders, [&] {
            return device.createPipeline(
                { .shader = shaders.get(kSurfaceShaders[kind]),
                  .vertexBuffers =
                      { kind >= static_cast<size_t>(PropSurface::CliffStone)
                            ? stoneVertexLayout()
                            : meshVertexLayout(), // the caster keeps its own
                                                  // position+uv layout
                        { .stride = sizeof(Instance),
                          .stepMode = rhi::VertexStepMode::Instance,
                          .attributes =
                              { { .location = 4,
                                  .format = rhi::VertexFormat::F32x4,
                                  .offset =
                                      offsetof(Instance, positionScale) },
                                { .location = 5,
                                  .format = rhi::VertexFormat::F32x4,
                                  .offset = offsetof(Instance, params) } } } },
                  .depth = render::kDepthOpaque,
                  // A sprig is a single sheet, seen from both sides.
                  .cull = kind == static_cast<size_t>(PropSurface::Wood)
                              ? rhi::CullMode::None
                              : rhi::CullMode::Back,
                  .pushConstantSize = sizeof(MatterPush) });
        });
    }
}

VegetationSystem::PropSurface VegetationSystem::surfaceOf(u32 variant) const {
    switch (familyOf(variant)) {
    case PropFamily::Debris:
    case PropFamily::Plant:
    case PropFamily::Mass:
        return PropSurface::Textured;
    case PropFamily::Rock:
    case PropFamily::Pebble:
        if (scannedRocks) {
            return PropSurface::Textured;
        }
        break;
    default:
        break;
    }
    return rockSlots[variant].declared ? PropSurface::Stone
                                       : PropSurface::Wood;
}

void VegetationSystem::useSurface(rhi::CommandBuffer& cmd,
                                  PropSurface surface,
                                  std::optional<PropSurface>& bound) const {
    if (bound == surface) {
        return;
    }
    cmd.setPipeline(surfacePipelines[static_cast<size_t>(surface)]);
    bound = surface;
}

void VegetationSystem::buildCasterPipeline(rhi::Device& device,
                                           ShaderLibrary& shaders) {
    const auto ensure = [&](WatchedPipeline& pipeline,
                            const rhi::VertexBufferLayout& mesh) {
        pipeline.ensure(device, shaders, [&] {
            return device.createPipeline(
                { .shader = shaders.get(kPropCasterShader),
                  .vertexBuffers =
                      { mesh,
                        { .stride = sizeof(Instance),
                          .stepMode = rhi::VertexStepMode::Instance,
                          .attributes =
                              { { .location = 4,
                                  .format = rhi::VertexFormat::F32x4,
                                  .offset =
                                      offsetof(Instance, positionScale) },
                                { .location = 5,
                                  .format = rhi::VertexFormat::F32x4,
                                  .offset = offsetof(Instance, params) } } } },
                  .depth = render::kDepthCaster,
                  .cull = rhi::CullMode::None, // the sprigs are single sheets
                  .depthBias = render::kDepthBias,
                  .depthBiasSlope = render::kDepthBiasSlope });
        });
    };
    ensure(casterPipeline,
           { .stride = sizeof(MeshVertex),
             .attributes = { { .location = 0,
                               .format = rhi::VertexFormat::F32x3,
                               .offset = offsetof(MeshVertex, position) },
                             { .location = 2,
                               .format = rhi::VertexFormat::F32x2,
                               .offset = offsetof(MeshVertex, uv) } } });
    ensure(cliffCasterPipeline, stoneCasterLayout());
}

void VegetationSystem::refreshPipeline(rhi::Device& device,
                                       ShaderLibrary& shaders) {
    buildPipeline(device, shaders);
    buildCasterPipeline(device, shaders);
}

// True when the camera stands within kNearDetailDistance of the
// chunk's XZ square — the hero-near upgrade zone. Shared by draw() and
// collectDrawCandidates so both paths pick identically.
static bool chunkNear(i32 cx, i32 cz, const Vec3& cameraPos) {
    const f32 size = TerrainSystem::kChunkSize;
    const f32 x0 = static_cast<f32>(cx) * size;
    const f32 z0 = static_cast<f32>(cz) * size;
    const f32 dx = glm::max(
        glm::max(x0 - cameraPos.x, cameraPos.x - (x0 + size)), 0.0f);
    const f32 dz = glm::max(
        glm::max(z0 - cameraPos.z, cameraPos.z - (z0 + size)), 0.0f);
    return dx * dx + dz * dz < VegetationSystem::kNearDetailDistance *
                                   VegetationSystem::kNearDetailDistance;
}

// Horizontal distance from the camera to a chunk's square (0 inside).
// The hand-over distances of small foliage, in sizes of the prop: what the
// chunk rings give a tree ten metres tall.
constexpr f32 kHeroSizesAway = 13.0f; // [cpp-tuning]
constexpr f32 kLowSizesAway = 32.0f;  // [cpp-tuning]
constexpr f32 kMinPropSize = 0.05f;   // m, guards the division

// Camera to a box, XZ (m); 0 inside.
static f32 boxDistance(const Vec3& lo, const Vec3& hi, const Vec3& from) {
    const f32 dx = glm::max(glm::max(lo.x - from.x, from.x - hi.x), 0.0f);
    const f32 dz = glm::max(glm::max(lo.z - from.z, from.z - hi.z), 0.0f);
    return std::sqrt(dx * dx + dz * dz);
}

static f32 chunkDistance(i32 cx, i32 cz, const Vec3& cameraPos) {
    const f32 size = TerrainSystem::kChunkSize;
    const f32 x0 = static_cast<f32>(cx) * size;
    const f32 z0 = static_cast<f32>(cz) * size;
    const f32 dx = glm::max(
        glm::max(x0 - cameraPos.x, cameraPos.x - (x0 + size)), 0.0f);
    const f32 dz = glm::max(
        glm::max(z0 - cameraPos.z, cameraPos.z - (z0 + size)), 0.0f);
    return std::sqrt(dx * dx + dz * dz);
}

// A chunk submits a variant only while one of its instances can still
// show: every prop is gone at its fade end (propPresence), measured
// from its own base, which lies inside the chunk's square give or take
// the scatter jitter the pad covers.
static bool withinReach(f32 chunkDistance, f32 reach) {
    constexpr f32 kJitterPad = 8.0f;
    return chunkDistance < reach + kJitterPad;
}

u32 VegetationSystem::canopyLevel(const VariantMesh& mesh, u32 variant,
                                  i32 cheb, bool nearChunk, f32 sizesAway,
                                  bool forceLowDetail) const {
    if (mesh.lowIndexCount == 0) {
        return 0u; // rocks, bushes, authored overrides: main mesh only
    }
    if (forceLowDetail) {
        return mesh.ultraIndexCount != 0 ? 2u : 1u;
    }
    // Hero-near twin: exact world distance to the chunk square, so a
    // tree just across a chunk border still upgrades.
    if (mesh.nearIndexCount != 0 && nearChunk) {
        return 3u;
    }
    // Short-reach families (plants fade at ~60 m): the tree radii (2/4
    // chunks) would keep them full-detail everywhere they are visible.
    // Hero mesh in the camera chunk ring only; twins carry the rest.
    const PropFamily family = familyOf(variant);
    const bool small =
        family == PropFamily::Bush || family == PropFamily::Plant;
    const i32 highRadius =
        traitsOf(variant).hasHighDetailRadius ? highDetailRadius : 0;
    if (cheb <= highRadius && !(small && sizesAway > kHeroSizesAway)) {
        return 0u;
    }
    if (mesh.ultraIndexCount == 0 ||
        (cheb <= lowDetailRadius && !(small && sizesAway > kLowSizesAway))) {
        return 1u;
    }
    return 2u;
}

f32 VegetationSystem::propSize(u32 variant, f32 scale) const {
    const VariantExtent& extent = variantExtents[variant];
    return extent.known ? glm::max(2.0f * extent.radial,
                                   extent.top - extent.bottom) *
                              scale
                        : 0.0f;
}

VegetationSystem::LevelMesh
VegetationSystem::levelMesh(const VariantMesh& mesh, u32 level) {
    switch (level) {
    case 3:
        return { mesh.nearVertexBuffer.get(), mesh.nearIndexBuffer.get(),
                 mesh.nearIndexCount };
    case 1:
        return { mesh.lowVertexBuffer.get(), mesh.lowIndexBuffer.get(),
                 mesh.lowIndexCount };
    case 2:
        return { mesh.ultraVertexBuffer.get(), mesh.ultraIndexBuffer.get(),
                 mesh.ultraIndexCount };
    default:
        return { mesh.vertexBuffer.get(), mesh.indexBuffer.get(),
                 mesh.indexCount };
    }
}

void VegetationSystem::drawTreeVariantBake(rhi::CommandBuffer& cmd,
                                           rhi::BindGroupHandle frameBindGroup,
                                           rhi::BindGroupHandle shadowBindGroup,
                                           u32 variant,
                                           rhi::BufferHandle instanceBuffer,
                                           u64 instanceOffset) {
    std::optional<PropSurface> surface;
    if (variant >= kTreeVariants ||
        surfacePipelines[static_cast<size_t>(surfaceOf(variant))].id() == 0) {
        return;
    }
    const VariantMesh& mesh = variantMeshes[variant];
    if (mesh.indexCount == 0) {
        return;
    }
    useSurface(cmd, surfaceOf(variant), surface);
    cmd.setBindGroup(0, frameBindGroup);
    if (groundTextures.id != 0) {
        cmd.setBindGroup(kGroundTexturesSlot, groundTextures);
    }
    cmd.setBindGroup(1, mesh.albedoGroup.get().id != 0 ? mesh.albedoGroup.get()
                                                       : leafMaskGroup.get());
    if (shadowBindGroup.id != 0) {
        cmd.setBindGroup(2, shadowBindGroup);
    }
    const MatterPush push = matterPushFor(variant);
    cmd.setPushConstants(&push, sizeof(push));
    cmd.setVertexBuffer(0, mesh.vertexBuffer.get());
    cmd.setIndexBuffer(mesh.indexBuffer.get(), rhi::IndexFormat::U32);
    cmd.setVertexBuffer(1, instanceBuffer, instanceOffset);
    cmd.drawIndexed(mesh.indexCount, 1, 0, 0);
}

void VegetationSystem::draw(rhi::CommandBuffer& cmd,
                            rhi::BindGroupHandle frameBindGroup,
                            rhi::BindGroupHandle shadowBindGroup,
                            u32 variantLimit, const Vec3& cameraPos,
                            bool forceLowDetail, const Frustum* frustum,
                            const std::unordered_set<u64>* occluded) {
    // Frustum verdict per chunk, computed once (the variant-major loops
    // revisit every chunk per variant). Props overhang their chunk: pad XZ
    // by the canopy reach and the top by the tallest scaled tree.
    const auto chunkVisible = [&](u64 key, const Chunk& chunk) {
        if (occluded && occluded->contains(key)) {
            return false; // hidden behind a ridge (ChunkOcclusion)
        }
        if (!frustum) {
            return true;
        }
        const f32 x0 =
            static_cast<f32>(core::chunkKeyCx(key)) * TerrainSystem::kChunkSize;
        const f32 z0 =
            static_cast<f32>(core::chunkKeyCz(key)) * TerrainSystem::kChunkSize;
        return frustum->intersectsAabb(
            { x0 - kPropPadXz, chunk.minY - 1.0f, z0 - kPropPadXz },
            { x0 + TerrainSystem::kChunkSize + kPropPadXz,
              chunk.maxY + kPropPadY,
              z0 + TerrainSystem::kChunkSize + kPropPadXz });
    };
    const bool culling = frustum != nullptr || occluded != nullptr;
    // ONE pass over the chunk map: visibility verdict + the LOD inputs
    // (cheb, hero-near) cached per chunk — the (variant × level) loops
    // below then walk this compact vector instead of re-traversing the
    // map per pair. Chunk pointers stay stable (nothing mutates the map
    // during draw).
    const i32 camCx = core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz = core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    drawScratch.clear();
    for (const auto& [key, chunk] : streamer.chunks) {
        if (!chunk.resident || chunk.total == 0 ||
            (culling && !chunkVisible(key, chunk))) {
            continue;
        }
        const i32 cx = core::chunkKeyCx(key);
        const i32 cz = core::chunkKeyCz(key);
        const i32 cheb =
            std::max(std::abs(cx - camCx), std::abs(cz - camCz));
        drawScratch.push_back(
            { &chunk, cheb, cheb <= 1 && chunkNear(cx, cz, cameraPos),
              chunkDistance(cx, cz, cameraPos) });
    }
    if (culling) {
        lastDrawn = static_cast<u32>(drawScratch.size());
    }

    std::optional<PropSurface> surface;
    useSurface(cmd, surfaceOf(showcaseCount != 0 ? showcaseVariant : 0u),
               surface);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.setBindGroup(1, leafMaskGroup);
    if (shadowBindGroup.id != 0) {
        cmd.setBindGroup(2, shadowBindGroup);
    }
    if (groundTextures.id != 0) {
        cmd.setBindGroup(kGroundTexturesSlot, groundTextures);
    }
    // Showcase mode: the explicit instances with one variant's
    // full-detail mesh, nothing else (tool scenes — the streamer holds
    // no chunks).
    if (showcaseCount != 0) {
        for (u32 i = 0; i < (showcaseRow ? showcaseCount : 1u); ++i) {
            const u32 v = showcaseVariant + i;
            const VariantMesh& mesh = variantMeshes[v];
            if (mesh.indexCount == 0) {
                continue; // still growing
            }
            if (mesh.albedoGroup.get().id != 0) {
                cmd.setBindGroup(1, mesh.albedoGroup.get());
            }
            const MatterPush push = matterPushFor(v);
            cmd.setPushConstants(&push, sizeof(push));
            const u32 level = showcaseLevel == 3 && mesh.nearIndexCount == 0
                                  ? 0u
                              : showcaseLevel == 2 && mesh.ultraIndexCount == 0
                                  ? 0u
                              : showcaseLevel == 1 && mesh.lowIndexCount == 0
                                  ? 0u
                                  : showcaseLevel;
            const LevelMesh lod = levelMesh(mesh, level);
            cmd.setVertexBuffer(0, lod.vertices);
            cmd.setIndexBuffer(lod.indices, rhi::IndexFormat::U32);
            cmd.setVertexBuffer(1, showcaseInstances.get());
            const u32 count = showcaseRow ? 1u : showcaseCount;
            cmd.drawIndexed(lod.indexCount, count, 0, i);
            frameIndices += lod.indexCount * count;
            frameHighInstances += count;
        }
        return;
    }
    // Variant-major, split by LOD (canopyLevel — THREE levels: 320-face
    // lobes near, 80-face twins mid, 20-face ultra beyond
    // lowDetailRadius, and always in mirrored/downsampled passes; 3 =
    // the hero-near twin): bind each mesh level once, then one
    // instanced draw per chunk holding that variant (firstInstance =
    // offset into the chunk's variant-sorted buffer; needs baseInstance,
    // present on 4.6).
    bool albedoBound = false;
    for (u32 v = 0; v < variantLimit; ++v) {
        const VariantMesh& mesh = variantMeshes[v];
        useSurface(cmd, surfaceOf(v), surface);
        const MatterPush push = matterPushFor(v);
        cmd.setPushConstants(&push, sizeof(push));
        // Textured plants swap group 1 for the variant's albedo (same
        // layout as the leaf-mask atlas); restore the atlas after.
        if (mesh.albedoGroup.get().id != 0) {
            cmd.setBindGroup(1, mesh.albedoGroup.get());
            albedoBound = true;
        } else if (albedoBound) {
            cmd.setBindGroup(1, leafMaskGroup);
            albedoBound = false;
        }
        const u32 levels = mesh.lowIndexCount == 0
                               ? 1u
                               : mesh.ultraIndexCount == 0 ? 2u
                               : mesh.nearIndexCount == 0  ? 3u
                                                           : 4u;
        for (u32 level = 0; level < levels; ++level) {
            const LevelMesh lod = levelMesh(mesh, level);
            bool meshBound = false;
            for (const DrawChunkRef& ref : drawScratch) {
                const Chunk& chunk = *ref.chunk;
                if (chunk.counts[v] == 0 ||
                    !withinReach(ref.distance, chunk.reach[v]) ||
                    canopyLevel(mesh, v, ref.cheb, ref.nearChunk,
                                ref.distance /
                                    glm::max(propSize(v, chunk.maxScale[v]),
                                             kMinPropSize),
                                forceLowDetail) != level) {
                    continue;
                }
                if (!meshBound) {
                    cmd.setVertexBuffer(0, lod.vertices);
                    cmd.setIndexBuffer(lod.indices, rhi::IndexFormat::U32);
                    meshBound = true;
                }
                cmd.setVertexBuffer(1, instancePool.buffer.get(),
                                    u64(chunk.poolOffset) *
                                        sizeof(Instance));
                cmd.drawIndexed(lod.indexCount, chunk.counts[v], 0,
                                chunk.firstInstance[v]);
                frameIndices += lod.indexCount * chunk.counts[v];
                (level == 0 || level == 3 ? frameHighInstances
                 : level == 1             ? frameLowInstances
                                          : frameUltraInstances) +=
                    chunk.counts[v];
            }
        }
    }
    drawCliffs(cmd, surface, frustum, occluded);
}

// Every (variant, level) batch must have its own group slot — an
// out-of-range group aliases another variant's command range and the
// prop blinks with the ping-pong (the kFirstDebris+1 postmortem).
static_assert(VegetationSystem::kGroupBase +
                  VegetationSystem::kVariantCount * 3 +
                  VegetationSystem::kTreeVariants <=
              GpuOcclusion::kMaxGroups);

void VegetationSystem::collectDrawCandidates(
    vector<GpuOcclusion::Candidate>& out, const Vec3& cameraPos) const {
    if (showcaseCount != 0) {
        return; // showcase renders through the legacy path only
    }
    const i32 camCx = core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz = core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    u32 fineLeft = kFineCullBudget;
    for (const auto& [key, chunk] : streamer.chunks) {
        if (!chunk.resident || chunk.total == 0 ||
            chunk.poolOffset == kNoOffset) {
            continue;
        }
        const i32 cx = core::chunkKeyCx(key);
        const i32 cz = core::chunkKeyCz(key);
        const i32 cheb =
            std::max(std::abs(cx - camCx), std::abs(cz - camCz));
        // Same padded AABB as draw()'s chunkVisible.
        const f32 x0 = static_cast<f32>(cx) * TerrainSystem::kChunkSize;
        const f32 z0 = static_cast<f32>(cz) * TerrainSystem::kChunkSize;
        const Vec3 lo { x0 - kPropPadXz, chunk.minY - 1.0f,
                        z0 - kPropPadXz };
        const Vec3 hi { x0 + TerrainSystem::kChunkSize + kPropPadXz,
                        chunk.maxY + kPropPadY,
                        z0 + TerrainSystem::kChunkSize + kPropPadXz };
        const f32 distance = chunkDistance(cx, cz, cameraPos);
        for (u32 v = 0; v < kVariantCount; ++v) {
            if (chunk.counts[v] == 0 ||
                !withinReach(distance, chunk.reach[v])) {
                continue;
            }
            // THE level pick (canopyLevel) — shared with draw() so the
            // GPU-driven and CPU verdicts cannot drift; 3 = the
            // hero-near twin, group slot appended past the 3-level
            // block so the existing indexing never moves.
            const VariantMesh& mesh = variantMeshes[v];
            const bool nearChunk = cheb <= 1 && chunkNear(cx, cz, cameraPos);
            const auto levelAt = [&](f32 away, f32 scale) {
                return canopyLevel(
                    mesh, v, cheb, nearChunk,
                    away / glm::max(propSize(v, scale), kMinPropSize),
                    /*forceLowDetail=*/false);
            };
            const auto groupOf = [&](u32 level) {
                return level == 3 ? kGroupBase + kVariantCount * 3 + v
                                  : kGroupBase + v * 3 + level;
            };
            // Around the camera, cell by cell (kFineCullRing).
            const VariantExtent& extent = variantExtents[v];
            const u32 cells = static_cast<u32>(chunk.rangeFirst[v + 1]) -
                              chunk.rangeFirst[v];
            if (cheb <= kFineCullRing && extent.known && cells > 0 &&
                cells <= fineLeft) {
                fineLeft -= cells;
                for (u32 r = chunk.rangeFirst[v]; r < chunk.rangeFirst[v + 1];
                     ++r) {
                    const CullRange& range = chunk.ranges[r];
                    const u32 level =
                        levelAt(boxDistance(range.lo, range.hi, cameraPos),
                                range.maxScale);
                    const f32 side =
                        (extent.radial + kSwayReach) * range.maxScale;
                    out.push_back(
                        { { range.lo.x - side,
                            range.lo.y + extent.bottom * range.maxScale,
                            range.lo.z - side },
                          { range.hi.x + side,
                            range.hi.y + extent.top * range.maxScale,
                            range.hi.z + side },
                          groupOf(level), levelMesh(mesh, level).indexCount,
                          0, range.count, chunk.poolOffset + range.first });
                }
                continue;
            }
            const u32 level = levelAt(distance, chunk.maxScale[v]);
            out.push_back({ lo, hi, groupOf(level),
                            levelMesh(mesh, level).indexCount, 0,
                            chunk.counts[v],
                            chunk.poolOffset + chunk.firstInstance[v] });
        }
    }
}

str VegetationSystem::describeLoad(const Vec3& cameraPos) const {
    struct Cell {
        u64 triangles { 0 };
        u32 instances { 0 };
        u32 meshTriangles { 0 };
        u32 variant { 0 };
        u32 level { 0 };
    };
    vector<Cell> cells(kVariantCount * 4);
    const i32 camCx = core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz = core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    u32 residentChunks = 0;
    for (const auto& [key, chunk] : streamer.chunks) {
        if (!chunk.resident || chunk.total == 0) {
            continue;
        }
        ++residentChunks;
        const i32 cx = core::chunkKeyCx(key);
        const i32 cz = core::chunkKeyCz(key);
        const i32 cheb =
            std::max(std::abs(cx - camCx), std::abs(cz - camCz));
        const bool nearChunk = cheb <= 1 && chunkNear(cx, cz, cameraPos);
        const f32 distance = chunkDistance(cx, cz, cameraPos);
        for (u32 v = 0; v < kVariantCount; ++v) {
            if (chunk.counts[v] == 0 ||
                !withinReach(distance, chunk.reach[v])) {
                continue;
            }
            const VariantMesh& mesh = variantMeshes[v];
            const u32 level = canopyLevel(
                mesh, v, cheb, nearChunk,
                distance / glm::max(propSize(v, chunk.maxScale[v]),
                                    kMinPropSize),
                false);
            const u32 meshTriangles = levelMesh(mesh, level).indexCount / 3;
            Cell& cell = cells[v * 4 + level];
            cell.variant = v;
            cell.level = level;
            cell.meshTriangles = meshTriangles;
            cell.instances += chunk.counts[v];
            cell.triangles += u64(meshTriangles) * chunk.counts[v];
        }
    }
    u64 total = 0;
    u64 byLevel[4] {};
    for (const Cell& cell : cells) {
        total += cell.triangles;
        byLevel[cell.level] += cell.triangles;
    }
    std::sort(cells.begin(), cells.end(), [](const Cell& a, const Cell& b) {
        return a.triangles != b.triangles ? a.triangles > b.triangles
                                          : a.variant * 4 + a.level <
                                                b.variant * 4 + b.level;
    });
    char line[160];
    std::snprintf(line, sizeof(line),
                  "%u chunks, %.2f Mtri in the ring (hero %.2f, low %.2f, "
                  "ultra %.2f, near %.2f); cliffs %.2f Mtri, far cliffs "
                  "%.2f;",
                  residentChunks, total / 1.0e6, byLevel[0] / 1.0e6,
                  byLevel[1] / 1.0e6, byLevel[2] / 1.0e6, byLevel[3] / 1.0e6,
                  cliffTriangles / 1.0e6, farCliffTriangles / 1.0e6);
    str out = line;
    for (size_t i = 0; i < cells.size() && i < 14; ++i) {
        const Cell& cell = cells[i];
        if (cell.triangles == 0) {
            break;
        }
        std::snprintf(line, sizeof(line), " v%u/L%u %.2fM (%u x %u)",
                      cell.variant, cell.level, cell.triangles / 1.0e6,
                      cell.instances, cell.meshTriangles);
        out += line;
    }
    return out;
}

void VegetationSystem::drawIndirect(rhi::CommandBuffer& cmd,
                                    rhi::BindGroupHandle frameBindGroup,
                                    rhi::BindGroupHandle shadowBindGroup,
                                    rhi::BufferHandle commands,
                                    const u32* groupFirst,
                                    const u32* groupCount,
                                    const Frustum* frustum,
                                    const std::unordered_set<u64>* occluded) {
    std::optional<PropSurface> surface;
    useSurface(cmd, surfaceOf(showcaseCount != 0 ? showcaseVariant : 0u),
               surface);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.setBindGroup(1, leafMaskGroup);
    if (shadowBindGroup.id != 0) {
        cmd.setBindGroup(2, shadowBindGroup);
    }
    if (groundTextures.id != 0) {
        cmd.setBindGroup(kGroundTexturesSlot, groundTextures);
    }
    // One pooled instance buffer for every batch; each command's
    // firstInstance addresses its chunk slice.
    cmd.setVertexBuffer(1, instancePool.buffer.get());
    constexpr u32 kStride = sizeof(rhi::DrawIndexedIndirectCommand);
    bool albedoBound = false;
    // The near levels of every variant first, the far ones last: the depth
    // test then rejects most of what stands behind. A leaf card's cutout
    // keeps a tiled GPU from sorting that out by itself.
    for (const u32 level : { 3u, 0u, 1u, 2u }) {
        for (u32 v = 0; v < kVariantCount; ++v) {
            const VariantMesh& mesh = variantMeshes[v];
            const u32 levels = mesh.lowIndexCount == 0     ? 1u
                               : mesh.ultraIndexCount == 0 ? 2u
                               : mesh.nearIndexCount == 0  ? 3u
                                                           : 4u;
            const u32 group = level == 3
                                  ? kGroupBase + kVariantCount * 3 + v
                                  : kGroupBase + v * 3 + level;
            if (level >= levels || groupCount[group] == 0) {
                continue;
            }
            useSurface(cmd, surfaceOf(v), surface);
            const MatterPush push = matterPushFor(v);
            cmd.setPushConstants(&push, sizeof(push));
            if (mesh.albedoGroup.get().id != 0) {
                cmd.setBindGroup(1, mesh.albedoGroup.get());
                albedoBound = true;
            } else if (albedoBound) {
                cmd.setBindGroup(1, leafMaskGroup);
                albedoBound = false;
            }
            const LevelMesh lod = levelMesh(mesh, level);
            cmd.setVertexBuffer(0, lod.vertices);
            cmd.setIndexBuffer(lod.indices, rhi::IndexFormat::U32);
            cmd.drawIndexedIndirect(commands,
                                    u64(groupFirst[group]) * kStride,
                                    groupCount[group], kStride);
        }
    }
    // (The per-level instance counters can't be known CPU-side on this
    // path — the panel's dissection belongs to the legacy A/B.)
    drawCliffs(cmd, surface, frustum, occluded);
}

void VegetationSystem::drawDepth(rhi::CommandBuffer& cmd,
                                 rhi::BindGroupHandle frameBindGroup,
                                 rhi::BindGroupHandle casterBindGroup,
                                 const Vec3& cameraPos,
                                 i32 maxChunkDistance,
                                 const Frustum* frustum, bool ultraDetail,
                                 f32 texelWorld) {
    const i32 camCx = core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz = core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    cmd.setPipeline(casterPipeline);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.setBindGroup(1, casterBindGroup);
    cmd.setBindGroup(2, leafMaskGroup);
    // Showcase mode: the explicit instances cast with the full-detail
    // mesh — one tree, no LOD/proxy economics needed.
    if (showcaseCount != 0) {
        for (u32 i = 0; i < (showcaseRow ? showcaseCount : 1u); ++i) {
            const VariantMesh& mesh = variantMeshes[showcaseVariant + i];
            if (mesh.indexCount == 0) {
                continue;
            }
            const u32 count = showcaseRow ? 1u : showcaseCount;
            cmd.setVertexBuffer(0, mesh.vertexBuffer.get());
            cmd.setIndexBuffer(mesh.indexBuffer.get(), rhi::IndexFormat::U32);
            cmd.setVertexBuffer(1, showcaseInstances.get());
            cmd.drawIndexed(mesh.indexCount, count, 0, i);
            frameIndices += mesh.indexCount * count;
        }
        return;
    }
    // The chunks this pass can see, judged once: the variants below walk
    // this list instead of the whole chunk map each.
    vector<DrawChunkRef>& casters = casterScratch;
    casters.clear();
    for (const auto& [key, chunk] : streamer.chunks) {
        if (!chunk.resident || chunk.total == 0) {
            continue;
        }
        const i32 cx = core::chunkKeyCx(key);
        const i32 cz = core::chunkKeyCz(key);
        if (std::max(std::abs(cx - camCx), std::abs(cz - camCz)) >
            maxChunkDistance) {
            continue; // beyond the last shadow cascade
        }
        if (frustum != nullptr) {
            // Same AABB convention as draw() (kPropPad*: canopy
            // overhang in XZ, tallest scaled tree in Y).
            const f32 x0 = static_cast<f32>(cx) * TerrainSystem::kChunkSize;
            const f32 z0 = static_cast<f32>(cz) * TerrainSystem::kChunkSize;
            if (!frustum->intersectsAabb(
                    { x0 - kPropPadXz, chunk.minY - 1.0f, z0 - kPropPadXz },
                    { x0 + TerrainSystem::kChunkSize + kPropPadXz,
                      chunk.maxY + kPropPadY,
                      z0 + TerrainSystem::kChunkSize + kPropPadXz })) {
                continue; // outside this cascade's ortho volume
            }
        }
        casters.push_back(
            { .chunk = &chunk,
              .cheb = std::max(std::abs(cx - camCx), std::abs(cz - camCz)),
              .distance = chunkDistance(cx, cz, cameraPos) });
    }
    for (u32 v = 0; v < kVariantCount; ++v) {
        if (!traitsOf(v).castsShadow) {
            continue; // cutout accents and clutter: their fill-rate stays
                      // out of the cascades (shadow_prop.vert keeps the
                      // pebble-scale guard for explicit instances)
        }
        const VariantExtent& extent = variantExtents[v];
        // A bush is a mass at any distance: its leafiest twin costs four
        // times the solid one and nothing in the shadow tells them apart.
        const bool coarse = ultraDetail || familyOf(v) == PropFamily::Bush;
        bool meshBound = false;
        for (const DrawChunkRef& ref : casters) {
            const Chunk& chunk = *ref.chunk;
            if (chunk.counts[v] == 0) {
                continue;
            }
            if (!withinReach(ref.distance, chunk.reach[v])) {
                continue; // every instance has dissolved: no caster left
            }
            if (extent.known && propSize(v, chunk.maxScale[v]) < texelWorld) {
                continue;
            }
            // Casters use the cheapest twin the cascade tolerates: the
            // 80-face lobe throws the same soft shadow as a 320-face one;
            // the far cascades (ultraDetail) prefer the SOLID shadow
            // proxy (metaball blobs — no cards, no cutout), else the
            // 20-face level — their texels are meters wide anyway.
            const VariantMesh& mesh = variantMeshes[v];
            const bool proxy = ultraDetail && mesh.casterIndexCount != 0;
            const bool ultra =
                !proxy && coarse && mesh.ultraIndexCount != 0;
            const bool low = !proxy && !ultra && mesh.lowIndexCount != 0;
            if (!meshBound) {
                cmd.setVertexBuffer(0,
                                    proxy   ? mesh.casterVertexBuffer.get()
                                    : ultra ? mesh.ultraVertexBuffer.get()
                                    : low   ? mesh.lowVertexBuffer.get()
                                            : mesh.vertexBuffer.get());
                cmd.setIndexBuffer(proxy   ? mesh.casterIndexBuffer.get()
                                   : ultra ? mesh.ultraIndexBuffer.get()
                                   : low   ? mesh.lowIndexBuffer.get()
                                           : mesh.indexBuffer.get(),
                                   rhi::IndexFormat::U32);
                meshBound = true;
            }
            const u32 indexCount = proxy   ? mesh.casterIndexCount
                                   : ultra ? mesh.ultraIndexCount
                                   : low   ? mesh.lowIndexCount
                                           : mesh.indexCount;
            cmd.setVertexBuffer(1, instancePool.buffer.get(),
                                u64(chunk.poolOffset) * sizeof(Instance));
            // Around the camera, cell by cell against the pass's volume
            // (see kFineCullRing): the first cascade is narrower than a
            // padded chunk.
            if (frustum != nullptr && extent.known &&
                ref.cheb <= kFineCullRing) {
                for (u32 r = chunk.rangeFirst[v]; r < chunk.rangeFirst[v + 1];
                     ++r) {
                    const CullRange& range = chunk.ranges[r];
                    const f32 side =
                        (extent.radial + kSwayReach) * range.maxScale;
                    if (!frustum->intersectsAabb(
                            { range.lo.x - side,
                              range.lo.y + extent.bottom * range.maxScale,
                              range.lo.z - side },
                            { range.hi.x + side,
                              range.hi.y + extent.top * range.maxScale,
                              range.hi.z + side })) {
                        continue;
                    }
                    cmd.drawIndexed(indexCount, range.count, 0, range.first);
                    frameIndices += indexCount * range.count;
                    (proxy || ultra ? frameUltraInstances
                                    : frameLowInstances) += range.count;
                }
                continue;
            }
            cmd.drawIndexed(indexCount, chunk.counts[v], 0,
                            chunk.firstInstance[v]);
            frameIndices += indexCount * chunk.counts[v];
            (proxy || ultra ? frameUltraInstances : frameLowInstances) +=
                chunk.counts[v];
        }
    }
    drawCliffsDepth(cmd, frameBindGroup, casterBindGroup, cameraPos,
                    maxChunkDistance, frustum);
}

void VegetationSystem::collectGiProps(const Vec3& center, f32 halfSpan,
                                      vector<GiProp>& out,
                                      size_t maxProps) const {
    // Nearest chunks first so the box cap keeps the props that matter.
    struct Near {
        f32 distance;
        const Chunk* chunk;
    };
    vector<Near> near;
    for (const auto& [key, chunk] : streamer.chunks) {
        if (!chunk.resident || chunk.giProps.empty()) {
            continue;
        }
        const f32 cx = (static_cast<f32>(core::chunkKeyCx(key)) + 0.5f) *
                       TerrainSystem::kChunkSize;
        const f32 cz = (static_cast<f32>(core::chunkKeyCz(key)) + 0.5f) *
                       TerrainSystem::kChunkSize;
        const f32 distance = glm::max(glm::abs(cx - center.x),
                                      glm::abs(cz - center.z));
        if (distance > halfSpan + TerrainSystem::kChunkSize) {
            continue;
        }
        near.push_back({ distance, &chunk });
    }
    std::sort(near.begin(), near.end(),
              [](const Near& a, const Near& b) {
                  return a.distance < b.distance;
              });
    for (const Near& entry : near) {
        for (const GiProp& prop : entry.chunk->giProps) {
            if (out.size() >= maxProps) {
                return;
            }
            if (glm::max(glm::abs(prop.position.x - center.x),
                         glm::abs(prop.position.z - center.z)) <= halfSpan) {
                out.push_back(prop);
            }
        }
    }
}

} // namespace render
