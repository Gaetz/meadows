// The cliffs far away: past the reach of the masoned blocks
// (VegetationCliffs.cpp) the same masses are drawn as one simplified
// shell per tile, laid over the blocks' tops.
#include "engine/render/landscape/VegetationSystem.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "engine/assets/MeshSimplify.hpp"
#include "engine/core/Clock.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

namespace {

// The shell is read off the blocks every so many metres.
constexpr f32 kFarCell = 8.0f;
// Around the blocks the shell runs this far into the ground, so the
// coarser ground drawn at its distances never shows under its rim.
constexpr f32 kFarSkirt = 3.0f;
// A cell of the shell stands where this share of it carries blocks.
constexpr f32 kFarCovered = 0.25f;
// Tiles baking at once: each one bakes the blocks of all its chunks.
constexpr u32 kFarInFlight = 2;
constexpr u32 kFarUploadsPerFrame = 1;
constexpr u32 kFarCacheVersion = 2;

u64 hashBytes(u64 h, const void* data, size_t size) {
    const u8* bytes = static_cast<const u8*>(data);
    for (size_t i = 0; i < size; ++i) {
        h = (h ^ bytes[i]) * core::kFnv64Prime;
    }
    return h;
}

// What a tile's shell is made from: the ground under it, read on a
// coarse grid, and the blocks' parameters. A cached shell is the one
// to draw exactly when this key is the same.
u64 farCliffKey(const TerrainParams& params, const rock::CliffParams& blocks,
                u32 budget, i32 tx, i32 tz) {
    u64 h = core::kFnv64Basis;
    h = hashBytes(h, &kFarCacheVersion, sizeof(kFarCacheVersion));
    h = hashBytes(h, &blocks, sizeof(blocks));
    h = hashBytes(h, &budget, sizeof(budget));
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
    std::snprintf(name, sizeof(name), "%016llx.fcl",
                  static_cast<unsigned long long>(key));
    return dir / name;
}

struct CacheHeader {
    u32 magic { 0x4c434631u };
    u32 stone { 0 };
    u32 vertexCount { 0 };
    u32 indexCount { 0 };
    f32 minY { 0.0f };
    f32 maxY { 0.0f };
};

bool readCache(const std::filesystem::path& path,
               VegetationSystem::FarCliffBuilt& out) {
    std::ifstream in(path, std::ios::binary);
    CacheHeader header;
    if (!in.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        header.magic != CacheHeader {}.magic ||
        header.vertexCount > 1'000'000 || header.indexCount > 6'000'000) {
        return false;
    }
    out.mesh.vertices.resize(header.vertexCount);
    out.mesh.indices.resize(header.indexCount);
    in.read(reinterpret_cast<char*>(out.mesh.vertices.data()),
            static_cast<std::streamsize>(header.vertexCount *
                                         sizeof(MeshVertex)));
    in.read(reinterpret_cast<char*>(out.mesh.indices.data()),
            static_cast<std::streamsize>(header.indexCount * sizeof(u32)));
    if (!in) {
        out.mesh = {};
        return false;
    }
    for (const u32 index : out.mesh.indices) {
        if (index >= header.vertexCount) {
            out.mesh = {};
            return false;
        }
    }
    out.stone = glm::min(header.stone, 1u);
    out.minY = header.minY;
    out.maxY = header.maxY;
    out.fromDisk = true;
    return true;
}

void writeCache(const std::filesystem::path& path,
                const VegetationSystem::FarCliffBuilt& built) {
    std::error_code ignored;
    std::filesystem::create_directories(path.parent_path(), ignored);
    // Written whole under another name, then renamed: a reader never
    // sees half a file.
    std::filesystem::path partial = path;
    partial += ".part";
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        CacheHeader header;
        header.stone = built.stone;
        header.vertexCount = static_cast<u32>(built.mesh.vertices.size());
        header.indexCount = static_cast<u32>(built.mesh.indices.size());
        header.minY = built.minY;
        header.maxY = built.maxY;
        out.write(reinterpret_cast<const char*>(&header), sizeof(header));
        out.write(reinterpret_cast<const char*>(built.mesh.vertices.data()),
                  static_cast<std::streamsize>(header.vertexCount *
                                               sizeof(MeshVertex)));
        out.write(reinterpret_cast<const char*>(built.mesh.indices.data()),
                  static_cast<std::streamsize>(header.indexCount *
                                               sizeof(u32)));
        if (!out) {
            return;
        }
    }
    std::filesystem::rename(partial, path, ignored);
}

} // namespace

