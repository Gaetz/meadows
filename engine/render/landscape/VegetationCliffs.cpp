// The masoned cliffs: one generated mesh per chunk (rock/Cliff.hpp),
// streamed on its own ring and drawn as a rock prop.
#include "engine/render/landscape/VegetationSystem.hpp"

#include <algorithm>
#include <tuple>

#include "engine/assets/VertexAo.hpp"
#include "engine/core/DetMath.hpp"
#include "engine/core/Clock.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/render/landscape/CliffDressing.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/terrain/PathField.hpp"
#include "engine/terrain/WaterBodies.hpp"

namespace render {

namespace {

// Per frame on a small machine; more with the workers
// (ChunkStreamer::requestBudget). Uploads go by frame time.
constexpr u32 kCliffMinRequestsPerFrame = 3;
// A block stands this much farther from a path than a prop does.
constexpr f32 kCliffPathMargin = 2.0f;

// A block stands this far back from a river's bank.
constexpr f32 kCliffBankMargin = 1.5f;

// True over a river's course in plan, whatever the height: a fall runs
// down the face in a film the depth queries read as dry, and its
// channel must stay open all the same.
bool overRiver(const WaterBodies& bodies,
               const terrain::WaterBodiesSubset& subset, f32 x, f32 z,
               f32 margin = kCliffBankMargin) {
    for (const terrain::WaterBodiesSubset::SegmentRun& run : subset.runs) {
        const vector<RiverNode>& nodes = bodies.rivers[run.river].nodes;
        for (u32 i = run.first; i < run.end; ++i) {
            const RiverNode& a = nodes[i];
            const RiverNode& b = nodes[i + 1];
            const Vec2 ab { b.x - a.x, b.z - a.z };
            const Vec2 ap { x - a.x, z - a.z };
            const f32 t = glm::clamp(
                glm::dot(ap, ab) / glm::max(glm::dot(ab, ab), 1.0e-6f), 0.0f,
                1.0f);
            const f32 reach = glm::mix(a.halfWidth, b.halfWidth, t) + margin;
            const Vec2 off = ap - ab * t;
            if (glm::dot(off, off) < reach * reach) {
                return true;
            }
        }
    }
    return false;
}

// The audit reads the stone every so far along its faces, and counts
// what stands under this headroom over a path, or over water.
constexpr f32 kAuditStep = 1.5f;
constexpr u32 kAuditMaxSteps = 10;
constexpr f32 kAuditHeadroom = 3.0f;
constexpr f32 kAuditLip = 0.8f; // rock::bakeCliff lets this much show
constexpr f32 kAuditPathHalfWidth = 2.0f;

// The ground map reaches this far past the chunk's blocks (m).
constexpr i32 kCliffGroundPad = 4;

i32 cliffRadius(f32 reach) {
    return static_cast<i32>(reach / TerrainSystem::kChunkSize) + 1;
}

} // namespace

sptr<const vector<f32>> VegetationSystem::withBoulders(
    const TerrainParams& params,
    const array<rock::RockBounds, kRockVariants>& bounds,
    const rock::CliffParams& cliffs, i32 cx, i32 cz,
    const sptr<const vector<f32>>& blocks) {
    const f32 size = TerrainSystem::kChunkSize;
    const f32 cell = terrain::GroundRelief::kCell;
    const i32 cells = static_cast<i32>(size / cell);
    const f32 x0 = static_cast<f32>(cx) * size;
    const f32 z0 = static_cast<f32>(cz) * size;
    const VariantBuckets buckets = standingProps(params, &cliffs, cx, cz);
    const PropFamilyTraits& rocks = familyTraits(PropFamily::Rock);
    std::optional<vector<f32>> tops;
    for (u32 v = rocks.first; v < rocks.end(); ++v) {
        const rock::RockBounds& fit = bounds[v - rocks.first];
        if (fit.radius <= 0.0f) {
            continue; // slot not generated: its size is unknown
        }
        for (const Instance& prop : buckets[v]) {
            // A dome over the stone's footprint. Cells of the next
            // chunk are left to it: a stone astride a border dams with
            // the half that stands here.
            const f32 radius = fit.radius * prop.positionScale.w;
            const f32 rise = fit.height * prop.positionScale.w;
            const f32 px = prop.positionScale.x - x0;
            const f32 pz = prop.positionScale.z - z0;
            const i32 i0 = glm::max(
                static_cast<i32>(std::floor((px - radius) / cell)), 0);
            const i32 i1 = glm::min(
                static_cast<i32>(std::floor((px + radius) / cell)), cells - 1);
            const i32 j0 = glm::max(
                static_cast<i32>(std::floor((pz - radius) / cell)), 0);
            const i32 j1 = glm::min(
                static_cast<i32>(std::floor((pz + radius) / cell)), cells - 1);
            for (i32 j = j0; j <= j1; ++j) {
                for (i32 i = i0; i <= i1; ++i) {
                    const f32 dx = (static_cast<f32>(i) + 0.5f) * cell - px;
                    const f32 dz = (static_cast<f32>(j) + 0.5f) * cell - pz;
                    const f32 out = (dx * dx + dz * dz) / (radius * radius);
                    if (out >= 1.0f) {
                        continue;
                    }
                    if (!tops) {
                        tops = blocks ? *blocks
                                      : vector<f32>(
                                            static_cast<size_t>(cells) * cells,
                                            terrain::GroundRelief::kNone);
                    }
                    f32& top = (*tops)[static_cast<size_t>(j) * cells +
                                       static_cast<size_t>(i)];
                    top = glm::max(top, prop.positionScale.y +
                                            rise * std::sqrt(1.0f - out));
                }
            }
        }
    }
    return tops ? std::make_shared<const vector<f32>>(std::move(*tops))
                : blocks;
}

VegetationSystem::CliffBuilt
VegetationSystem::buildChunkCliff(const TerrainParams& params,
                                  const CliffLook& look, i32 cx, i32 cz,
                                  const vector<rock::CliffForm>& lone,
                                  vector<MeshData>* made) {
    CliffBuilt built;
    const auto start = core::clockNow();
    const f32 size = TerrainSystem::kChunkSize;
    const f32 x0 = static_cast<f32>(cx) * size;
    const f32 z0 = static_cast<f32>(cz) * size;
    // Most chunks hold no steep ground: a coarse look settles it.
    constexpr f32 kProbe = 4.0f;
    // The same look tells which of the ground's stones its steep faces
    // wear: the cliff layer where the rock is exposed, the rock layer
    // elsewhere.
    u32 steep = 0;
    f32 exposed = 0.0f;
    for (f32 z = 0.5f * kProbe; z < size; z += kProbe) {
        for (f32 x = 0.5f * kProbe; x < size; x += kProbe) {
            const Vec3 n = terrain::normal(params, x0 + x, z0 + z);
            if (1.0f - n.y < look.blocks.slopeMin) {
                continue;
            }
            ++steep;
            exposed += terrain::materialWeightsAt(
                           params, x0 + x, z0 + z,
                           terrain::height(params, x0 + x, z0 + z), n)
                           .cliff;
        }
    }
    if (steep == 0) {
        return built;
    }
    built.stone = exposed > 0.5f * static_cast<f32>(steep) ? 1u : 0u;
    const f32 centreX = x0 + 0.5f * size;
    const f32 centreZ = z0 + 0.5f * size;
    const f32 baseY = terrain::height(params, centreX, centreZ);
    // The mesh's frame: the chunk's centre, x along the regional strike.
    // An instance yaw stays in [0, tau) (prop_encoding.glsl, barkLane).
    f32 yaw = terrain::beddingAt(params, centreX, centreZ);
    yaw += yaw < 0.0f ? core::kTau : 0.0f;
    yaw -= yaw >= core::kTau ? core::kTau : 0.0f;
    const f32 c = dmath::cos(yaw);
    const f32 s = dmath::sin(yaw);
    const auto worldX = [=](f32 x, f32 z) { return centreX + x * c - z * s; };
    const auto worldZ = [=](f32 x, f32 z) { return centreZ + x * s + z * c; };

    rock::CliffParams blocks = look.blocks;
    blocks.seed = core::hashU32(
        params.seed ^ core::hashU32(static_cast<u32>(cx) * 0x9e3779b9u ^
                                    static_cast<u32>(cz)));
    // The chunk's square, whichever way the frame is turned.
    blocks.halfAlong = size * 0.7072f;
    blocks.halfAcross = size * 0.7072f;
    blocks.baseHeight = baseY;
    rock::CliffGround ground;
    ground.height = [&](f32 x, f32 z) {
        return terrain::height(params, worldX(x, z), worldZ(x, z)) - baseY;
    };
    ground.normal = [&](f32 x, f32 z) {
        const Vec3 n = terrain::normal(params, worldX(x, z), worldZ(x, z));
        return Vec3 { n.x * c + n.z * s, n.y, -n.x * s + n.z * c };
    };
    ground.covers = [&](f32 x, f32 z) {
        const f32 wx = worldX(x, z);
        const f32 wz = worldZ(x, z);
        return wx >= x0 && wx < x0 + size && wz >= z0 && wz < z0 + size;
    };
    // The water near the chunk, and the overhang the audit reads.
    constexpr f32 kWaterPad = 16.0f;
    const terrain::WaterBodiesSubset rivers =
        params.water ? terrain::waterBodiesInRect(
                           *params.water, x0 - kWaterPad, z0 - kWaterPad,
                           x0 + size + kWaterPad, z0 + size + kWaterPad)
                     : terrain::WaterBodiesSubset {};
    ground.bare = [&](f32 x, f32 z) {
        const f32 wx = worldX(x, z);
        const f32 wz = worldZ(x, z);
        const f32 h = terrain::height(params, wx, wz);
        return h < params.seaLevel + 0.5f ||
               terrain::handShaped(params, wx, wz) ||
               terrain::onPath(params, wx, wz,
                               kPathClearance + kCliffPathMargin) ||
               terrain::underLocalWater(params, rivers, wx, wz, h, 0.3f) ||
               (params.water && overRiver(*params.water, rivers, wx, wz));
    };
    ground.core = [&](f32 x, f32 z) {
        const f32 wx = worldX(x, z);
        const f32 wz = worldZ(x, z);
        // Water too: a front stops short of what lies in its own cell only,
        // and the stand-off carries it over the bank of the next.
        return terrain::onPath(params, wx, wz, kPathClearance) ||
               (params.water &&
                (overRiver(*params.water, rivers, wx, wz, 0.0f) ||
                 terrain::underLocalWater(params, rivers, wx, wz,
                                          terrain::height(params, wx, wz),
                                          0.3f))) ||
               // A block rooted beside a levelled pad must not lean over it.
               (terrain::handShaped(params, wx, wz) &&
                1.0f - terrain::normal(params, wx, wz).y < look.blocks.slopeMin);
    };
    vector<rock::CliffForm> forms = lone;
    if (lone.empty() && look.plainDistance > 0.0f) {
        forms.push_back({}); // every cut, the edges left sharp
    }
    built.instance = { .positionScale = { centreX, baseY, centreZ, 1.0f },
                       .params = { yaw, 0.5f, propenc::rigidPhase(0.0f),
                                   look.reach } };
    {
        rock::CliffMesh masonry = rock::bakeCliff(blocks, ground, forms);
        built.mesh = std::move(masonry.mesh);
        for (MeshData& form : masonry.forms) {
            flagTriplanar(form);
        }
        if (made != nullptr) {
            *made = std::move(masonry.forms);
        } else if (!forms.empty()) {
            built.plain = std::move(masonry.forms.front());
        }
    }
    if (built.mesh.indices.empty() || !lone.empty()) {
        return built;
    }
    if (look.audit) {
        array<CliffFault, 3> found {
            CliffFault { CliffFault::Kind::Path },
            CliffFault { CliffFault::Kind::River },
            CliffFault { CliffFault::Kind::Lake }
        };
        const auto read = [&](const Vec3& local) {
            const f32 wx = worldX(local.x, local.z);
            const f32 wz = worldZ(local.x, local.z);
            const f32 h = terrain::height(params, wx, wz);
            const f32 over = baseY + local.y - h;
            if (over < kAuditLip) {
                return; // in the ground, or the lip the bake allows
            }
            const bool river =
                params.water && overRiver(*params.water, rivers, wx, wz, 0.0f);
            CliffFault* fault = nullptr;
            if (river) {
                fault = &found[1];
            } else if (terrain::underLocalWater(params, rivers, wx, wz, h, 0.3f)) {
                fault = &found[2];
            } else if (over < kAuditHeadroom &&
                       terrain::onPath(params, wx, wz, kAuditPathHalfWidth)) {
                fault = &found[0];
            }
            if (fault != nullptr && fault->points++ == 0) {
                fault->at = { wx, baseY + local.y, wz };
            }
        };
        const MeshData& mesh = built.mesh;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const Vec3 a = mesh.vertices[mesh.indices[i]].position;
            const Vec3 b = mesh.vertices[mesh.indices[i + 1]].position;
            const Vec3 d = mesh.vertices[mesh.indices[i + 2]].position;
            const f32 longest = glm::max(
                glm::distance(a, b),
                glm::max(glm::distance(b, d), glm::distance(d, a)));
            const u32 steps = glm::clamp(
                static_cast<u32>(std::ceil(longest / kAuditStep)), 1u,
                kAuditMaxSteps);
            for (u32 u = 0; u <= steps; ++u) {
                for (u32 v = 0; u + v <= steps; ++v) {
                    const f32 s = static_cast<f32>(u) / static_cast<f32>(steps);
                    const f32 t = static_cast<f32>(v) / static_cast<f32>(steps);
                    read(a + (b - a) * s + (d - a) * t);
                }
            }
        }
        for (const CliffFault& fault : found) {
            if (fault.points != 0) {
                built.faults.push_back(fault);
            }
        }
    }
    flagTriplanar(built.mesh);
    {
        // The blocks' tops over the chunk's square, for the water.
        const u32 cells =
            static_cast<u32>(size / terrain::GroundRelief::kCell);
        vector<f32> tops(static_cast<size_t>(cells) * cells,
                         terrain::GroundRelief::kNone);
        const MeshData& mesh = built.mesh;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            array<Vec3, 3> at;
            for (u32 k = 0; k < 3; ++k) {
                const Vec3& p = mesh.vertices[mesh.indices[i + k]].position;
                at[k] = { worldX(p.x, p.z) - x0, baseY + p.y,
                          worldZ(p.x, p.z) - z0 };
            }
            raiseTops(tops, cells, terrain::GroundRelief::kCell, at);
        }
        built.relief = std::make_shared<const vector<f32>>(std::move(tops));
    }
    const i32 half =
        static_cast<i32>(std::ceil(blocks.halfAlong)) + kCliffGroundPad;
    built.groundSize = static_cast<u32>(2 * half);
    built.ground.reserve(static_cast<size_t>(built.groundSize) *
                         built.groundSize);
    for (i32 z = -half; z < half; ++z) {
        for (i32 x = -half; x < half; ++x) {
            built.ground.push_back(ground.height(static_cast<f32>(x) + 0.5f,
                                                 static_cast<f32>(z) + 0.5f));
        }
    }
    if (look.occlusion) {
        const auto before = core::clockNow();
        assets::bakeVertexAo(built.mesh, 0.5f);
        if (!built.plain.indices.empty()) {
            assets::bakeVertexAo(built.plain, 0.5f);
        }
        built.occlusionMs =
            static_cast<f32>(core::millisecondsSince(before));
    }
    built.milliseconds = static_cast<f32>(core::millisecondsSince(start));
    return built;
}

