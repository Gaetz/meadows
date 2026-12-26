// The cliffs far away: past the reach of the masoned blocks
// (VegetationCliffs.cpp) the same blocks are drawn as one mesh per tile,
// in a lighter form (rock::CliffForm).
#include "engine/render/landscape/VegetationSystem.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "engine/assets/MeshSimplify.hpp"
#include "engine/core/Clock.hpp"
#include "engine/core/DetMath.hpp"
#include "engine/core/DiskCache.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/TerrainShadeMap.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

namespace {

// A face this deep in the ground is left out: deeper than the coarser
// ground drawn at these distances ever falls below the true one.
constexpr f32 kFarBuried = 3.0f;
// Tiles baking at once: each one bakes the blocks of all its chunks.
// The far blocks take the ground's snow, grass and tint from its map.
static_assert(VegetationSystem::FarCliffLook {}.reach +
                  2.0f * TerrainSystem::kChunkSize <=
              TerrainShadeMap::kReach);
constexpr u32 kFarInFlight = 2;
constexpr const char* kFarCacheExtension = ".fcl";
constexpr u32 kFarUploadsPerFrame = 1;
constexpr u32 kFarCacheVersion = 18;

// Where a far block is wholly there. A chunk of near blocks dissolves as
// one, by the distance of its centre, over the last 14 % of the reach
// (propPresence): the far ones are in place before the nearest corner of
// it begins to go, or the ground would show through both.
f32 farCliffFrom(f32 reach) {
    // Its blocks overhang its square (FarCliffPart::lo).
    constexpr f32 kOverhang = 24.0f;
    return glm::max(0.86f * reach - 0.7072f * TerrainSystem::kChunkSize -
                        kOverhang,
                    60.0f);
}

u64 hashBytes(u64 h, const void* data, size_t size) {
    const u8* bytes = static_cast<const u8*>(data);
    for (size_t i = 0; i < size; ++i) {
        h = (h ^ bytes[i]) * core::kFnv64Prime;
    }
    return h;
}

// What a tile is made from: the ground under it, read on a
// coarse grid, and the blocks' parameters. A cached tile is the one
// to draw exactly when this key is the same.
u64 farCliffKey(const TerrainParams& params, const rock::CliffParams& blocks,
                f32 leastCut, i32 tx, i32 tz) {
    u64 h = core::kFnv64Basis;
    h = hashBytes(h, &kFarCacheVersion, sizeof(kFarCacheVersion));
    rock::CliffParams made = blocks;
    made.fracture = {}; // seen near only
    h = hashBytes(h, &made, sizeof(made));
    h = hashBytes(h, &leastCut, sizeof(leastCut));
    h = hashBytes(h, &tx, sizeof(tx));
    h = hashBytes(h, &tz, sizeof(tz));
    constexpr i32 kProbes = 16;
    const f32 size = VegetationSystem::kFarCliffTile;
    for (i32 j = 0; j <= kProbes; ++j) {
        for (i32 i = 0; i <= kProbes; ++i) {
            const f32 y = terrain::height(
                params,
                (static_cast<f32>(tx) + static_cast<f32>(i) / kProbes) * size,
                (static_cast<f32>(tz) + static_cast<f32>(j) / kProbes) * size);
            h = hashBytes(h, &y, sizeof(y));
        }
    }
    return h;
}

std::filesystem::path cachePath(const std::filesystem::path& dir, u64 key) {
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx",
                  static_cast<unsigned long long>(key));
    return dir / (str { name } + kFarCacheExtension);
}

struct CacheHeader {
    u32 magic { 0x4c434632u };
    u32 stone { 0 };
    u32 bytes { 0 }; // the packed mesh's (assets::packStone)
};