VegetationSystem::FarCliffBuilt
VegetationSystem::buildFarCliffTile(const TerrainParams& params,
                                    const rock::CliffParams& blocks,
                                    u32 budget, i32 tx, i32 tz) {
    FarCliffBuilt built;
    const auto start = core::clockNow();
    const f32 chunkSize = TerrainSystem::kChunkSize;
    const i32 chunks = static_cast<i32>(kFarCliffTile / chunkSize);
    const i32 fine = static_cast<i32>(chunkSize / terrain::GroundRelief::kCell);
    const i32 perCell = static_cast<i32>(kFarCell / terrain::GroundRelief::kCell);
    const i32 perChunk = fine / perCell;
    const i32 n = chunks * perChunk; // cells a side
    constexpr f32 kNone = terrain::GroundRelief::kNone;
    const auto standing = [](f32 top) { return top > 0.5f * kNone; };

    // The blocks' tops, cell by cell: the mean over what stands there.
    vector<f32> cells(static_cast<size_t>(n) * n, kNone);
    array<u32, 2> stones {};
    CliffLook look;
    look.blocks = blocks;
    look.plainDistance = 0.0f;
    bool any = false;
    for (i32 cj = 0; cj < chunks; ++cj) {
        for (i32 ci = 0; ci < chunks; ++ci) {
            const CliffBuilt chunk =
                buildChunkCliff(params, look, tx * chunks + ci,
                                tz * chunks + cj);
            if (!chunk.relief || chunk.mesh.indices.empty()) {
                continue;
            }
            ++stones[glm::min(chunk.stone, 1u)];
            const vector<f32>& tops = *chunk.relief;
            for (i32 j = 0; j < perChunk; ++j) {
                for (i32 i = 0; i < perChunk; ++i) {
                    f32 sum = 0.0f;
                    i32 count = 0;
                    for (i32 sj = 0; sj < perCell; ++sj) {
                        for (i32 si = 0; si < perCell; ++si) {
                            const f32 top =
                                tops[static_cast<size_t>(j * perCell + sj) *
                                         fine +
                                     static_cast<size_t>(i * perCell + si)];
                            if (standing(top)) {
                                sum += top;
                                ++count;
                            }
                        }
                    }
                    if (static_cast<f32>(count) >=
                        kFarCovered * static_cast<f32>(perCell * perCell)) {
                        cells[static_cast<size_t>(cj * perChunk + j) * n +
                              static_cast<size_t>(ci * perChunk + i)] =
                            sum / static_cast<f32>(count);
                        any = true;
                    }
                }
            }
        }
    }
    if (!any) {
        built.milliseconds = static_cast<f32>(core::millisecondsSince(start));
        return built;
    }
    built.stone = stones[1] > stones[0] ? 1u : 0u;

    // A sheet over the cells' corners: a corner stands as high as the
    // tallest cell around it, and the corners nothing stands on carry
    // the sheet's rim into the ground.
    const f32 x0 = static_cast<f32>(tx) * kFarCliffTile;
    const f32 z0 = static_cast<f32>(tz) * kFarCliffTile;
    const i32 corners = n + 1;
    vector<f32> heights(static_cast<size_t>(corners) * corners);
    vector<u8> covered(heights.size(), 0);
    for (i32 r = 0; r < corners; ++r) {
        for (i32 c = 0; c < corners; ++c) {
            f32 top = kNone;
            for (i32 dr = -1; dr <= 0; ++dr) {
                for (i32 dc = -1; dc <= 0; ++dc) {
                    const i32 cr = r + dr;
                    const i32 cc = c + dc;
                    if (cr >= 0 && cr < n && cc >= 0 && cc < n) {
                        top = glm::max(
                            top, cells[static_cast<size_t>(cr) * n +
                                       static_cast<size_t>(cc)]);
                    }
                }
            }
            const f32 ground =
                terrain::height(params, x0 + static_cast<f32>(c) * kFarCell,
                                z0 + static_cast<f32>(r) * kFarCell);
            const size_t at = static_cast<size_t>(r) * corners +
                              static_cast<size_t>(c);
            covered[at] = standing(top) ? 1 : 0;
            heights[at] =
                standing(top) ? glm::max(top, ground) : ground - kFarSkirt;
        }
    }
    constexpr u32 kUnset = 0xffffffffu;
    vector<u32> slot(heights.size(), kUnset);
    MeshData& mesh = built.mesh;
    const auto vertex = [&](i32 r, i32 c) {
        const size_t at = static_cast<size_t>(r) * corners +
                          static_cast<size_t>(c);
        if (slot[at] == kUnset) {
            slot[at] = static_cast<u32>(mesh.vertices.size());
            MeshVertex v {};
            v.position = { static_cast<f32>(c) * kFarCell, heights[at],
                           static_cast<f32>(r) * kFarCell };
            v.normal = { 0.0f, 1.0f, 0.0f };
            v.color = Vec3 { 1.0f };
            mesh.vertices.push_back(v);
        }
        return slot[at];
    };
    for (i32 r = 0; r < n; ++r) {
        for (i32 c = 0; c < n; ++c) {
            const auto at = [&](i32 rr, i32 cc) {
                return covered[static_cast<size_t>(rr) * corners +
                               static_cast<size_t>(cc)] != 0;
            };
            if (!at(r, c) && !at(r, c + 1) && !at(r + 1, c) &&
                !at(r + 1, c + 1)) {
                continue;
            }
            const u32 a = vertex(r, c);
            const u32 b = vertex(r, c + 1);
            const u32 d = vertex(r + 1, c);
            const u32 e = vertex(r + 1, c + 1);
            mesh.indices.insert(mesh.indices.end(), { a, d, b, b, d, e });
        }
    }
    assets::simplifySurface(mesh, budget);

    // The sheet is the envelope of walls and ledges, and is shaded as
    // them: each triangle on its own, a wall (its normal laid toward
    // the horizontal) or a ledge (its normal up). A slope shaded as a
    // slope would wear the matter of settled ground, which no block
    // shows.
    constexpr f32 kLedge = 0.8f;    // normal.y from which a face is one
    constexpr f32 kWallLean = 0.3f; // what a wall keeps of its normal.y
    MeshData flat;
    flat.vertices.reserve(mesh.indices.size());
    flat.indices.reserve(mesh.indices.size());
    built.minY = 1.0e30f;
    built.maxY = -1.0e30f;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3& a = mesh.vertices[mesh.indices[i]].position;
        const Vec3& b = mesh.vertices[mesh.indices[i + 1]].position;
        const Vec3& c = mesh.vertices[mesh.indices[i + 2]].position;
        Vec3 face = glm::cross(b - a, c - a);
        const f32 length = glm::length(face);
        if (length < 1.0e-6f) {
            continue;
        }
        face /= length;
        Vec3 normal { 0.0f, 1.0f, 0.0f };
        if (face.y < kLedge) {
            normal = glm::normalize(
                Vec3 { face.x, face.y * kWallLean, face.z });
        }
        for (const Vec3& p : { a, b, c }) {
            MeshVertex v {};
            v.position = p;
            v.normal = normal;
            v.color = Vec3 { 1.0f };
            flat.indices.push_back(static_cast<u32>(flat.vertices.size()));
            flat.vertices.push_back(v);
            built.minY = glm::min(built.minY, p.y);
            built.maxY = glm::max(built.maxY, p.y);
        }
    }
    mesh = std::move(flat);
    flagTriplanar(mesh);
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
        // The reach alone moves the ring; the rest remakes the shells.
        const bool remake = farCliffs.budget != farCliffsBuilt.budget ||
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
        if (shell.mesh.indices.empty()) {
            return false;
        }
        uploadMeshBuffers(device, shell.mesh, tile.vertices, tile.indices,
                          tile.indexCount);
        // Never its own fade-out (the ring ends it); the sway lane
        // carries where it fades in (tree.vert).
        const Instance instance {
            .positionScale = { static_cast<f32>(built.cx) * kFarCliffTile,
                               0.0f,
                               static_cast<f32>(built.cz) * kFarCliffTile,
                               1.0f },
            .params = { 0.0f, 0.5f, -glm::max(cliffs.reach, 60.0f), 1.0e6f }
        };
        tile.instance = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Vertex, .size = sizeof(Instance) },
            &instance) };
        tile.stone = shell.stone;
        tile.minY = shell.minY;
        tile.maxY = shell.maxY;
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
                     budget = farCliffs.budget, cacheDir, tx, tz] {
                        const std::filesystem::path file = cachePath(
                            cacheDir,
                            farCliffKey(params, blocks, budget, tx, tz));
                        FarCliffBuilt built;
                        if (readCache(file, built)) {
                            return built;
                        }
                        built = buildFarCliffTile(params, blocks, budget, tx,
                                                  tz);
                        writeCache(file, built);
                        return built;
                    });
            });
    }
    farCliffStreamer.evictFar(camTx, camTz, radius + 1, [](FarCliffTile&) {});

    farCliffTiles = 0;
    farCliffTriangles = 0;
    for (const auto& [key, tile] : farCliffStreamer.chunks) {
        if (tile.indexCount != 0) {
            ++farCliffTiles;
            farCliffTriangles += tile.indexCount / 3;
        }
    }
}