void VegetationSystem::bindCliffGround(rhi::Device& device,
                                       CliffChunk& chunk) {
    if (chunk.ground.get().id == 0 || leafMask.get().id == 0) {
        return;
    }
    if (cliffGroundSampler.get().id == 0) {
        cliffGroundSampler = { device, device.createSampler({}) };
    }
    chunk.group = matterGroup(device, kFirstStoneSet + kCliffStones[chunk.stone],
                              chunk.ground.get(), cliffGroundSampler.get());
}

vector<VegetationSystem::CliffFault> VegetationSystem::cliffFaults() const {
    vector<CliffFault> all;
    for (const auto& [key, chunk] : cliffStreamer.chunks) {
        all.insert(all.end(), chunk.faults.begin(), chunk.faults.end());
    }
    std::sort(all.begin(), all.end(),
              [](const CliffFault& a, const CliffFault& b) {
                  if (a.points != b.points) {
                      return a.points > b.points;
                  }
                  if (a.at.x != b.at.x) {
                      return a.at.x < b.at.x;
                  }
                  return a.at.z < b.at.z;
              });
    return all;
}

void VegetationSystem::touchCliffRelief(f32 minX, f32 minZ, f32 maxX,
                                        f32 maxZ) {
    cliffReliefChanged = { glm::min(cliffReliefChanged.x, minX),
                           glm::min(cliffReliefChanged.y, minZ),
                           glm::max(cliffReliefChanged.z, maxX),
                           glm::max(cliffReliefChanged.w, maxZ) };
}