bool readCache(const std::filesystem::path& path,
               VegetationSystem::FarCliffBuilt& out) {
    std::ifstream in(path, std::ios::binary);
    CacheHeader header;
    if (!in.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        header.magic != CacheHeader {}.magic ||
        header.bytes > (64u << 20)) {
        return false;
    }
    in.read(reinterpret_cast<char*>(out.parts.data()), sizeof(out.parts));
    vector<u8> bytes(header.bytes);
    in.read(reinterpret_cast<char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    if (!in || !assets::unpackStone(bytes, out.mesh)) {
        return false;
    }
    for (const VegetationSystem::FarCliffPart& part : out.parts) {
        if (part.first > out.mesh.indices.size() ||
            part.count > out.mesh.indices.size() - part.first) {
            out.mesh = {};
            return false;
        }
    }
    out.stone = glm::min(header.stone, 1u);
    out.fromDisk = true;
    return true;
}

// The bytes it put on the disk.
u64 writeCache(const std::filesystem::path& path,
               const VegetationSystem::FarCliffBuilt& built) {
    std::error_code ignored;
    std::filesystem::create_directories(path.parent_path(), ignored);
    // Written whole under another name, then renamed: a reader never
    // sees half a file.
    u64 wrote = 0;
    std::filesystem::path partial = path;
    partial += ".part";
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        const vector<u8> bytes = assets::packStone(built.mesh);
        CacheHeader header;
        header.stone = built.stone;
        header.bytes = static_cast<u32>(bytes.size());
        out.write(reinterpret_cast<const char*>(&header), sizeof(header));
        out.write(reinterpret_cast<const char*>(built.parts.data()),
                  sizeof(built.parts));
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        if (!out) {
            return 0;
        }
        wrote = sizeof(header) + sizeof(built.parts) + bytes.size();
    }
    std::filesystem::rename(partial, path, ignored);
    return wrote;
}

} // namespace

VegetationSystem::FarCliffBuilt
VegetationSystem::buildFarCliffTile(const TerrainParams& params,
                                    const rock::CliffParams& blocks,
                                    f32 leastCut, i32 tx, i32 tz) {
    FarCliffBuilt built;
    const auto start = core::clockNow();
    const i32 chunks =
        static_cast<i32>(kFarCliffTile / TerrainSystem::kChunkSize);
    const Vec3 origin { static_cast<f32>(tx) * kFarCliffTile, 0.0f,
                        static_cast<f32>(tz) * kFarCliffTile };
    const rock::CliffForm form { .leastCut = leastCut, .buried = kFarBuried };
    CliffLook look;
    look.blocks = blocks;
    array<u32, 2> stones {};
    MeshData& mesh = built.mesh;
    for (i32 cj = 0; cj < chunks; ++cj) {
        for (i32 ci = 0; ci < chunks; ++ci) {
            vector<MeshData> made;
            const CliffBuilt chunk =
                buildChunkCliff(params, look, tx * chunks + ci,
                                tz * chunks + cj, { form }, &made);
            if (made.empty() || made.front().indices.empty()) {
                continue;
            }
            const MeshData& light = made.front();
            ++stones[glm::min(chunk.stone, 1u)];
            const Vec3 at = Vec3 { chunk.instance.positionScale } - origin;
            const f32 c = dmath::cos(chunk.instance.params.x);
            const f32 s = dmath::sin(chunk.instance.params.x);
            const auto turned = [&](const Vec3& v) {
                return Vec3 { v.x * c - v.z * s, v.y, v.x * s + v.z * c };
            };
            const u32 base = static_cast<u32>(mesh.vertices.size());
            FarCliffPart& part =
                built.parts[static_cast<size_t>(cj * chunks + ci)];
            part = { .first = static_cast<u32>(mesh.indices.size()),
                     .count = static_cast<u32>(light.indices.size()),
                     .lo = Vec3 { 1.0e30f },
                     .hi = Vec3 { -1.0e30f } };
            for (MeshVertex v : light.vertices) {
                v.position = at + turned(v.position);
                v.normal = turned(v.normal);
                part.lo = glm::min(part.lo, v.position);
                part.hi = glm::max(part.hi, v.position);
                mesh.vertices.push_back(v);
            }
            for (const u32 index : light.indices) {
                mesh.indices.push_back(base + index);
            }
        }
    }
    built.stone = stones[1] > stones[0] ? 1u : 0u;
    built.milliseconds = static_cast<f32>(core::millisecondsSince(start));
    return built;
}