void VegetationSystem::drawFarCliffs(rhi::CommandBuffer& cmd,
                                     const Frustum* frustum) {
    if (!farCliffs.enabled || farCliffTiles == 0) {
        return;
    }
    // A tile wholly inside the blocks' reach shows nothing of itself.
    const f32 inside = cliffs.reach * 0.86f;
    const f32 reach = farCliffs.reach;
    for (u32 stone = 0; stone < kCliffStones.size(); ++stone) {
        bool bound = false;
        for (const auto& [key, tile] : farCliffStreamer.chunks) {
            if (tile.indexCount == 0 || tile.stone != stone) {
                continue;
            }
            const f32 x0 =
                static_cast<f32>(core::chunkKeyCx(key)) * kFarCliffTile;
            const f32 z0 =
                static_cast<f32>(core::chunkKeyCz(key)) * kFarCliffTile;
            // The nearest and the farthest of the tile's square.
            const f32 nearX = glm::clamp(cliffCamera.x, x0, x0 + kFarCliffTile);
            const f32 nearZ = glm::clamp(cliffCamera.z, z0, z0 + kFarCliffTile);
            const f32 farX = cliffCamera.x - x0 > 0.5f * kFarCliffTile
                                 ? x0
                                 : x0 + kFarCliffTile;
            const f32 farZ = cliffCamera.z - z0 > 0.5f * kFarCliffTile
                                 ? z0
                                 : z0 + kFarCliffTile;
            const f32 nearest = glm::length(
                Vec2 { nearX - cliffCamera.x, nearZ - cliffCamera.z });
            const f32 farthest = glm::length(
                Vec2 { farX - cliffCamera.x, farZ - cliffCamera.z });
            if (nearest > reach || farthest < inside) {
                continue;
            }
            constexpr f32 kPad = 8.0f; // the shell overhangs its tile
            if (frustum != nullptr &&
                !frustum->intersectsAabb(
                    { x0 - kPad, tile.minY - kPad, z0 - kPad },
                    { x0 + kFarCliffTile + kPad, tile.maxY + kPad,
                      z0 + kFarCliffTile + kPad })) {
                continue;
            }
            if (!bound) {
                bound = true;
                if (cliffGroups[stone].get().id != 0) {
                    cmd.setBindGroup(1, cliffGroups[stone].get());
                }
                // The blocks' stone, without what reads their ground
                // map: a shell has none.
                MatterPush push =
                    stonePush({ true, glm::radians(cliffs.blocks.dipDeg),
                                kCliffStones[stone], 1.0f, 1.0f, 1.0f, 1.0f,
                                1.0f });
                push.matter4.w = 0.0f;
                push.matter.y = 0.0f; // nor a relief no eye resolves there
                cmd.setPushConstants(&push, sizeof(push));
            }
            cmd.setVertexBuffer(0, tile.vertices.get());
            cmd.setIndexBuffer(tile.indices.get(), rhi::IndexFormat::U32);
            cmd.setVertexBuffer(1, tile.instance.get());
            cmd.drawIndexed(tile.indexCount, 1, 0, 0);
            frameIndices += tile.indexCount;
        }
    }
}

} // namespace render