sptr<const terrain::GroundRelief>
VegetationSystem::takeCliffRelief(Vec4& changed) {
    if (cliffReliefChanged.x > cliffReliefChanged.z) {
        return nullptr;
    }
    changed = cliffReliefChanged;
    cliffReliefChanged = { 1.0e30f, 1.0e30f, -1.0e30f, -1.0e30f };
    auto relief = std::make_shared<terrain::GroundRelief>();
    relief->chunkSize = TerrainSystem::kChunkSize;
    relief->cells = static_cast<u32>(TerrainSystem::kChunkSize /
                                     terrain::GroundRelief::kCell);
    for (const auto& [key, chunk] : cliffStreamer.chunks) {
        if (chunk.relief && cliffs.enabled) {
            relief->chunks.emplace(key, chunk.relief);
        }
    }
    return relief;
}

void VegetationSystem::dropCliffs() {
    dropFarCliffs();
    // Every cliff goes: the water reads bare ground everywhere again.
    touchCliffRelief(-1.0e30f, -1.0e30f, 1.0e30f, 1.0e30f);
    cliffStreamer.invalidateAll([](CliffChunk&) {});
    stoneStreamer.invalidateAll([](CliffStones&) {});
    stoneTriangles = 0;
    cliffChunks = 0;
    cliffTriangles = 0;
}