void VegetationSystem::dropFarCliffs() {
    farCliffStreamer.invalidateAll([](FarCliffTile&) {});
    farCliffInFlight = 0;
    farCliffTiles = 0;
    farCliffTriangles = 0;
}

void VegetationSystem::updateFarCliffs(rhi::Device& device,
                                       const TerrainParams& params,
                                       const Vec3& cameraPos,
                                       bool holdRequests) {
    if (!(farCliffs == farCliffsBuilt)) {
        // The reach alone moves the ring; the rest remakes the tiles.
        const bool remake = farCliffs.leastCut != farCliffsBuilt.leastCut ||
                            farCliffs.enabled != farCliffsBuilt.enabled;
        farCliffsBuilt = farCliffs;
        if (remake) {
            dropFarCliffs();
        }
    }
    if (!farCliffs.enabled) {
        return;
    }
    farCliffStreamer.pump(kFarUploadsPerFrame, 0.0, [&](u64 key, auto& built) {
        farCliffInFlight -= farCliffInFlight > 0 ? 1 : 0;
        const auto it = farCliffStreamer.chunks.find(key);
        if (it == farCliffStreamer.chunks.end() || it->second.resident) {
            return false;
        }
        FarCliffTile& tile = it->second;
        tile.resident = true;
        const FarCliffBuilt& shell = built.payload;
        if (shell.milliseconds > 2000.0f) {
            LOG_INFO("Far cliffs: tile {} {} took {:.1f} s ({} triangles)",
                     built.cx, built.cz, shell.milliseconds / 1000.0f,
                     shell.mesh.indices.size() / 3);
        }
        if (shell.packed.vertices.empty()) {
            return false;
        }
        tile.mesh.upload(device, shell.packed);
        // Never its own fade-out (the ring ends it); the sway lane
        // carries where it fades in (tree.vert).
        const Instance instance {
            .positionScale = { static_cast<f32>(built.cx) * kFarCliffTile,
                               0.0f,
                               static_cast<f32>(built.cz) * kFarCliffTile,
                               shell.packed.span },
            .params = { 0.0f, 0.5f, -farCliffFrom(cliffs.reach), 1.0e6f }
        };
        tile.instance = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Vertex, .size = sizeof(Instance) },
            &instance) };
        Instance whole = instance;
        whole.params.z = propenc::rigidPhase(0.0f);
        tile.whole = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Vertex, .size = sizeof(Instance) },
            &whole) };
        tile.stone = shell.stone;
        tile.parts = shell.parts;
        return true;
    });

    const i32 camTx = core::chunkCoordOf(cameraPos.x, kFarCliffTile);
    const i32 camTz = core::chunkCoordOf(cameraPos.z, kFarCliffTile);
    const i32 radius = static_cast<i32>(farCliffs.reach / kFarCliffTile) + 1;
    if (!holdRequests && farCliffInFlight < kFarInFlight) {
        const std::filesystem::path cacheDir =
            platform::executableDir() / "data" / "cache" / "farcliff";
        farCliffStreamer.requestMissing(
            camTx, camTz, radius, kFarInFlight - farCliffInFlight,
            [&](i32 tx, i32 tz, i32, i32) {
                return !farCliffStreamer.chunks.contains(
                    core::chunkKey(tx, tz));
            },
            [&](i32 tx, i32 tz, i32, i32) {
                farCliffStreamer.chunks.emplace(core::chunkKey(tx, tz),
                                                FarCliffTile {});
                ++farCliffInFlight;
                farCliffStreamer.enqueueBuild(
                    tx, tz,
                    [params, blocks = cliffs.blocks,
                     leastCut = farCliffs.leastCut, cacheDir, tx, tz,
                     grown = farCacheGrown] {
                        const std::filesystem::path file = cachePath(
                            cacheDir,
                            farCliffKey(params, blocks, leastCut, tx, tz));
                        FarCliffBuilt built;
                        if (readCache(file, built)) {
                            core::touchCached(file);
                            // What packing does not keep: every vertex
                            // wears the stone.
                            flagTriplanar(built.mesh);
                        } else {
                            built = buildFarCliffTile(params, blocks, leastCut,
                                                      tx, tz);
                            const u64 wrote = writeCache(file, built);
                            if (grown->fetch_add(wrote) + wrote >=
                                kFarCacheCheck) {
                                grown->store(0);
                                core::trimCache(cacheDir, kFarCacheExtension,
                                                kFarCacheBytes);
                            }
                        }
                        built.packed =
                            packStoneMesh(built.mesh, stoneSpan(built.mesh));
                        return built;
                    });
            });
    }
    farCliffStreamer.evictFar(camTx, camTz, radius + 1, [](FarCliffTile&) {});

    farCliffTiles = 0;
    farCliffTriangles = 0;
    for (const auto& [key, tile] : farCliffStreamer.chunks) {
        if (tile.mesh.indexCount != 0) {
            ++farCliffTiles;
            farCliffTriangles += tile.mesh.indexCount / 3;
        }
    }
}

