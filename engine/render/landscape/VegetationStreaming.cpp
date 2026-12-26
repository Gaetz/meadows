// Lifecycle + streaming: instance pool, create/destroy/regenerate,
// chunk invalidation and the per-frame update (ring requests, scatter
// jobs, uploads). Split from VegetationSystem.cpp (one TU per trade).
#include "engine/render/landscape/VegetationSystem.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <string_view>

#include "engine/core/Hash.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/render/MeshVertexLayout.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/assets/VertexAoCache.hpp"
#include "engine/terrain/WaterSim.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/render/PipelinePresets.hpp"


namespace render {

namespace {

// Marks one family's instances as textured props (the scanned-rock A/B:
// the scatter itself places generated, untextured rocks).
void flagTextured(VegetationSystem::VariantBuckets& buckets,
                  VegetationSystem::PropFamily family) {
    const auto& traits = VegetationSystem::familyTraits(family);
    for (u32 v = traits.first; v < traits.end(); ++v) {
        for (VegetationSystem::Instance& instance : buckets[v]) {
            instance.params.w = propenc::texturedFade(instance.params.w);
        }
    }
}

} // namespace

u32 VegetationSystem::InstancePool::alloc(u32 size) {
    for (size_t i = 0; i < freeBlocks.size(); ++i) {
        if (freeBlocks[i].size < size) {
            continue; // first fit
        }
        const u32 offset = freeBlocks[i].offset;
        if (freeBlocks[i].size == size) {
            freeBlocks.erase(freeBlocks.begin() +
                             static_cast<std::ptrdiff_t>(i));
        } else {
            freeBlocks[i].offset += size;
            freeBlocks[i].size -= size;
        }
        return offset;
    }
    return kNoOffset;
}

void VegetationSystem::InstancePool::tick() {
    for (const Block& cooled : cooling[1]) {
        // Sorted insert + coalesce with both neighbors.
        auto it = std::lower_bound(
            freeBlocks.begin(), freeBlocks.end(), cooled,
            [](const Block& a, const Block& b) {
                return a.offset < b.offset;
            });
        it = freeBlocks.insert(it, cooled);
        if (it + 1 != freeBlocks.end() &&
            it->offset + it->size == (it + 1)->offset) {
            it->size += (it + 1)->size;
            it = freeBlocks.erase(it + 1) - 1;
        }
        if (it != freeBlocks.begin() &&
            (it - 1)->offset + (it - 1)->size == it->offset) {
            (it - 1)->size += it->size;
            freeBlocks.erase(it);
        }
    }
    cooling[1] = std::move(cooling[0]);
    cooling[0].clear();
}

void VegetationSystem::create(rhi::Device& device, ShaderLibrary& shaders,
                              core::JobSystem& jobSystem, u32 terrainSeed) {
    streamer.create(jobSystem, "vegScatter");
    cliffStreamer.create(jobSystem, "cliffMasonry");
    stoneStreamer.create(jobSystem, "cliffStones");
    farCliffStreamer.create(jobSystem, "farCliffs");
    meshSeed = terrainSeed;
    instancePool.buffer = { device, device.createBuffer(
        { .usage = rhi::BufferUsage::Vertex,
          .size = u64(InstancePool::kCapacity) * sizeof(Instance) },
        nullptr) };
    instancePool.freeBlocks = { { 0, InstancePool::kCapacity } };
    createVariantMeshes(device, terrainSeed);
    rebuildLeafMask(device);
    const std::set<std::string_view> surfaces { std::begin(kSurfaceShaders),
                                                std::end(kSurfaceShaders) };
    for (const std::string_view named : surfaces) {
        const str shader { named };
        shaders.load(shader, { render::kFrameUbo },
                     { { "uLeafMask", 0 },
                       { "uShadowMap", 1 },
                       { "uPropNormal", 12 },
                       { "uTerrainShade0", 4 },
                       { "uTerrainShade1", 5 },
                       { "uTerrainLight", 7 },
                       { "uScreenGi", 3 },
                       { "uBark", 13 },
                       { "uBarkNrm", 14 },
                       { "uGroundSplat", 17 },
                       { "uGroundSplatNormal", 18 },
                       { "uFireScorch", 10 } },
                     "tree"); // one vertex stage
    }
    buildPipeline(device, shaders);
    shaders.load(kPropCasterShader, { render::kFrameUbo, render::kShadowUbo },
                 { { "uLeafMask", 0 }, { "uFireScorch", 10 } });
    buildCasterPipeline(device, shaders);
}


void VegetationSystem::destroy(rhi::Device& device) {
    streamer.invalidateAll([](Chunk&) {});
    dropCliffs();
    cliffGroups = {};
    instancePool = {};
    instances = 0;
    showcaseInstances.reset();
    showcaseCount = 0;
    reseedJob.reset(); // a worker still running keeps its own copy
    reseedQueued = false;
    for (WatchedPipeline& pipeline : surfacePipelines) {
        pipeline.reset();
    }
    casterPipeline.reset();
    cliffCasterPipeline.reset();
    leafMaskGroup.reset();
    leafMaskSampler.reset();
    leafMask.reset();
    destroyVariantMeshes(device);
}

void VegetationSystem::regenerate(rhi::Device& device, u32 terrainSeed) {
    streamer.invalidateAll([&](Chunk& chunk) {
        if (chunk.resident && chunk.total > 0 &&
            chunk.poolOffset != kNoOffset) {
            instancePool.free(chunk.poolOffset, chunk.total);
        }
    });
    instances = 0;
    dropCliffs();
    meshSeed = terrainSeed;
    destroyVariantMeshes(device);
    createVariantMeshes(device, terrainSeed);
}

void VegetationSystem::invalidateChunks(rhi::Device& device,
                                        const vector<u64>& keys) {
    (void)device;
    // The shared variant meshes are height-independent — only per-chunk scatter
    // is dropped so props re-seat on the new terrain.
    for (const u64 key : keys) {
        if (const auto stones = stoneStreamer.chunks.find(key);
            stones != stoneStreamer.chunks.end()) {
            if (stones->second.resident) {
                stoneStreamer.chunks.erase(stones);
            } else {
                stones->second.stale = true;
            }
        }
        if (const auto cliff = cliffStreamer.chunks.find(key);
            cliff != cliffStreamer.chunks.end()) {
            if (cliff->second.resident) {
                cliffStreamer.chunks.erase(cliff);
            } else {
                cliff->second.stale = true;
            }
        }
        const auto it = streamer.chunks.find(key);
        if (it == streamer.chunks.end()) {
            continue;
        }
        if (!it->second.resident) {
            // Build in flight against the OLD terrain: mark it — the
            // pump discards the landing payload and re-requests.
            it->second.stale = true;
            continue;
        }
        if (it->second.total > 0 && it->second.poolOffset != kNoOffset) {
            instancePool.free(it->second.poolOffset, it->second.total);
        }
        instances -= it->second.total;
        // update() re-requests + re-scatters with new heights.
        streamer.chunks.erase(it);
    }
}

void VegetationSystem::update(rhi::Device& device, const TerrainParams& params,
                              const Vec3& cameraPos, bool holdRequests) {
    frameIndices = 0; // the frame's draw*() calls sum into these
    frameHighInstances = 0;
    frameLowInstances = 0;
    frameUltraInstances = 0;
    pumpReseed(device); // async reseed landing point (main thread)
    if (barkGroupsDirty) {
        barkGroupsDirty = false;
        rebuildTreeBarkGroups(device);
    }
    if (showcaseCount != 0) {
        return; // showcase replaces the streamed scatter entirely
    }
    updateCliffs(device, params, cameraPos, holdRequests);
    // Radius change: resident chunks baked their fade-out PER INSTANCE
    // at scatter while the far impostors' fade-in reads the live
    // uniform — a live change would leave a treeless band until
    // natural eviction. Drop the ring, re-scatter at the new fade.
    const f32 fadeNow = treeFadeEnd();
    if (scatteredFadeEnd >= 0.0f && fadeNow != scatteredFadeEnd) {
        streamer.invalidateAll([&](Chunk& chunk) {
            if (chunk.resident && chunk.total > 0 &&
                chunk.poolOffset != kNoOffset) {
                instancePool.free(chunk.poolOffset, chunk.total);
            }
        });
        instances = 0;
    }
    scatteredFadeEnd = fadeNow;
    instancePool.tick(); // two-frame-cooled blocks become reusable
    // Budgeted uploads (U3-1: ring mechanics in core::ChunkStreamer; this lambda
    // is the vegetation-specific accept — variant packing + GPU upload
    // into the pooled instance buffer).
    streamer.pump(streamer.kUploadCountCap, streamer.kUploadMsBudget,
                  [&](u64 key, auto& built) {
        const auto it = streamer.chunks.find(key);
        if (it == streamer.chunks.end() || it->second.resident) {
            return false;
        }
        if (it->second.stale) {
            // Scattered against terrain/water that changed mid-flight:
            // drop the payload, the ring re-requests with fresh params.
            streamer.chunks.erase(it);
            return false;
        }
        // Round a cliff that is already there, what its blocks left of the
        // scatter and what gathers at their foot (dressCliffs).
        const auto cliff = cliffStreamer.chunks.find(key);
        const bool dressed = cliff != cliffStreamer.chunks.end() &&
                             cliff->second.dressed != nullptr;
        if (!landProps(device, key, it->second,
                       dressed ? VariantBuckets { *cliff->second.dressed }
                               : std::move(built.payload))) {
            streamer.chunks.erase(it); // re-detected and re-requested
            return false;
        }
        return true;
    });

    // (giProps live in the Chunk: eviction frees them with it.)

    // Request missing chunks — nearest first, budgeted (the rest is
    // re-detected next frame; the state IS the queue). See TerrainSystem:
    // the unbudgeted ring edge was part of the fast-travel stutter.
    const i32 camCx = core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz = core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    plantRingFull = !holdRequests;
    if (!holdRequests) {
        streamer.requestMissing(
            camCx, camCz, viewRadius,
            streamer.requestBudget(kMinRequestsPerFrame),
            [&](i32 cx, i32 cz, i32, i32) {
                return !streamer.chunks.contains(core::chunkKey(cx, cz));
            },
            [&](i32 cx, i32 cz, i32, i32) {
                streamer.chunks.emplace(core::chunkKey(cx, cz), Chunk {});
                plantRingFull = false;
                const f32 fade = treeFadeEnd();
                streamer.enqueueBuild(
                    cx, cz, [params, cx, cz, fade] {
                        VariantBuckets buckets =
                            scatterProps(params, cx, cz, fade);
                        return buckets;
                    });
            });
    }

    // Evict beyond hysteresis.
    streamer.evictFar(camCx, camCz, viewRadius + 1, [&](Chunk& chunk) {
        if (chunk.resident) {
            if (chunk.total > 0 && chunk.poolOffset != kNoOffset) {
                instancePool.free(chunk.poolOffset, chunk.total);
            }
            instances -= chunk.total;
        }
    });
}

bool VegetationSystem::landProps(rhi::Device& device, u64 key, Chunk& chunk,
                                 VariantBuckets props) {
    // The ring's fade may have moved since the props were made.
    const PropFamilyTraits& trees = familyTraits(PropFamily::Tree);
    for (u32 v = trees.first; v < trees.end(); ++v) {
        for (Instance& tree : props[v]) {
            tree.params.w = treeFadeEnd();
        }
    }
    if (scannedRocks) {
        flagTextured(props, PropFamily::Rock);
        flagTextured(props, PropFamily::Pebble);
    }
    const u32 oldOffset = chunk.poolOffset;
    const u32 oldTotal = chunk.resident ? chunk.total : 0;
    vector<Instance> packed;
    chunk.giProps.clear();
    chunk.lowPlants.clear();
    chunk.ranges.clear();
    // The cell of an instance in its chunk (fine culling): a
    // variant's instances are packed cell by cell.
    const f32 chunkX0 = static_cast<f32>(core::chunkKeyCx(key)) *
                        TerrainSystem::kChunkSize;
    const f32 chunkZ0 = static_cast<f32>(core::chunkKeyCz(key)) *
                        TerrainSystem::kChunkSize;
    const auto cellOf = [&](const Instance& instance) {
        const f32 perCell =
            TerrainSystem::kChunkSize / static_cast<f32>(kCullCells);
        const i32 last = static_cast<i32>(kCullCells) - 1;
        const i32 cellX = glm::clamp(
            static_cast<i32>(std::floor(
                (instance.positionScale.x - chunkX0) / perCell)),
            0, last);
        const i32 cellZ = glm::clamp(
            static_cast<i32>(std::floor(
                (instance.positionScale.z - chunkZ0) / perCell)),
            0, last);
        return static_cast<u32>(cellZ) * kCullCells +
               static_cast<u32>(cellX);
    };
    for (u32 v = 0; v < kVariantCount; ++v) {
        std::stable_sort(props[v].begin(), props[v].end(),
                         [&](const Instance& a, const Instance& b) {
                             return cellOf(a) < cellOf(b);
                         });
        chunk.firstInstance[v] = static_cast<u32>(packed.size());
        chunk.counts[v] = static_cast<u32>(props[v].size());
        chunk.rangeFirst[v] = static_cast<u16>(chunk.ranges.size());
        u32 inCell = kCullCells * kCullCells; // none yet
        for (u32 k = 0; k < chunk.counts[v]; ++k) {
            const Instance& instance = props[v][k];
            const Vec3 at { instance.positionScale };
            const f32 scale = std::abs(instance.positionScale.w);
            const u32 cell = cellOf(instance);
            if (cell != inCell) {
                inCell = cell;
                chunk.ranges.push_back(
                    { chunk.firstInstance[v] + k, 0, at, at, scale });
            }
            CullRange& range = chunk.ranges.back();
            ++range.count;
            range.lo = glm::min(range.lo, at);
            range.hi = glm::max(range.hi, at);
            range.maxScale = glm::max(range.maxScale, scale);
        }
        chunk.reach[v] = 0.0f;
        chunk.maxScale[v] = 0.0f;
        for (u32 r = chunk.rangeFirst[v]; r < chunk.ranges.size(); ++r) {
            chunk.maxScale[v] =
                glm::max(chunk.maxScale[v], chunk.ranges[r].maxScale);
        }
        for (const Instance& instance : props[v]) {
            // |w|: the textured flag rides the sign (PropEncoding).
            chunk.reach[v] =
                glm::max(chunk.reach[v], std::abs(instance.params.w));
        }
        const PropFamily family = familyOf(v);
        if (family == PropFamily::Bush || family == PropFamily::Plant ||
            family == PropFamily::Mass) {
            for (Instance& instance : props[v]) {
                instance.params.x = propenc::lowPlantYaw(instance.params.x);
                chunk.lowPlants.push_back(
                    { static_cast<u32>(packed.size()) +
                          static_cast<u32>(&instance -
                                           props[v].data()),
                      instance.positionScale.w,
                      Vec3 { instance.positionScale } });
            }
        }
        packed.insert(packed.end(), props[v].begin(),
                      props[v].end());
        // The compact CPU copy for the GI injection boxes (and the
        // tree-fire lookup), for the families the table injects.
        const u8 kind = traitsOf(v).giKind;
        if (kind == kNoGiKind) {
            continue;
        }
        for (const Instance& instance : props[v]) {
            chunk.giProps.push_back(
                { Vec3 { instance.positionScale },
                  instance.positionScale.w, kind,
                  static_cast<u8>(v) });
        }
    }
    chunk.rangeFirst[kVariantCount] =
        static_cast<u16>(chunk.ranges.size());
    chunk.total = static_cast<u32>(packed.size());
    if (chunk.total > 0) {
        const u32 offset = instancePool.alloc(chunk.total);
        if (offset == kNoOffset) {
            LOG_WARN("VegetationSystem: instance pool full — chunk "
                     "scatter dropped");
            return false;
        }
        device.updateBuffer(instancePool.buffer.get(), packed.data(),
                            packed.size() * sizeof(Instance),
                            u64(offset) * sizeof(Instance));
        chunk.poolOffset = offset;
        chunk.minY = packed[0].positionScale.y;
        chunk.maxY = chunk.minY;
        for (const Instance& instance : packed) {
            chunk.minY = glm::min(chunk.minY, instance.positionScale.y);
            chunk.maxY = glm::max(chunk.maxY, instance.positionScale.y);
        }
    }
    if (chunk.total == 0) {
        chunk.poolOffset = kNoOffset;
    }
    // The block it drew until now, once the new one is in place.
    if (oldTotal > 0 && oldOffset != kNoOffset) {
        instancePool.free(oldOffset, oldTotal);
        instances -= oldTotal;
    }
    chunk.resident = true;
    instances += chunk.total;
    return true;
}

void VegetationSystem::hideDrowned(rhi::Device& device,
                                   const terrain::WaterSimSnapshot* sim) {
    // A chunk's turn comes twice a second: the water is slower than that.
    constexpr u32 kTurns = 30;
    // Apart, or a wavelet at the shore would blink a shrub.
    constexpr f32 kDrowned = 0.20f; // m over its foot
    constexpr f32 kClear = 0.08f;
    drownTurn = (drownTurn + 1) % kTurns;
    if (sim == nullptr || sim->depth.empty()) {
        return;
    }
    const auto& grid = sim->spec;
    const f32 span = static_cast<f32>(grid.n) * grid.texelSize;
    for (auto& [key, chunk] : streamer.chunks) {
        if (!chunk.resident || chunk.lowPlants.empty() ||
            core::hashU32(static_cast<u32>(key ^ (key >> 32))) % kTurns !=
                drownTurn) {
            continue;
        }
        const f32 x0 = static_cast<f32>(core::chunkKeyCx(key)) *
                       TerrainSystem::kChunkSize;
        const f32 z0 = static_cast<f32>(core::chunkKeyCz(key)) *
                       TerrainSystem::kChunkSize;
        if (x0 > grid.originX + span || z0 > grid.originZ + span ||
            x0 + TerrainSystem::kChunkSize < grid.originX ||
            z0 + TerrainSystem::kChunkSize < grid.originZ) {
            continue;
        }
        for (Chunk::LowPlant& plant : chunk.lowPlants) {
            const i32 cx = static_cast<i32>(
                std::floor((plant.foot.x - grid.originX) / grid.texelSize + 0.5f));
            const i32 cz = static_cast<i32>(
                std::floor((plant.foot.z - grid.originZ) / grid.texelSize + 0.5f));
            if (cx < 0 || cz < 0 || cx >= static_cast<i32>(grid.n) ||
                cz >= static_cast<i32>(grid.n)) {
                continue;
            }
            const f32 depth =
                sim->depth[static_cast<size_t>(cz) * grid.n +
                           static_cast<size_t>(cx)];
            const bool hidden = plant.hidden ? depth > kClear : depth > kDrowned;
            if (hidden == plant.hidden) {
                continue;
            }
            plant.hidden = hidden;
            const Vec4 placed { plant.foot, hidden ? 0.0f : plant.scale };
            device.updateBuffer(
                instancePool.buffer.get(), &placed, sizeof(placed),
                u64(chunk.poolOffset + plant.slot) * sizeof(Instance) +
                    offsetof(Instance, positionScale));
        }
    }
}

} // namespace render