void VegetationSystem::updateCliffs(rhi::Device& device,
                                    const TerrainParams& params,
                                    const Vec3& cameraPos,
                                    bool holdRequests) {
    cliffCamera = cameraPos;
    // The stones turned off (0) stay as they are, for an instant A/B.
    CliffLook wanted = cliffs;
    if (wanted.stoneDistance <= 0.0f) {
        wanted.stoneDistance = cliffsBuilt.stoneDistance;
    }
    if (!(wanted == cliffsBuilt)) {
        // What gathers round the blocks (dressCliffs) goes with them.
        const bool moved = cliffs.enabled != cliffsBuilt.enabled ||
                           !(cliffs.blocks == cliffsBuilt.blocks);
        cliffsBuilt = wanted;
        if (moved) {
            // Never the live fade: update() scatters the ring again.
            scatteredFadeEnd = glm::min(scatteredFadeEnd, 0.0f);
        }
        dropCliffs();
    }
    if (!cliffs.enabled) {
        return;
    }
    updateFarCliffs(device, params, cameraPos, holdRequests);
    updateStones(device, params, cameraPos, holdRequests);
    cliffStreamer.pump(cliffStreamer.kUploadCountCap,
                       cliffStreamer.kUploadMsBudget,
                       [&](u64 key, auto& built) {
        const auto it = cliffStreamer.chunks.find(key);
        if (it == cliffStreamer.chunks.end() || it->second.resident) {
            return false;
        }
        if (it->second.stale) {
            cliffStreamer.chunks.erase(it);
            return false;
        }
        CliffChunk& chunk = it->second;
        chunk.resident = true;
        chunk.relief = built.payload.relief;
        if (chunk.relief) {
            const f32 size = TerrainSystem::kChunkSize;
            const f32 x0 = static_cast<f32>(built.cx) * size;
            const f32 z0 = static_cast<f32>(built.cz) * size;
            touchCliffRelief(x0, z0, x0 + size, z0 + size);
        }
        const MeshData& mesh = built.payload.mesh;
        if (mesh.indices.empty()) {
            return false; // no steep ground here: nothing uploaded
        }
        if (built.payload.milliseconds > 150.0f) {
            LOG_WARN("Cliff masonry: chunk {} {} took {:.0f} ms, {:.0f} "
                     "of them baking occlusion ({} triangles)",
                     built.cx, built.cz, built.payload.milliseconds,
                     built.payload.occlusionMs, mesh.indices.size() / 3);
        }
        chunk.stone = built.payload.stone;
        chunk.faults = built.payload.faults;
        uploadMeshBuffers(device, mesh, chunk.vertices, chunk.indices,
                          chunk.indexCount);
        if (!built.payload.plain.indices.empty()) {
            uploadMeshBuffers(device, built.payload.plain, chunk.plainVertices,
                              chunk.plainIndices, chunk.plainIndexCount);
        }
        chunk.instance = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Vertex, .size = sizeof(Instance) },
            &built.payload.instance) };
        Instance over = built.payload.instance;
        over.params.z = -glm::max(cliffsBuilt.stoneDistance, 60.0f);
        chunk.overStones = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Vertex, .size = sizeof(Instance) },
            &over) };
        const f32 baseY = built.payload.instance.positionScale.y;
        if (built.payload.groundSize != 0) {
            chunk.ground = { device, device.createTexture(
                { .width = built.payload.groundSize,
                  .height = built.payload.groundSize,
                  .format = rhi::TextureFormat::R16F,
                  .filter = rhi::FilterMode::Linear,
                  .usage = rhi::TextureUsage_Sampled },
                built.payload.ground.data()) };
            bindCliffGround(device, chunk);
        }
        chunk.minY = 1.0e30f;
        chunk.maxY = -1.0e30f;
        for (const MeshVertex& v : mesh.vertices) {
            chunk.minY = glm::min(chunk.minY, baseY + v.position.y);
            chunk.maxY = glm::max(chunk.maxY, baseY + v.position.y);
        }
        return true;
    });

    const i32 camCx =
        core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz =
        core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    const i32 radius = cliffRadius(cliffs.reach);
    if (!holdRequests) {
        cliffStreamer.requestMissing(
            camCx, camCz, radius,
            cliffStreamer.requestBudget(kCliffMinRequestsPerFrame),
            [&](i32 cx, i32 cz, i32, i32) {
                return !cliffStreamer.chunks.contains(core::chunkKey(cx, cz));
            },
            [&](i32 cx, i32 cz, i32, i32) {
                cliffStreamer.chunks.emplace(core::chunkKey(cx, cz),
                                             CliffChunk {});
                cliffStreamer.enqueueBuild(
                    cx, cz,
                    [params, look = cliffs, bounds = boulderBoundsTable, cx,
                     cz] {
                        CliffBuilt built =
                            buildChunkCliff(params, look, cx, cz);
                        built.relief = withBoulders(params, bounds, look.blocks,
                                                    cx, cz,
                                                    built.relief);
                        return built;
                    });
            });
    }
    cliffStreamer.evictFar(camCx, camCz, radius + 1, [](CliffChunk&) {});

    cliffChunks = 0;
    cliffTriangles = 0;
    for (const auto& [key, chunk] : cliffStreamer.chunks) {
        if (chunk.indexCount != 0) {
            ++cliffChunks;
            cliffTriangles += chunk.indexCount / 3;
        }
    }
}