u32 VegetationSystem::cliffChunksAwaited() const {
    constexpr f32 kPart = TerrainSystem::kChunkSize;
    constexpr u32 kSide = static_cast<u32>(kFarCliffTile / kPart);
    u32 awaited = 0;
    for (const auto& [key, tile] : farCliffStreamer.chunks) {
        for (u32 p = 0; p < kFarCliffParts && tile.mesh.indexCount != 0; ++p) {
            if (tile.parts[p].count == 0) {
                continue;
            }
            const i32 cx = core::chunkKeyCx(key) * static_cast<i32>(kSide) +
                           static_cast<i32>(p % kSide);
            const i32 cz = core::chunkKeyCz(key) * static_cast<i32>(kSide) +
                           static_cast<i32>(p / kSide);
            const Vec2 at { (static_cast<f32>(cx) + 0.5f) * kPart,
                            (static_cast<f32>(cz) + 0.5f) * kPart };
            awaited += glm::distance(at, Vec2 { cliffCamera.x,
                                                cliffCamera.z }) <
                                       farCliffFrom(cliffs.reach) &&
                               !cliffArrived(core::chunkKey(cx, cz))
                           ? 1
                           : 0;
        }
    }
    return awaited;
}

void VegetationSystem::drawFarCliffs(
    rhi::CommandBuffer& cmd, std::optional<PropSurface>& surface,
    const Frustum* frustum,
    const std::unordered_set<u64>* occluded) {
    if (!farCliffs.enabled || farCliffTiles == 0) {
        return;
    }
    // A chunk wholly inside the blocks' reach shows nothing of its far
    // form.
    const f32 inside = farCliffFrom(cliffs.reach) * 0.86f;
    const f32 reach = farCliffs.reach;
    const Vec2 eye { cliffCamera.x, cliffCamera.z };
    // The nearest and the farthest of a square from the eye.
    const auto span = [&](f32 x0, f32 z0, f32 size) {
        const Vec2 lo { x0, z0 };
        const Vec2 hi { x0 + size, z0 + size };
        const Vec2 off = glm::max(glm::abs(lo - eye), glm::abs(hi - eye));
        return Vec2 { glm::length(glm::clamp(eye, lo, hi) - eye),
                      glm::length(off) };
    };
    struct Seen {
        const FarCliffTile* tile;
        Vec2 at;
        f32 nearest;
    };
    vector<Seen> seen;
    for (const auto& [key, tile] : farCliffStreamer.chunks) {
        if (tile.mesh.indexCount == 0) {
            continue;
        }
        const Vec2 at {
            static_cast<f32>(core::chunkKeyCx(key)) * kFarCliffTile,
            static_cast<f32>(core::chunkKeyCz(key)) * kFarCliffTile
        };
        const Vec2 far = span(at.x, at.y, kFarCliffTile);
        if (far.x <= reach) {
            seen.push_back({ &tile, at, far.x });
        }
    }
    // The nearest first: what stands before hides what stands behind.
    std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) {
        return a.nearest != b.nearest ? a.nearest < b.nearest
               : a.at.x != b.at.x     ? a.at.x < b.at.x
                                      : a.at.y < b.at.y;
    });
    constexpr f32 kPart = TerrainSystem::kChunkSize;
    constexpr u32 kSide = static_cast<u32>(kFarCliffTile / kPart);
    static_assert(kSide * kSide == kFarCliffParts);
    u32 bound = ~0u; // the stone, and whether nothing of it dissolves
    for (const Seen& each : seen) {
        const FarCliffTile& tile = *each.tile;
        const Vec3 origin { each.at.x, 0.0f, each.at.y };
        const rhi::UniqueBuffer* ready = nullptr;
        bool whole = false; // the run's chunks are still awaited near
        // Chunks that follow one another in the indices go in one draw.
        u32 first = 0;
        u32 count = 0;
        const auto flush = [&] {
            if (count == 0) {
                return;
            }
            const bool solid =
                whole || each.nearest >= farCliffFrom(cliffs.reach);
            if (bound != tile.stone * 2 + (solid ? 1u : 0u)) {
                bound = tile.stone * 2 + (solid ? 1u : 0u);
                useSurface(cmd,
                           solid ? PropSurface::CliffWall
                                 : PropSurface::CliffStone,
                           surface);
                if (cliffGroups[tile.stone].get().id != 0) {
                    cmd.setBindGroup(1, cliffGroups[tile.stone].get());
                }
                // The blocks' stone, without what reads their ground
                // map: a tile has none.
                MatterPush push = cliffPush(tile.stone);
                push.matter4.w = 0.0f;
                push.matter.y = 0.0f; // nor a relief no eye resolves there
                cmd.setPushConstants(&push, sizeof(push));
            }
            const rhi::UniqueBuffer& instance =
                whole ? tile.whole : tile.instance;
            if (ready != &instance) {
                ready = &instance;
                tile.mesh.bind(cmd);
                cmd.setVertexBuffer(1, instance.get());
            }
            cmd.drawIndexed(count, 1, first, 0);
            frameIndices += count;
            count = 0;
        };
        for (u32 p = 0; p < kFarCliffParts; ++p) {
            const FarCliffPart& part = tile.parts[p];
            if (part.count == 0) {
                continue;
            }
            const f32 x0 = each.at.x + static_cast<f32>(p % kSide) * kPart;
            const f32 z0 = each.at.y + static_cast<f32>(p / kSide) * kPart;
            const Vec2 far = span(x0, z0, kPart);
            const u64 key =
                core::chunkKey(core::chunkCoordOf(x0 + 1.0f, kPart),
                               core::chunkCoordOf(z0 + 1.0f, kPart));
            // Its near blocks take over once they are there, not before.
            const bool awaited = far.x < cliffs.reach && !cliffArrived(key);
            const bool shown =
                far.x <= reach && (awaited || far.y >= inside) &&
                (occluded == nullptr || !occluded->contains(key)) &&
                (frustum == nullptr ||
                 frustum->intersectsAabb(origin + part.lo, origin + part.hi));
            if (shown && awaited != whole) {
                flush();
                whole = awaited;
            }
            if (!shown) {
                flush();
                continue;
            }
            if (count == 0) {
                first = part.first;
            }
            count += part.count;
        }
        flush();
    }
}

} // namespace render
