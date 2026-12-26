#include "game/TerrainBakeStreamer.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <fstream>

#include <glm/glm.hpp>

#include "engine/core/Log.hpp"
#include "engine/terrain/SandboxTerrain.hpp"
#include "engine/terrain/generation/GridOps.hpp"
#include "game/MapBaker.hpp"
#include "world/terrain/TerrainRegions.hpp"

namespace game {

namespace {

using render::terraingen::Lake;
using render::terraingen::River;
using render::terraingen::RiverPoint;

constexpr char kWaterMagic[4] = { 'T', 'W', 'B', '7' };

} // namespace

// Water sidecar next to the tile's .trg: the lakes/rivers a re-load
// cannot re-derive without re-running the bake. Lakes carry their basin
// mask, so no fixed-size dump — per-field IO.
bool writeWaterFile(const std::filesystem::path& path,
                    const vector<Lake>& lakes,
                    const vector<River>& rivers) {
    std::ofstream file { path, std::ios::binary | std::ios::trunc };
    if (!file) {
        return false;
    }
    const auto write = [&](const auto& value) {
        file.write(reinterpret_cast<const char*>(&value), sizeof(value));
    };
    file.write(kWaterMagic, 4);
    write(static_cast<u32>(lakes.size()));
    for (const Lake& lake : lakes) {
        write(lake.level);
        write(lake.cells);
        write(lake.minX);
        write(lake.minZ);
        write(lake.maxX);
        write(lake.maxZ);
        write(lake.maskWidth);
        write(lake.maskHeight);
        write(lake.maskTexel);
        write(lake.dug);
        write(lake.catchment);
        file.write(reinterpret_cast<const char*>(lake.mask.data()),
                   static_cast<std::streamsize>(lake.mask.size()));
    }
    write(static_cast<u32>(rivers.size()));
    for (const River& river : rivers) {
        write(river.tier);
        write(river.mouthArea);
        write(river.lakeFed);
        write(river.sourceLake);
        write(river.headType);
        write(river.headIsSource);
        write(static_cast<u32>(river.fords.size()));
        for (const Vec2& ford : river.fords) {
            write(ford.x);
            write(ford.y);
        }
        write(static_cast<u32>(river.points.size()));
        file.write(reinterpret_cast<const char*>(river.points.data()),
                   static_cast<std::streamsize>(river.points.size() *
                                                sizeof(RiverPoint)));
    }
    return static_cast<bool>(file);
}

bool readWaterFile(const std::filesystem::path& path, vector<Lake>& lakes,
                   vector<River>& rivers) {
    std::ifstream file { path, std::ios::binary };
    if (!file) {
        return false;
    }
    char magic[4] = {};
    file.read(magic, 4);
    u32 lakeCount = 0;
    file.read(reinterpret_cast<char*>(&lakeCount), sizeof(lakeCount));
    if (!file || std::memcmp(magic, kWaterMagic, 4) != 0 ||
        lakeCount > 100000) {
        return false;
    }
    const auto read = [&](auto& value) {
        file.read(reinterpret_cast<char*>(&value), sizeof(value));
    };
    lakes.resize(lakeCount);
    for (Lake& lake : lakes) {
        read(lake.level);
        read(lake.cells);
        read(lake.minX);
        read(lake.minZ);
        read(lake.maxX);
        read(lake.maxZ);
        read(lake.maskWidth);
        read(lake.maskHeight);
        read(lake.maskTexel);
        read(lake.dug);
        read(lake.catchment);
        // A mask no lake holds: a damaged file, not an allocation.
        if (!file || static_cast<u64>(lake.maskWidth) * lake.maskHeight >
                         (u64 { 1 } << 26)) {
            return false;
        }
        lake.mask.resize(static_cast<size_t>(lake.maskWidth) *
                         lake.maskHeight);
        file.read(reinterpret_cast<char*>(lake.mask.data()),
                  static_cast<std::streamsize>(lake.mask.size()));
    }
    u32 riverCount = 0;
    file.read(reinterpret_cast<char*>(&riverCount), sizeof(riverCount));
    if (!file || riverCount > 100000) {
        return false;
    }
    rivers.resize(riverCount);
    for (River& river : rivers) {
        read(river.tier);
        read(river.mouthArea);
        read(river.lakeFed);
        read(river.sourceLake);
        read(river.headType);
        read(river.headIsSource);
        u32 fords = 0;
        file.read(reinterpret_cast<char*>(&fords), sizeof(fords));
        if (!file || fords > 100000) {
            return false;
        }
        river.fords.resize(fords);
        for (Vec2& ford : river.fords) {
            read(ford.x);
            read(ford.y);
        }
        u32 points = 0;
        file.read(reinterpret_cast<char*>(&points), sizeof(points));
        if (!file || points > 1000000) {
            return false;
        }
        river.points.resize(points);
        file.read(reinterpret_cast<char*>(river.points.data()),
                  static_cast<std::streamsize>(points *
                                               sizeof(RiverPoint)));
    }
    return static_cast<bool>(file);
}

void clipLakesToMapRect(vector<Lake>& lakes, f32 rectMinX, f32 rectMinZ,
                        f32 rectSize) {
    const f32 rectMaxX = rectMinX + rectSize;
    const f32 rectMaxZ = rectMinZ + rectSize;
    for (size_t li = 0; li < lakes.size();) {
        Lake& lake = lakes[li];
        if (lake.mask.empty() || lake.maskWidth == 0) {
            ++li; // authored maskless pond: not map-owned hydrology
            continue;
        }
        if (lake.minX >= rectMinX && lake.maxX <= rectMaxX &&
            lake.minZ >= rectMinZ && lake.maxZ <= rectMaxZ) {
            ++li;
            continue;
        }
        u32 wet = 0;
        for (u32 r = 0; r < lake.maskHeight; ++r) {
            // Masks are POINT lattices: texel m sits at min + m*texel
            // (the producers' convention) — the old +0.5 corner read
            // clipped them half a texel off the map-rect line.
            const f32 z =
                lake.minZ + static_cast<f32>(r) * lake.maskTexel;
            for (u32 c = 0; c < lake.maskWidth; ++c) {
                u8& m = lake.mask[static_cast<size_t>(r) *
                                      lake.maskWidth +
                                  c];
                if (!m) {
                    continue;
                }
                const f32 x =
                    lake.minX + static_cast<f32>(c) * lake.maskTexel;
                if (x < rectMinX || x > rectMaxX || z < rectMinZ ||
                    z > rectMaxZ) {
                    m = 0;
                    continue;
                }
                ++wet;
            }
        }
        if (wet == 0) {
            lakes.erase(lakes.begin() + static_cast<ptrdiff_t>(li));
        } else {
            ++li;
        }
    }
}

namespace {

std::shared_ptr<std::atomic<bool>> mapBakeGate() {
    static const std::shared_ptr<std::atomic<bool>> gate =
        std::make_shared<std::atomic<bool>>(false);
    return gate;
}

// One map bake at a time, ever, on a worker (in place without a job
// system). false = one is under way.
bool startMapBake(const render::terraingen::TileBakeParams& params,
                  const std::filesystem::path& cacheDir,
                  core::JobSystem* jobs, i32 mapX, i32 mapZ,
                  i32 tilesPerSide) {
    const auto baking = mapBakeGate();
    if (baking->exchange(true)) {
        return false;
    }
    const auto work = [params, cacheDir, mapX, mapZ, tilesPerSide, jobs,
                       baking] {
        if (!jobs || !jobs->isStopping()) {
            bakeMap(params, mapX, mapZ, cacheDir, jobs, tilesPerSide);
        }
        baking->store(false);
    };
    if (jobs) {
        jobs->enqueue(work);
    } else {
        work();
    }
    return true;
}

// The bake params with the border lattice of their world.
render::terraingen::TileBakeParams gridded(
    render::terraingen::TileBakeParams params, const MapStreamConfig& map) {
    if (map.borders) {
        params.mapGrid.valid = true;
        params.mapGrid.seed = params.worldSeed;
        params.mapGrid.mapSize =
            params.tileSize * static_cast<f32>(map.tilesPerSide);
        params.mapGrid.seaLevel = params.macro.seaLevel;
    }
    return params;
}

} // namespace

TerrainBakeStreamer::TerrainBakeStreamer(
    const render::terraingen::TileBakeParams& bakeParams,
    std::filesystem::path dir, core::JobSystem* jobSystem,
    MapStreamConfig mapConfig)
    : params { gridded(bakeParams, mapConfig) }, cacheDir { std::move(dir) },
      jobs { jobSystem }, map { mapConfig }, mapBaking { mapBakeGate() },
      built { std::make_shared<
          core::ConcurrentQueue<PublishedTile>>() } {
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    if (ec) {
        LOG_WARN("Terrain cache: cannot create {} ({})",
                 cacheDir.string(), ec.message());
    }
}

void TerrainBakeStreamer::requestMapLakes() {
    if (mapLakesRequested) {
        return;
    }
    const i32 tps = map.tilesPerSide;
    const auto mapDir = mapCacheDir(cacheDir, map.mapX, map.mapZ);
    // First proof the map cache is whole: read the map-wide
    // lake registry (headers + masks of every slice's .twb,
    // rivers skipped) on a worker. See takeMapLakes().
    mapLakesRequested = true;
    const auto scan = [mapDir, tps, mx = map.mapX,
                       mz = map.mapZ, queue = mapLakesBuilt,
                       jobsRef = jobs,
                       tileSize = params.tileSize] {
        if (jobsRef && jobsRef->isStopping()) {
            return;
        }
        vector<render::terraingen::Lake> all;
        for (i32 sz = mz * tps; sz < (mz + 1) * tps; ++sz) {
            for (i32 sx = mx * tps; sx < (mx + 1) * tps;
                 ++sx) {
                const std::string stem =
                    "tile_" + std::to_string(sx) + "_" +
                    std::to_string(sz) + "_v" +
                    std::to_string(
                        render::terraingen::kTileBakeVersion);
                vector<render::terraingen::Lake> lakes;
                vector<render::terraingen::River> rivers;
                if (readWaterFile(mapDir / (stem + ".twb"),
                                  lakes, rivers)) {
                    all.insert(
                        all.end(),
                        std::make_move_iterator(lakes.begin()),
                        std::make_move_iterator(lakes.end()));
                }
            }
        }
        const f32 mapSize = tileSize * static_cast<f32>(tps);
        clipLakesToMapRect(all,
                           static_cast<f32>(mx) * mapSize,
                           static_cast<f32>(mz) * mapSize,
                           mapSize);
        queue->push(std::move(all));
    };
    if (jobs) {
        jobs->enqueue(scan);
    } else {
        scan();
    }
}

bool TerrainBakeStreamer::neighbourBaked(i32 mapX, i32 mapZ) {
    const u64 key = keyOf(mapX, mapZ);
    if (bakedNeighbours.count(key)) {
        return true;
    }
    u32& wait = neighbourRecheck[key];
    if (wait > 0) {
        --wait;
        return false;
    }
    if (mapBakedAndValid(cacheDir, mapX, mapZ, map.tilesPerSide, &params)) {
        bakedNeighbours.insert(key);
        return true;
    }
    wait = 240;
    return false;
}

void TerrainBakeStreamer::request(i32 tx, i32 tz) {
    // Slices come from the map cache; a request into an unbaked map
    // defers the tile and kicks ONE background map bake.
    const i32 tps = map.tilesPerSide;
        const auto floorDiv = [](i32 a, i32 b) {
            return a >= 0 ? a / b : -((-a + b - 1) / b);
        };
        const i32 ownerX = floorDiv(tx, tps);
        const i32 ownerZ = floorDiv(tz, tps);
        const bool own = ownerX == map.mapX && ownerZ == map.mapZ;
        if (!own) {
            // A neighbour's slice: read once its map is baked, never
            // baked from here (the approach prefetch owns that).
            if (std::abs(ownerX - map.mapX) > 1 ||
                std::abs(ownerZ - map.mapZ) > 1 ||
                !neighbourBaked(ownerX, ownerZ)) {
                return;
            }
            pending.insert(keyOf(tx, tz));
            const f32 mapSizeOf = params.tileSize * static_cast<f32>(tps);
            const auto work =
                [dir = mapCacheDir(cacheDir, ownerX, ownerZ), tx, tz, tps,
                 ownerX, ownerZ, queue = built, jobsRef = jobs, mapSizeOf,
                 tileSize = params.tileSize, margin = params.overlapMargin,
                 detailAmp = render::terraingen::kRegionDetailAmplitude,
                 detailWave = render::terraingen::kRegionDetailWavelength,
                 detailOct = render::terraingen::kRegionDetailOctaves] {
                    if (jobsRef && jobsRef->isStopping()) {
                        return;
                    }
                    const auto stemOf = [](i32 sx, i32 sz) {
                        return "tile_" + std::to_string(sx) + "_" +
                               std::to_string(sz) + "_v" +
                               std::to_string(
                                   render::terraingen::kTileBakeVersion);
                    };
                    PublishedTile tile;
                    tile.tx = tx;
                    tile.tz = tz;
                    auto slice =
                        world::readTrgFile(dir / (stemOf(tx, tz) + ".trg"));
                    vector<render::terraingen::Lake> own;
                    if (!slice ||
                        !readWaterFile(dir / (stemOf(tx, tz) + ".twb"), own,
                                       tile.rivers)) {
                        LOG_ERROR("Map cache: neighbour slice ({}, {}) "
                                  "unreadable in {}",
                                  tx, tz, dir.string());
                        tile.unreadable = true;
                        queue->push(std::move(tile));
                        return;
                    }
                    // A lake lives in ONE slice's .twb (its bbox centre):
                    // this slice carries every lake of its map that
                    // reaches it, whichever slice holds it.
                    const f32 minX = static_cast<f32>(tx) * tileSize - margin;
                    const f32 minZ = static_cast<f32>(tz) * tileSize - margin;
                    const f32 maxX = minX + tileSize + 2.0f * margin;
                    const f32 maxZ = minZ + tileSize + 2.0f * margin;
                    for (i32 sz = ownerZ * tps; sz < (ownerZ + 1) * tps; ++sz) {
                        for (i32 sx = ownerX * tps; sx < (ownerX + 1) * tps;
                             ++sx) {
                            vector<render::terraingen::Lake> lakes;
                            vector<render::terraingen::River> rivers;
                            if (sx == tx && sz == tz) {
                                lakes = own;
                            } else if (!readWaterFile(
                                           dir / (stemOf(sx, sz) + ".twb"),
                                           lakes, rivers)) {
                                continue;
                            }
                            for (auto& lake : lakes) {
                                if (lake.maxX >= minX && lake.minX <= maxX &&
                                    lake.maxZ >= minZ && lake.minZ <= maxZ) {
                                    tile.lakes.push_back(std::move(lake));
                                }
                            }
                        }
                    }
                    clipLakesToMapRect(tile.lakes,
                                       static_cast<f32>(ownerX) * mapSizeOf,
                                       static_cast<f32>(ownerZ) * mapSizeOf,
                                       mapSizeOf);
                    tile.region = std::move(*slice);
                    tile.region.detailAmplitude = detailAmp;
                    tile.region.detailWavelength = detailWave;
                    tile.region.detailOctaves = detailOct;
                    queue->push(std::move(tile));
                };
            if (jobs) {
                jobs->enqueue(work);
            } else {
                work();
            }
            return;
        }
        if (deferredForMap.count(keyOf(tx, tz)) ||
            unreadable.count(keyOf(tx, tz))) {
            return; // parked on the map bake, or given up on
        }
        const auto mapDir = mapCacheDir(cacheDir, map.mapX, map.mapZ);
        if (!mapBakedAndValid(cacheDir, map.mapX, map.mapZ,
                              map.tilesPerSide, &params)) {
            // serviceDeferred starts the bake (this update).
            deferredForMap.insert(keyOf(tx, tz));
            return;
        }
        requestMapLakes();
        pending.insert(keyOf(tx, tz));
        const f32 mapSizeOf = params.tileSize * static_cast<f32>(tps);
        const auto work = [mapDir, tx, tz, queue = built,
                           jobsRef = jobs,
                           mapMinX = static_cast<f32>(map.mapX) *
                                     mapSizeOf,
                           mapMinZ = static_cast<f32>(map.mapZ) *
                                     mapSizeOf,
                           mapSizeOf,
                           detailAmp =
                               render::terraingen::kRegionDetailAmplitude,
                           detailWave =
                               render::terraingen::kRegionDetailWavelength,
                           detailOct =
                               render::terraingen::kRegionDetailOctaves] {
            if (jobsRef && jobsRef->isStopping()) {
                return;
            }
            const std::string stem =
                "tile_" + std::to_string(tx) + "_" + std::to_string(tz) +
                "_v" +
                std::to_string(render::terraingen::kTileBakeVersion);
            PublishedTile tile;
            tile.tx = tx;
            tile.tz = tz;
            auto slice = world::readTrgFile(mapDir / (stem + ".trg"));
            if (!slice ||
                !readWaterFile(mapDir / (stem + ".twb"), tile.lakes,
                               tile.rivers)) {
                LOG_ERROR("Map cache: slice ({}, {}) unreadable in {}",
                          tx, tz, mapDir.string());
                tile.unreadable = true;
                queue->push(std::move(tile));
                return;
            }
            clipLakesToMapRect(tile.lakes, mapMinX, mapMinZ, mapSizeOf);
            tile.region = std::move(*slice);
            tile.region.detailAmplitude = detailAmp;
            tile.region.detailWavelength = detailWave;
            tile.region.detailOctaves = detailOct;
            queue->push(std::move(tile));
        };
        if (jobs) {
            jobs->enqueue(work);
        } else {
            work();
        }
}

void TerrainBakeStreamer::markPublished(i32 tx, i32 tz) {
    published.insert(keyOf(tx, tz));
    const i32 tps = map.tilesPerSide;
    const auto mapOf = [tps](i32 t) {
        return t >= 0 ? t / tps : -((-t + tps - 1) / tps);
    };
    if (mapOf(tx) == map.mapX && mapOf(tz) == map.mapZ) {
        // A slice of the active map is resident, so its map is baked:
        // the registry may be the only read this map ever asks for.
        requestMapLakes();
    }
}

void TerrainBakeStreamer::prefetchMap(i32 mapX, i32 mapZ) {
    if (mapBakedAndValid(cacheDir, mapX, mapZ, map.tilesPerSide,
                         &params)) {
        return;
    }
    if (kickMapBake(mapX, mapZ)) {
        LOG_INFO("Map prefetch: baking neighbour map ({}, {}) in the "
                 "background",
                 mapX, mapZ);
    }
}

bool TerrainBakeStreamer::kickMapBake(i32 mapX, i32 mapZ) {
    return startMapBake(params, cacheDir, jobs, mapX, mapZ, map.tilesPerSide);
}

bool TerrainBakeStreamer::bakeAhead(
    const render::terraingen::TileBakeParams& worldParams,
    const std::filesystem::path& cacheDir, core::JobSystem& jobs,
    const MapStreamConfig& map) {
    if (mapBakeGate()->load()) {
        return false;
    }
    const render::terraingen::TileBakeParams params =
        gridded(worldParams, map);
    if (mapBakedAndValid(cacheDir, map.mapX, map.mapZ, map.tilesPerSide,
                         &params)) {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    return startMapBake(params, cacheDir, &jobs, map.mapX, map.mapZ,
                        map.tilesPerSide);
}

void TerrainBakeStreamer::serviceDeferred() {
    if (deferredForMap.empty() || mapBaking->load()) {
        return;
    }
    // Throttled: a manifest read per frame would be waste.
    if (manifestCheckCountdown > 0) {
        --manifestCheckCountdown;
        return;
    }
    manifestCheckCountdown = 30;
    const auto baked = [&] {
        return mapBakedAndValid(cacheDir, map.mapX, map.mapZ,
                                map.tilesPerSide, &params);
    };
    bool valid = baked();
    if (!valid && activeBakeAttempts < kMapBakeAttempts) {
        // No manifest and no bake in flight: never started (the gate was
        // another map's), or one that failed or was cut short.
        if (!kickMapBake(map.mapX, map.mapZ)) {
            return;
        }
        ++activeBakeAttempts;
        if (activeBakeAttempts > 1) {
            LOG_WARN("Map cache: map ({}, {}) left no manifest — baking it "
                     "again",
                     map.mapX, map.mapZ);
        }
        if (mapBaking->load()) {
            return; // in flight: back here once it lands
        }
        valid = baked(); // baked in place (no job system)
    }
    if (valid) {
        const auto deferred = std::move(deferredForMap);
        deferredForMap.clear();
        mapLanded = true;
        for (const u64 key : deferred) {
            request(static_cast<i32>(static_cast<u32>(key >> 32)),
                    static_cast<i32>(static_cast<u32>(key & 0xFFFFFFFFull)));
        }
        return;
    }
    if (jobs && jobs->isStopping()) {
        return;
    }
    LOG_ERROR("Map cache: map ({}, {}) cannot be baked ({} attempts) — its "
              "slices are given up on, the overview's ground stands in",
              map.mapX, map.mapZ, activeBakeAttempts);
    unreadable.insert(deferredForMap.begin(), deferredForMap.end());
    deferredForMap.clear();
}

void TerrainBakeStreamer::onUnreadable(i32 tx, i32 tz) {
    const i32 tps = map.tilesPerSide;
    const auto mapOf = [tps](i32 t) {
        return t >= 0 ? t / tps : -((-t + tps - 1) / tps);
    };
    const bool own = mapOf(tx) == map.mapX && mapOf(tz) == map.mapZ;
    if (!own || activeBakeAttempts >= kMapBakeAttempts) {
        unreadable.insert(keyOf(tx, tz));
        return;
    }
    // A manifest that vouches for a slice nobody can read: the map is
    // baked again (its slices land byte-identical, the resident ones
    // stay). While a bake of it is already awaited, the slice just
    // joins the wait at its next request.
    if (deferredForMap.empty() && !mapBaking->load()) {
        std::error_code ec;
        std::filesystem::remove(
            mapCacheDir(cacheDir, map.mapX, map.mapZ) / "manifest.txt", ec);
        LOG_WARN("Map cache: map ({}, {}) holds an unreadable slice — "
                 "baking it again",
                 map.mapX, map.mapZ);
    }
}

TerrainBakeStreamer::RingStatus TerrainBakeStreamer::ringStatus(
    const Vec3& focus) const {
    const f32 t = params.tileSize;
    const i32 tx0 =
        static_cast<i32>(std::floor((focus.x - prefetchReach) / t));
    const i32 tx1 =
        static_cast<i32>(std::floor((focus.x + prefetchReach) / t));
    const i32 tz0 =
        static_cast<i32>(std::floor((focus.z - prefetchReach) / t));
    const i32 tz1 =
        static_cast<i32>(std::floor((focus.z + prefetchReach) / t));
    RingStatus status;
    for (i32 tz = tz0; tz <= tz1; ++tz) {
        for (i32 tx = tx0; tx <= tx1; ++tx) {
            // Only in-rect tiles count: beyond the rim nothing
            // exists, and counting it would hold the warmup gate
            // open forever near a map edge.
            const i32 tps = map.tilesPerSide;
            const auto floorDiv = [](i32 a, i32 b) {
                return a >= 0 ? a / b : -((-a + b - 1) / b);
            };
            if (floorDiv(tx, tps) != map.mapX ||
                floorDiv(tz, tps) != map.mapZ) {
                continue;
            }
            ++status.needed;
            if (published.count(keyOf(tx, tz)) ||
                unreadable.count(keyOf(tx, tz))) {
                ++status.published;
            }
        }
    }
    return status;
}

void TerrainBakeStreamer::update(
    const Vec3& focus,
    const std::function<void(PublishedTile&&)>& publish) {
    // Desired set: every tile whose rect intersects the prefetch
    // square, requested HEADING-FIRST — the bake wavefront leads the
    // movement instead of filling the square in scan order.
    const f32 t = params.tileSize;
    const i32 tx0 =
        static_cast<i32>(std::floor((focus.x - prefetchReach) / t));
    const i32 tx1 =
        static_cast<i32>(std::floor((focus.x + prefetchReach) / t));
    const i32 tz0 =
        static_cast<i32>(std::floor((focus.z - prefetchReach) / t));
    const i32 tz1 =
        static_cast<i32>(std::floor((focus.z + prefetchReach) / t));
    Vec2 heading { 0.0f, 0.0f };
    {
        const Vec2 moved { focus.x - lastFocus.x, focus.z - lastFocus.z };
        const f32 len = glm::length(moved);
        if (len > 0.5f) {
            heading = moved / len;
        }
        lastFocus = focus;
    }
    struct Want {
        f32 score;
        i32 tx;
        i32 tz;
    };
    vector<Want> wanted;
    for (i32 tz = tz0; tz <= tz1; ++tz) {
        for (i32 tx = tx0; tx <= tx1; ++tx) {
            const u64 key = keyOf(tx, tz);
            if (published.count(key) || pending.count(key) ||
                unreadable.count(key)) {
                continue;
            }
            const Vec2 delta {
                (static_cast<f32>(tx) + 0.5f) * t - focus.x,
                (static_cast<f32>(tz) + 0.5f) * t - focus.z
            };
            const f32 dist = glm::length(delta);
            const f32 ahead =
                dist > 1.0f ? glm::dot(delta / dist, heading) : 0.0f;
            wanted.push_back({ dist * (1.1f - 0.4f * ahead), tx, tz });
        }
    }
    std::sort(wanted.begin(), wanted.end(),
              [](const Want& a, const Want& b) {
                  return a.score < b.score;
              });
    for (const Want& want : wanted) {
        request(want.tx, want.tz);
    }
    serviceDeferred();
    // Drain the mailbox on the frame thread.
    drain(publish);
}

void TerrainBakeStreamer::drain(
    const std::function<void(PublishedTile&&)>& publish) {
    PublishedTile tile;
    while (built->tryPop(tile)) {
        const u64 key = keyOf(tile.tx, tile.tz);
        pending.erase(key);
        if (tile.unreadable) {
            onUnreadable(tile.tx, tile.tz);
            tile = PublishedTile {};
            continue;
        }
        published.insert(key);
        publish(std::move(tile));
        tile = PublishedTile {};
    }
}

bool farWaterWetAt(const render::WaterSystem::FarWaterSet& set, f32 x,
                   f32 z) {
    for (const render::WaterSystem::FarWaterSet::Lake& lake : set.lakes) {
        const f32 fx = (x - lake.minX) / lake.cell;
        const f32 fz = (z - lake.minZ) / lake.cell;
        if (fx < 0.0f || fz < 0.0f) {
            continue;
        }
        const u32 c = static_cast<u32>(fx);
        const u32 r = static_cast<u32>(fz);
        if (c < lake.w && r < lake.h &&
            lake.mask[static_cast<size_t>(r) * lake.w + c]) {
            return true;
        }
    }
    for (const render::WaterSystem::FarWaterSet::Ribbon& ribbon :
         set.ribbons) {
        for (size_t i = 1; i < ribbon.nodes.size(); ++i) {
            const auto& a = ribbon.nodes[i - 1];
            const auto& b = ribbon.nodes[i];
            const Vec2 ab { b.x - a.x, b.z - a.z };
            const Vec2 ap { x - a.x, z - a.z };
            const f32 len2 = glm::dot(ab, ab);
            const f32 t = len2 > 0.0f
                              ? glm::clamp(glm::dot(ap, ab) / len2, 0.0f, 1.0f)
                              : 0.0f;
            const Vec2 d = ap - ab * t;
            const f32 halfWidth = glm::mix(a.halfWidth, b.halfWidth, t);
            if (glm::dot(d, d) <= halfWidth * halfWidth) {
                return true;
            }
        }
    }
    return false;
}

render::WaterSystem::FarWaterSet collectFarWater(
    const std::filesystem::path& cacheRoot, i32 mapX, i32 mapZ,
    f32 tileSize,
    const render::terraingen::ProceduralControlParams& controls,
    const render::terraingen::MacroParams& macro,
    const render::terraingen::MasterNetworkParams& net,
    const render::terraingen::MapGridSpec& grid,
    const render::terraingen::RiverWidthLaw& law, f32 pinHalfWidth,
    f32 seaLevel, f32 cx, f32 cz, f32 halfSpan,
    const render::SandboxTerrain* farGround) {
    render::WaterSystem::FarWaterSet set;
    const f32 minX = cx - halfSpan;
    const f32 maxX = cx + halfSpan;
    const f32 minZ = cz - halfSpan;
    const f32 maxZ = cz + halfSpan;
    struct Rect {
        f32 x0, z0, x1, z1;
    };
    vector<Rect> covered;
    // The active map's slice dir and its cached neighbours' (the
    // square reaches into them at 8 km maps); a missing dir is skipped.
    // Each dir carries its map rect: the lakes it holds are clipped to
    // it (clipLakesToMapRect — one hydrology authority per point).
    struct MapDir {
        std::filesystem::path path;
        f32 minX, minZ;
    };
    const f32 mapSize = tileSize * static_cast<f32>(kMapTilesPerSide);
    vector<MapDir> dirs;
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            dirs.push_back(
                { mapCacheDir(cacheRoot, mapX + dx, mapZ + dz),
                  static_cast<f32>(mapX + dx) * mapSize,
                  static_cast<f32>(mapZ + dz) * mapSize });
        }
    }
    for (const MapDir& mapDirEntry : dirs) {
    const std::filesystem::path& cacheDir = mapDirEntry.path;
    // The far ribbons are depth-tested against the FarTerrain built
    // from this dir's overview: a published surface seated on the 2 m
    // carved floor dips under the 64 m picks about half the time
    // (lattice aliasing across a gorge), shredding the ribbon into
    // patches from afar. Clamp each FAR node to the overview ground —
    // a display-resolution reconciliation, invisible at kilometres,
    // NOT the per-texel near lift (removed; the near mesh and sim own
    // the close field).
    const auto farOverview = loadMapOverview(cacheDir);
    const auto farGroundLift = [&](f32 x, f32 z, f32 surface) {
        if (!farOverview) {
            return surface;
        }
        const render::terraingen::GridSpec& g = farOverview->grid;
        const f32 gMaxX =
            g.originX + static_cast<f32>(g.n - 1) * g.texelSize;
        const f32 gMaxZ =
            g.originZ + static_cast<f32>(g.n - 1) * g.texelSize;
        if (x < g.originX || x > gMaxX || z < g.originZ ||
            z > gMaxZ) {
            return surface;
        }
        // Capped: in a gorge the 64 m overview averages the rims in
        // — an unbounded lift hung far ribbons metres in the air (the
        // floating "tongue", measured dev). Past the cap the far
        // ribbon stays buried; the near field owns it on approach.
        return glm::min(
            glm::max(surface,
                     render::terraingen::bilinearWorld(
                         g, farOverview->heights, x, z) +
                         0.4f),
            surface + 6.0f);
    };
    std::error_code ec;
    for (std::filesystem::directory_iterator it { cacheDir, ec }, end;
         !ec && it != end; it.increment(ec)) {
        const std::filesystem::path& path = it->path();
        if (path.extension() != ".twb") {
            continue;
        }
        i32 tx = 0;
        i32 tz = 0;
        u32 ver = 0;
        if (std::sscanf(path.filename().string().c_str(),
                        "tile_%d_%d_v%u", &tx, &tz, &ver) != 3 ||
            ver != render::terraingen::kTileBakeVersion) {
            continue;
        }
        const Rect rect { static_cast<f32>(tx) * tileSize,
                          static_cast<f32>(tz) * tileSize,
                          static_cast<f32>(tx + 1) * tileSize,
                          static_cast<f32>(tz + 1) * tileSize };
        if (rect.x1 < minX || rect.x0 > maxX || rect.z1 < minZ ||
            rect.z0 > maxZ) {
            continue;
        }
        vector<Lake> lakes;
        vector<River> rivers;
        if (!readWaterFile(path, lakes, rivers)) {
            continue;
        }
        clipLakesToMapRect(lakes, mapDirEntry.minX, mapDirEntry.minZ,
                           mapSize);
        // Baked tiles own their footprint even when read failed lakes
        // only after this point — the master fallback must never
        // duplicate a course a real bake already carved.
        covered.push_back(rect);
        for (const Lake& lake : lakes) {
            if (lake.level <= seaLevel + 0.25f || lake.mask.empty() ||
                lake.maskWidth == 0) {
                continue;
            }
            const u32 k = glm::max(
                1u, static_cast<u32>(
                        std::lround(64.0f / lake.maskTexel)));
            render::WaterSystem::FarWaterSet::Lake far;
            far.level = lake.level;
            far.minX = lake.minX;
            far.minZ = lake.minZ;
            far.cell = lake.maskTexel * static_cast<f32>(k);
            far.w = (lake.maskWidth + k - 1) / k;
            far.h = (lake.maskHeight + k - 1) / k;
            far.mask.assign(static_cast<size_t>(far.w) * far.h, 0);
            for (u32 r = 0; r < far.h; ++r) {
                for (u32 c = 0; c < far.w; ++c) {
                    u32 hits = 0;
                    u32 total = 0;
                    for (u32 sr = r * k;
                         sr < glm::min((r + 1) * k, lake.maskHeight);
                         ++sr) {
                        for (u32 sc = c * k;
                             sc <
                             glm::min((c + 1) * k, lake.maskWidth);
                             ++sc) {
                            ++total;
                            hits += lake.mask[static_cast<size_t>(sr) *
                                                  lake.maskWidth +
                                              sc]
                                        ? 1u
                                        : 0u;
                        }
                    }
                    // ANY wet texel marks the block: a discovered
                    // pool 1-3 texels wide never wins a majority of
                    // an 8x8 block — whole pools vanished from the
                    // far view while their ribbon is cut underneath
                    // (no far water at all over them, measured dev).
                    // The depth test against the FarTerrain cuts the
                    // overdraw at the banks, as it already does for
                    // every far sheet.
                    far.mask[static_cast<size_t>(r) * far.w + c] =
                        (total != 0 && hits != 0) ? 1 : 0;
                }
            }
            // A narrow sheet can still sit under the 64 m overview's
            // bilinear banks (the same aliasing the ribbon clamp
            // handles): lift a BURIED sheet just enough to graze the
            // far ground at its lowest covered block, bounded — a
            // sub-resolution pool stays hidden rather than floating.
            if (farOverview) {
                f32 minG = 1.0e18f;
                for (u32 r = 0; r < far.h; ++r) {
                    for (u32 c = 0; c < far.w; ++c) {
                        if (!far.mask[static_cast<size_t>(r) * far.w +
                                      c]) {
                            continue;
                        }
                        const f32 bx = far.minX +
                                       (static_cast<f32>(c) + 0.5f) *
                                           far.cell;
                        const f32 bz = far.minZ +
                                       (static_cast<f32>(r) + 0.5f) *
                                           far.cell;
                        minG = glm::min(
                            minG, farGroundLift(bx, bz, -1.0e18f));
                    }
                }
                if (minG < 1.0e17f && far.level < minG) {
                    far.level =
                        glm::min(minG, far.level + 4.0f);
                }
            }
            set.lakes.push_back(std::move(far));
        }
        for (const River& river : rivers) {
            render::WaterSystem::FarWaterSet::Ribbon run;
            // The decimation must not eat a run's TERMINAL node: the
            // last point is the one overlap point under a lake sheet
            // or the mouth itself — dropping it left up to 48 m of
            // dry far gap at every inlet (measured dev).
            const RiverPoint* pending = nullptr;
            const auto push = [&](const RiverPoint& pt) {
                run.nodes.push_back(
                    { pt.x, pt.z,
                      farGroundLift(pt.x, pt.z, pt.surface),
                      pt.halfWidth });
            };
            const auto flush = [&] {
                if (pending && !run.nodes.empty()) {
                    push(*pending);
                }
                pending = nullptr;
                if (run.nodes.size() >= 2) {
                    set.ribbons.push_back(std::move(run));
                }
                run = {};
            };
            for (const RiverPoint& pt : river.points) {
                // Only courses wide enough to read at kilometres —
                // the SAME threshold the sim pins at, so what the far
                // shows is exactly what the near will own; the sea
                // sheet covers estuaries. The brooks below it render
                // through the local mesh at their honest lift.
                if (pt.halfWidth < pinHalfWidth ||
                    pt.surface <= seaLevel + 0.25f) {
                    flush();
                    continue;
                }
                if (!run.nodes.empty()) {
                    const auto& last = run.nodes.back();
                    const f32 dx = pt.x - last.x;
                    const f32 dz = pt.z - last.z;
                    // A STEEP reach keeps its nodes: thinned to 48 m,
                    // a 10 m cascade smeared into a long far ramp
                    // (the near view shows a fall, the far view a
                    // slide).
                    if (dx * dx + dz * dz < 48.0f * 48.0f &&
                        last.surface - pt.surface <= 2.0f) {
                        pending = &pt; // kept if the run ends here
                        continue;      // ~48 m is plenty far away
                    }
                }
                pending = nullptr;
                push(pt);
            }
            flush();
        }
    }
    } // neighbour map dirs
    // Master fleuves wherever nothing was ever baked. Their routed
    // surface is the stage-0 flood surface: over a zone's bowl it
    // stands tens of metres above the floor the continent pierce
    // drained — the ground the FarTerrain shows. Each node is seated
    // on that ground (+0.4 m), lifted at most 6 m where the course
    // runs under it (past that it stays buried: the far terrain hides
    // it). Not forced monotone: the 64 m overview wobbles along a
    // course and a running min buried the ribbon after every bump
    // (measured); a far ribbon follows the ground it is drawn on.
    const auto inCovered = [&](f32 x, f32 z) {
        for (const Rect& r : covered) {
            if (x >= r.x0 && x <= r.x1 && z >= r.z0 && z <= r.z1) {
                return true;
            }
        }
        return false;
    };
    const render::terraingen::ProceduralControls ctl { controls };
    const auto masters = render::terraingen::masterRiversNear(
        ctl, macro, net, minX, minZ, maxX, maxZ);
    for (const render::terraingen::MasterRiver& river : masters) {
        render::WaterSystem::FarWaterSet::Ribbon run;
        run.master = 1;
        for (const render::terraingen::MasterNode& node : river.nodes) {
            // The course was routed on the ANALYTIC ground; where a
            // border transition reshaped it (a sea arm drowned it, a
            // range buried it), the ribbon must stop — otherwise it
            // floats over the drowned channel the far terrain shows.
            const f32 shaped = render::terraingen::applyMapGridShape(
                ctl, macro, grid, node.x, node.z, node.surface);
            if (node.surface <= seaLevel + 0.5f ||
                shaped <= seaLevel + 0.5f ||
                shaped > node.surface + 30.0f ||
                inCovered(node.x, node.z)) {
                if (run.nodes.size() >= 2) {
                    set.ribbons.push_back(std::move(run));
                }
                run = {};
                run.master = 1;
                continue;
            }
            // The shared width law on the effective discharge, so
            // the far ribbon and the baked one agree at the frontier
            // — no floor: a course lies about nothing (the extraction
            // threshold already keeps master courses ~10 m wide).
            const f32 hw =
                render::terraingen::riverLawHalfWidth(law, node.qArea);
            f32 surface = node.surface;
            if (farGround) {
                surface = glm::min(
                    render::sandboxFallbackHeight(*farGround, node.x, node.z) +
                        0.4f,
                    node.surface + 6.0f);
                if (surface <= seaLevel + 0.5f) {
                    if (run.nodes.size() >= 2) {
                        set.ribbons.push_back(std::move(run));
                    }
                    run = {};
                    run.master = 1;
                    continue;
                }
            }
            run.nodes.push_back({ node.x, node.z, surface, hw });
        }
        if (run.nodes.size() >= 2) {
            set.ribbons.push_back(std::move(run));
        }
    }
    return set;
}

} // namespace game