void VegetationSystem::updateStones(rhi::Device& device,
                                    const TerrainParams& params,
                                    const Vec3& cameraPos,
                                    bool holdRequests) {
    if (cliffs.stoneDistance <= 0.0f || cliffs.blocks.fracture.depth <= 0.0f) {
        return;
    }
    // A chunk's stones weigh as much as a ring edge of anything else.
    constexpr u32 kUploads = 1;
    constexpr u32 kRequests = 1;
    stoneStreamer.pump(kUploads, 0.0, [&](u64 key, auto& built) {
        const auto it = stoneStreamer.chunks.find(key);
        if (it == stoneStreamer.chunks.end() || it->second.resident) {
            return false;
        }
        if (it->second.stale) {
            stoneStreamer.chunks.erase(it);
            return false;
        }
        CliffStones& stones = it->second;
        stones.resident = true;
        if (built.payload.sharp.indices.empty()) {
            return false;
        }
        for (const auto& [mesh, form] :
             { std::pair { &built.payload.sharp, &stones.sharp },
               std::pair { &built.payload.rounded, &stones.rounded } }) {
            uploadMeshBuffers(device, *mesh, form->vertices, form->indices,
                              form->indexCount);
        }
        return true;
    });
    const i32 camCx =
        core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz =
        core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    const i32 radius = cliffRadius(cliffs.stoneDistance);
    if (!holdRequests) {
        stoneStreamer.requestMissing(
            camCx, camCz, radius, kRequests,
            [&](i32 cx, i32 cz, i32, i32) {
                // Where the blocks turned out to be, and only there.
                const u64 key = core::chunkKey(cx, cz);
                const auto blocks = cliffStreamer.chunks.find(key);
                return blocks != cliffStreamer.chunks.end() &&
                       blocks->second.indexCount != 0 &&
                       !stoneStreamer.chunks.contains(key);
            },
            [&](i32 cx, i32 cz, i32, i32) {
                stoneStreamer.chunks.emplace(core::chunkKey(cx, cz),
                                             CliffStones {});
                stoneStreamer.enqueueBuild(
                    cx, cz, [params, look = cliffs, cx, cz] {
                        vector<MeshData> made;
                        buildChunkCliff(params, look, cx, cz,
                                        { { .fractured = true },
                                          { .bevels = true,
                                            .fractured = true } },
                                        &made);
                        CliffStonesBuilt stones;
                        if (made.size() == 2) {
                            stones.sharp = std::move(made[0]);
                            stones.rounded = std::move(made[1]);
                        }
                        return stones;
                    });
            });
    }
    stoneStreamer.evictFar(camCx, camCz, radius + 1, [](CliffStones&) {});
    stoneTriangles = 0;
    for (const auto& [key, stones] : stoneStreamer.chunks) {
        stoneTriangles += stones.sharp.indexCount / 3;
    }
}

const VegetationSystem::CliffStones*
VegetationSystem::stonesOf(u64 key) const {
    const auto it = stoneStreamer.chunks.find(key);
    return cliffs.stoneDistance > 0.0f && it != stoneStreamer.chunks.end() &&
                   it->second.sharp.indexCount != 0
               ? &it->second
               : nullptr;
}

u32 VegetationSystem::drawCliffChunk(rhi::CommandBuffer& cmd, u64 key,
                                     const CliffChunk& chunk, const Vec3& eye,
                                     const std::function<void(bool)>& wear)
    const {
    const bool caster = !wear;
    const f32 size = TerrainSystem::kChunkSize;
    const f32 x0 = static_cast<f32>(core::chunkKeyCx(key)) * size;
    const f32 z0 = static_cast<f32>(core::chunkKeyCz(key)) * size;
    const f32 dx = x0 + 0.5f * size - eye.x;
    const f32 dz = z0 + 0.5f * size - eye.z;
    u32 drawn = 0;
    // The stones, up to where the last of the chunk is whole blocks again;
    // the blocks over them, from where the first is. The blocks overhang
    // the chunk's square.
    constexpr f32 kPad = 8.0f;
    const CliffStones* stones = stonesOf(key);
    const f32 from = glm::max(cliffs.stoneDistance, 60.0f);
    if (stones != nullptr) {
        const Vec2 near { glm::clamp(eye.x, x0 - kPad, x0 + size + kPad),
                          glm::clamp(eye.z, z0 - kPad, z0 + size + kPad) };
        const Vec2 off = glm::max(
            glm::abs(Vec2 { x0 - kPad, z0 - kPad } - Vec2 { eye.x, eye.z }),
            glm::abs(Vec2 { x0 + size + kPad, z0 + size + kPad } -
                     Vec2 { eye.x, eye.z }));
        const f32 nearest = glm::distance(near, Vec2 { eye.x, eye.z });
        if (nearest > from) {
            stones = nullptr;
        } else {
            const CliffStones::Form& form =
                !caster && nearest < cliffs.roundedDistance ? stones->rounded
                                                            : stones->sharp;
            if (wear) {
                wear(true);
            }
            cmd.setVertexBuffer(0, form.vertices.get());
            cmd.setIndexBuffer(form.indices.get(), rhi::IndexFormat::U32);
            cmd.setVertexBuffer(1, chunk.instance.get());
            cmd.drawIndexed(form.indexCount, 1, 0, 0);
            drawn += form.indexCount;
            // A caster is one or the other: the blocks would shade the
            // stones that lie inside them. And a chunk near all over has
            // nothing left of its blocks.
            if (caster || glm::length(off) < 0.86f * from) {
                return drawn;
            }
        }
    }
    if (wear) {
        const f32 whole = 0.86f * cliffs.reach;
        wear(stones == nullptr && dx * dx + dz * dz < whole * whole);
    }
    const bool plain =
        chunk.plainIndexCount != 0 &&
        dx * dx + dz * dz > cliffs.plainDistance * cliffs.plainDistance;
    cmd.setVertexBuffer(0, plain ? chunk.plainVertices.get()
                                 : chunk.vertices.get());
    cmd.setIndexBuffer(plain ? chunk.plainIndices.get() : chunk.indices.get(),
                       rhi::IndexFormat::U32);
    cmd.setVertexBuffer(1, stones != nullptr ? chunk.overStones.get()
                                             : chunk.instance.get());
    const u32 count = plain ? chunk.plainIndexCount : chunk.indexCount;
    cmd.drawIndexed(count, 1, 0, 0);
    return drawn + count;
}

VegetationSystem::CliffSolid
VegetationSystem::chunkCliffSolid(const TerrainParams& params,
                                  const rock::CliffParams& blocks, i32 cx,
                                  i32 cz, bool stones) {
    CliffLook look;
    look.blocks = blocks;
    vector<MeshData> made;
    const CliffBuilt built = buildChunkCliff(
        params, look, cx, cz, { { .fractured = stones } }, &made);
    CliffSolid solid;
    if (made.empty() || made.front().indices.empty()) {
        return solid;
    }
    const MeshData& mesh = stones ? made.front() : built.mesh;
    const Vec3 origin { built.instance.positionScale };
    const f32 c = dmath::cos(built.instance.params.x);
    const f32 s = dmath::sin(built.instance.params.x);
    solid.vertices.reserve(mesh.vertices.size());
    for (const MeshVertex& v : mesh.vertices) {
        const Vec3& p = v.position;
        solid.vertices.push_back({ origin.x + p.x * c - p.z * s,
                                   origin.y + p.y,
                                   origin.z + p.x * s + p.z * c });
    }
    solid.indices = mesh.indices;
    return solid;
}

bool VegetationSystem::cliffInside(const Frustum& frustum, u64 key,
                                   const CliffChunk& chunk) {
    // The blocks stand a few metres proud of their chunk's ground.
    constexpr f32 kPad = 8.0f;
    const f32 size = TerrainSystem::kChunkSize;
    const f32 x0 = static_cast<f32>(core::chunkKeyCx(key)) * size;
    const f32 z0 = static_cast<f32>(core::chunkKeyCz(key)) * size;
    return frustum.intersectsAabb(
        { x0 - kPad, chunk.minY, z0 - kPad },
        { x0 + size + kPad, chunk.maxY, z0 + size + kPad });
}

void VegetationSystem::drawCliffs(rhi::CommandBuffer& cmd,
                                  std::optional<PropSurface>& surface,
                                  const Frustum* frustum,
                                  const std::unordered_set<u64>* occluded) {
    if (!cliffs.enabled || cliffChunks == 0 || showcaseCount != 0) {
        return;
    }
    const f32 size = TerrainSystem::kChunkSize;
    const f32 reach = cliffs.reach + size;
    for (u32 stone = 0; stone < kCliffStones.size(); ++stone) {
        const MatterPush push =
            stonePush({ true, glm::radians(cliffs.blocks.dipDeg),
                        kCliffStones[stone], 1.0f, 1.0f, 1.0f, 1.0f,
                        1.0f });
        rhi::BindGroupHandle group;
        // The groups after the pipeline: they are bound in its layout.
        const std::function<void(bool)> wear = [&](bool solid) {
            useSurface(cmd, solid ? PropSurface::Wall : PropSurface::Stone,
                       surface);
            if (group.id != 0) {
                cmd.setBindGroup(1, group);
            }
            cmd.setPushConstants(&push, sizeof(push));
        };
        // The nearest first: what stands before hides what stands behind.
        vector<std::tuple<f32, u64, const CliffChunk*>> order;
        for (const auto& [key, chunk] : cliffStreamer.chunks) {
            if (chunk.indexCount == 0 || chunk.stone != stone) {
                continue;
            }
            const f32 dx =
                (static_cast<f32>(core::chunkKeyCx(key)) + 0.5f) * size -
                cliffCamera.x;
            const f32 dz =
                (static_cast<f32>(core::chunkKeyCz(key)) + 0.5f) * size -
                cliffCamera.z;
            if (dx * dx + dz * dz > reach * reach ||
                (frustum != nullptr && !cliffInside(*frustum, key, chunk)) ||
                (occluded != nullptr && occluded->contains(key))) {
                continue;
            }
            order.emplace_back(dx * dx + dz * dz, key, &chunk);
        }
        std::sort(order.begin(), order.end());
        for (const auto& [away, key, at] : order) {
            const CliffChunk& chunk = *at;
            // Its own group: the stone, with its ground map.
            group = chunk.group.get().id != 0 ? chunk.group.get()
                                              : cliffGroups[stone].get();
            frameIndices += drawCliffChunk(cmd, key, chunk, cliffCamera, wear);
        }
    }
    drawFarCliffs(cmd, surface, frustum, occluded);
    cmd.setBindGroup(1, leafMaskGroup);
}

void VegetationSystem::drawCliffsDepth(rhi::CommandBuffer& cmd,
                                       const Vec3& cameraPos,
                                       i32 maxChunkDistance,
                                       const Frustum* frustum) {
    if (!cliffs.enabled || cliffChunks == 0) {
        return;
    }
    const f32 size = TerrainSystem::kChunkSize;
    const i32 camCx = core::chunkCoordOf(cameraPos.x, size);
    const i32 camCz = core::chunkCoordOf(cameraPos.z, size);
    for (const auto& [key, chunk] : cliffStreamer.chunks) {
        if (chunk.indexCount == 0) {
            continue;
        }
        const i32 cx = core::chunkKeyCx(key);
        const i32 cz = core::chunkKeyCz(key);
        if (std::max(std::abs(cx - camCx), std::abs(cz - camCz)) >
            maxChunkDistance) {
            continue;
        }
        if (frustum != nullptr && !cliffInside(*frustum, key, chunk)) {
            continue;
        }
        frameIndices += drawCliffChunk(cmd, key, chunk, cameraPos, {});
    }
}

} // namespace render
