#include "game/MapBaker.hpp"

#include "engine/terrain/TerrainBase.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"
#include "engine/terrain/generation/GridOps.hpp"
#include "engine/terrain/generation/MapLine.hpp"

#include "game/TerrainGenTuning.hpp"

#include <iomanip>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <optional>
#include <thread>

#include "engine/core/DetMath.hpp"
#include "engine/core/ConcurrentQueue.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/core/Log.hpp"
#include "game/TerrainBakeStreamer.hpp"
#include "world/terrain/TerrainRegions.hpp"

namespace game {

namespace {

using namespace render::terraingen;

f64 secondsSince(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<f64> { std::chrono::steady_clock::now() -
                                        start }
        .count();
}

} // namespace

namespace {
constexpr char kOverviewMagic[4] = { 'M', 'O', 'V', '1' };
constexpr u32 kOverviewStep = 4; // 16 m stage-1 texels -> 64 m
} // namespace

std::optional<MapOverview> loadMapOverview(
    const std::filesystem::path& mapDir) {
    std::ifstream file { mapDir / "overview.bin", std::ios::binary };
    if (!file) {
        return std::nullopt;
    }
    char magic[4] = {};
    MapOverview out;
    const auto read = [&](auto& value) {
        file.read(reinterpret_cast<char*>(&value), sizeof(value));
    };
    file.read(magic, 4);
    read(out.grid.originX);
    read(out.grid.originZ);
    read(out.grid.texelSize);
    read(out.grid.n);
    if (!file || std::memcmp(magic, kOverviewMagic, 4) != 0 ||
        out.grid.n < 2 || out.grid.n > 8192) {
        LOG_WARN("Map cache: rejected {} (corrupt overview)",
                 (mapDir / "overview.bin").string());
        return std::nullopt;
    }
    out.heights.resize(out.grid.cells());
    file.read(reinterpret_cast<char*>(out.heights.data()),
              static_cast<std::streamsize>(out.heights.size() *
                                           sizeof(f32)));
    if (!file) {
        return std::nullopt;
    }
    return out;
}

u64 mapBakeKey(const TileBakeParams& params, i32 tilesPerSide) {
    core::Fnv64 h;
    h.mix(kTileBakeVersion);
    h.mix(static_cast<u32>(tilesPerSide));
    // The continent the map is cut from: its key carries the version of
    // the code behind it (kContinentFormatVersion), so a re-cooked
    // continent never leaves a map of the old one valid.
    h.mix(render::terraingen::continentGroundKey(
        params, params.tileSize * static_cast<f32>(tilesPerSide)));
    // Every data input of the bake, nested params and the archetype
    // table included (the params' reflected keys): an edited pupitre
    // knob is a different map, re-baked on demand.
    h.mix(render::terraingen::hashKey(params));
    return h.value;
}

render::terraingen::TileBakeParams mapStage1Params(
    const render::terraingen::TileBakeParams& params, i32 tilesPerSide) {
    render::terraingen::TileBakeParams mapParams = params;
    mapParams.tileSize = params.tileSize * static_cast<f32>(tilesPerSide);
    mapParams.apron = render::terraingen::kMapApron;
    // The border-transition grid: pure function of the world seed and
    // the map lattice — nothing per-map to fill.
    if (mapParams.mapGrid.valid) {
        mapParams.mapGrid.seed = params.worldSeed;
        mapParams.mapGrid.mapSize = mapParams.tileSize;
        mapParams.mapGrid.seaLevel = params.macro.seaLevel;
    }
    return mapParams;
}

bool mapBakedAndValid(const std::filesystem::path& cacheDir, i32 mapX,
                      i32 mapZ, i32 tilesPerSide,
                      const TileBakeParams* params) {
    std::ifstream manifest {
        mapCacheDir(cacheDir, mapX, mapZ) / "manifest.txt"
    };
    if (!manifest) {
        return false;
    }
    str key;
    u32 headerVersion = 0;
    if (!(manifest >> key >> headerVersion) || key != "meadows-map" ||
        headerVersion != kMapBakeVersion) {
        return false;
    }
    i32 mx = 0;
    i32 mz = 0;
    f32 mapSize = 0.0f;
    f32 tileSize = 0.0f;
    i32 tps = 0;
    u32 seed = 0;
    u32 bakeVersion = 0;
    str k2, k3, k4, k5, k6, k7;
    if (!(manifest >> k2 >> mx >> mz >> k3 >> mapSize >> k4 >>
          tileSize >> k5 >> tps >> k6 >> seed >> k7 >> bakeVersion)) {
        return false;
    }
    str k8;
    u64 storedKey = 0;
    if (!(manifest >> k8 >> storedKey) || k8 != "key") {
        return false;
    }
    return mx == mapX && mz == mapZ && tps == tilesPerSide &&
           bakeVersion == render::terraingen::kTileBakeVersion &&
           (!params || storedKey == mapBakeKey(*params, tilesPerSide));
}

std::filesystem::path mapCacheDir(const std::filesystem::path& cacheDir,
                                  i32 mapX, i32 mapZ) {
    char dir[48];
    std::snprintf(dir, sizeof(dir), "map_%d_%d", mapX, mapZ);
    return cacheDir / dir;
}


namespace {

constexpr f32 kOvUnset = -1.0e30f;

// One bake of one map: the inputs, the state the stages hand down (the
// global stage-1, the slice grounds, the map hydrology, the overview
// lattice) and the stats returned. Stages run in order; each returns
// false to stop the bake (cancelled or failed) with `stats` carrying
// what was done.
struct MapBakeRun {
    MapBakeRun(const TileBakeParams& bakeParams, i32 mx, i32 mz,
               const std::filesystem::path& cache, core::JobSystem* js,
               i32 tps, const std::function<void(u32, u32)>& prog,
               const MapBakeProbe& tap)
        : params { bakeParams }, mapX { mx }, mapZ { mz },
          cacheDir { cache }, jobs { js }, tilesPerSide { tps },
          progress { prog }, probe { tap }, cancel { js ? &js->stopFlag() : nullptr },
          tx0 { mx * tps }, tz0 { mz * tps },
          total { static_cast<u32>(tps) * static_cast<u32>(tps) } {}

    bool cancelled() const {
        return cancel && cancel->load(std::memory_order_relaxed);
    }

    const TileBakeParams& params;
    i32 mapX;
    i32 mapZ;
    const std::filesystem::path& cacheDir;
    core::JobSystem* jobs;
    i32 tilesPerSide;
    const std::function<void(u32, u32)>& progress;
    const MapBakeProbe& probe;
    const std::atomic<bool>* cancel;
    i32 tx0;
    i32 tz0;
    u32 total;

    std::filesystem::path mapDir;
    TileBakeParams mapParams;
    sptr<const ContinentGround> coarse; // stage 0 bis, when enabled
    TileStage1 mapS1;
    vector<render::terraingen::MapLine> lines; // the map's four, when locked
    // The neighbours' fine ground around the map, held from the lines'
    // reading to the hydrology.
    vector<render::terraingen::LineSlice> ring;
    // The ring bakes beside the map's own stage-1 and ground pass (it
    // reads neither); readMapLines waits for it. False = cancelled.
    std::future<bool> ringTask;
    std::chrono::steady_clock::time_point s2Start;
    vector<FinalizeResult> grounds;
    MapHydrology mapHydro;
    render::terraingen::GridSpec ovGrid;
    vector<f32> ovFine;
    MapBakeStats stats;
};

// The DRIFT of a ground from the continent at the continent's own
// nodes inside the map rect — what the finalize, then the water,
// displaced from the shared ground (the seam budget of a map line).
// `at(x, z)` samples the ground; NaN = no sample there.
void logContinentDrift(const MapBakeRun& run, const char* label,
                       const std::function<f32(f32, f32)>& at) {
    if (!run.coarse) {
        return;
    }
    const GridSpec& cg = run.coarse->grid;
    const f32 mapSize = run.mapParams.tileSize;
    const f32 minX = static_cast<f32>(run.mapX) * mapSize;
    const f32 minZ = static_cast<f32>(run.mapZ) * mapSize;
    const auto range = cg.cellRange(minX, minZ, minX + mapSize,
                                    minZ + mapSize);
    f64 sum = 0.0, sum2 = 0.0;
    f32 worst = 0.0f;
    u32 n = 0;
    for (i32 r = glm::max(range.r0, 0);
         r <= glm::min(range.r1, static_cast<i32>(cg.n) - 1); ++r) {
        for (i32 c = glm::max(range.c0, 0);
             c <= glm::min(range.c1, static_cast<i32>(cg.n) - 1); ++c) {
            const f32 x = cg.x(static_cast<u32>(c));
            const f32 z = cg.z(static_cast<u32>(r));
            if (x < minX || x >= minX + mapSize || z < minZ ||
                z >= minZ + mapSize) {
                continue;
            }
            const f32 h = at(x, z);
            if (std::isnan(h)) {
                continue;
            }
            const f32 d =
                h - run.coarse->height[static_cast<size_t>(r) * cg.n +
                                       static_cast<size_t>(c)];
            sum += d;
            sum2 += static_cast<f64>(d) * d;
            worst = glm::max(worst, std::abs(d));
            ++n;
        }
    }
    if (n > 0) {
        LOG_INFO("map bake ({}, {}): continent drift {} — mean {:+.2f} m, "
                 "RMS {:.2f} m, max {:.2f} m ({} nodes)",
                 run.mapX, run.mapZ, label, sum / n,
                 std::sqrt(sum2 / n), worst, n);
    }
}

// The slice ground at a point: the slice holding it DEEPEST inside (the
// rule of the hydrology window's sampler), NaN where no slice reaches.
f32 sliceGroundAt(const vector<FinalizeResult>& grounds, f32 x, f32 z) {
    const FinalizeResult* best = nullptr;
    f32 bestMargin = -1.0f;
    for (const FinalizeResult& g : grounds) {
        const GridSpec& fs = g.fineSpec;
        if (g.height.empty()) {
            continue;
        }
        const f32 maxX =
            fs.originX + static_cast<f32>(fs.n - 1) * fs.texelSize;
        const f32 maxZ =
            fs.originZ + static_cast<f32>(fs.n - 1) * fs.texelSize;
        const f32 margin = glm::min(glm::min(x - fs.originX, maxX - x),
                                    glm::min(z - fs.originZ, maxZ - z));
        if (margin > bestMargin) {
            bestMargin = margin;
            best = &g;
        }
    }
    return best && bestMargin >= 0.0f
               ? render::terraingen::bilinearWorld(best->fineSpec,
                                                   best->height, x, z)
               : std::numeric_limits<f32>::quiet_NaN();
}

// Stage-1 grids to the probe: the continent ground the map starts
// from, the macro before the erosion, the eroded surface.
void probeStage1(const MapBakeRun& run) {
    if (!run.probe) {
        return;
    }
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    if (run.coarse) {
        run.probe("continent", [&](f32 x, f32 z) {
            f32 h = nan;
            return run.coarse->heightAt(x, z, h) ? h : nan;
        });
    }
    const TileStage1& s1 = run.mapS1;
    const auto inSim = [&](f32 x, f32 z) {
        const f32 span =
            static_cast<f32>(s1.sim.n - 1) * s1.sim.texelSize;
        return x >= s1.sim.originX && z >= s1.sim.originZ &&
               x <= s1.sim.originX + span && z <= s1.sim.originZ + span;
    };
    if (s1.macroHeight.size() == s1.sim.cells()) {
        run.probe("macro", [&](f32 x, f32 z) {
            return inSim(x, z)
                       ? render::terraingen::bilinearWorld(
                             s1.sim, s1.macroHeight, x, z)
                       : nan;
        });
    }
    run.probe("stage-1", [&](f32 x, f32 z) {
        return inSim(x, z) ? render::terraingen::bilinearWorld(
                                 s1.sim, s1.eroded, x, z)
                           : nan;
    });
}

bool createMapDir(MapBakeRun& run) {
    run.mapDir = mapCacheDir(run.cacheDir, run.mapX, run.mapZ);
    std::error_code ec;
    std::filesystem::create_directories(run.mapDir, ec);
    if (ec) {
        LOG_ERROR("map bake: cannot create {} ({})", run.mapDir.string(),
                  ec.message());
        return false;
    }
    // A bake rewrites the slices in place: the manifest of an earlier
    // bake would vouch for a mix of the two until this one lands its own.
    std::filesystem::remove(run.mapDir / "manifest.txt", ec);
    return true;
}

bool bakeRing(MapBakeRun& run);

// The global stage-1: same recipe, map-sized window, the production
// apron (rim basins resolve inside it; its rim is the base level).
bool bakeGlobalStage1(MapBakeRun& run) {
    const TileBakeParams& params = run.params;
    TileBakeParams& mapParams = run.mapParams;
    mapParams = mapStage1Params(params, run.tilesPerSide);
    // Stage 0 bis: the continent ground of the super cell holding the
    // map (its network apron covers the map's whole stage-1 window),
    // computed once per continent and cached — the band every map
    // of the continent shares. Keyed on the UNMODIFIED game params
    // and the map size, like the runtime horizon's loader.
    sptr<const ContinentGround>& coarse = run.coarse;
    if (params.continent.enabled) {
        const auto cStart = std::chrono::steady_clock::now();
        const f32 mapSize = mapParams.tileSize;
        const f32 cx = (static_cast<f32>(run.mapX) + 0.5f) * mapSize;
        const f32 cz = (static_cast<f32>(run.mapZ) + 0.5f) * mapSize;
        const i32 sx = continentSuperIndex(mapParams.network, cx);
        const i32 sz = continentSuperIndex(mapParams.network, cz);
        coarse = continentGroundFor(params, mapSize, sx, sz, run.cancel);
        run.stats.continentSeconds = secondsSince(cStart);
        if (run.cancelled()) {
            run.stats.cancelled = true;
            return false;
        }
        if (!coarse) {
            LOG_WARN("map bake ({}, {}): no continent ground — lone "
                     "erosion",
                     run.mapX, run.mapZ);
        }
    }
    if (params.lineLocks && coarse) {
        // Without a job system the bake stays on its one thread: the
        // ring then runs when readMapLines asks for it.
        run.ringTask = std::async(run.jobs ? std::launch::async
                                           : std::launch::deferred,
                                  [&run] { return bakeRing(run); });
    }
    const auto s1Start = std::chrono::steady_clock::now();
    run.mapS1 = bakeTileStage1(mapParams, run.mapX, run.mapZ,
                               run.cancel, coarse.get());
    run.stats.stage1Seconds = secondsSince(s1Start);
    if (run.cancelled()) {
        run.stats.cancelled = true;
        return false; // partial stage-1: no slice, no manifest
    }
    LOG_INFO("map bake ({}, {}): global stage-1 {}x{} in {:.1f} s",
             run.mapX, run.mapZ, run.mapS1.sim.n, run.mapS1.sim.n,
             run.stats.stage1Seconds);
    probeStage1(run);
    return true;
}

// Runs task(i) for every i in [0, count) and returns when all have
// landed. The calling thread takes its share beside the workers: a bake
// that itself runs on a worker must never WAIT on the pool it occupies
// (a one-worker pool would not run a single task). `landed` (optional)
// is called on the calling thread with the count done so far.
void runShared(MapBakeRun& run, u32 count,
               const std::function<void(u32)>& task,
               const std::function<void(u32)>& landed = {}) {
    struct Shared {
        std::atomic<u32> next { 0 };
        std::atomic<u32> done { 0 };
    };
    const auto shared = std::make_shared<Shared>();
    // A helper that starts after the last claim takes nothing and
    // touches nothing of this frame: `task` is read after a claim only,
    // and this function returns after every claimed task has landed.
    const auto takeOne = [shared, count, taskPtr = &task] {
        const u32 i = shared->next.fetch_add(1);
        if (i >= count) {
            return false;
        }
        (*taskPtr)(i);
        shared->done.fetch_add(1);
        return true;
    };
    if (run.jobs && count > 1) {
        const u32 helpers = std::min(count - 1, run.jobs->workerCount());
        for (u32 h = 0; h < helpers; ++h) {
            run.jobs->enqueue([takeOne] {
                while (takeOne()) {
                }
            });
        }
    }
    u32 reported = 0;
    const auto report = [&] {
        const u32 done = shared->done.load();
        while (reported < done) {
            ++reported;
            if (landed) {
                landed(reported);
            }
        }
    };
    while (takeOne()) {
        report();
    }
    while (shared->done.load() < count) {
        report();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    report();
}

void runAll(MapBakeRun& run, const vector<std::function<void()>>& tasks) {
    runShared(run, static_cast<u32>(tasks.size()),
              [&](u32 i) { tasks[i](); });
}

// The RING (MapLine.hpp): the slices of the eight neighbours that touch
// the map get their phase-A ground here, each exactly as its own map
// bakes it — the stage-1 fields of one wide window around the map (the
// same fields as the owner's where the slice reads them) and the drainage
// field of the OWNER's window, from the continent ground. Measured
// bit-identical to the owner's own bake (cooker bake-map --ring). Reads
// the continent ground and the params only, so it runs beside the map's
// own stage-1 and ground pass. False = cancelled.
bool bakeRing(MapBakeRun& run) {
    const TileBakeParams& params = run.params;
    const i32 tps = run.tilesPerSide;
    const f32 mapSize = run.mapParams.tileSize;
    const auto ringStart = std::chrono::steady_clock::now();
    GridSpec wideSim;
    const f32 reach = params.tileSize + kMapApron;
    wideSim.texelSize = params.macroTexel;
    wideSim.originX = static_cast<f32>(run.mapX) * mapSize - reach;
    wideSim.originZ = static_cast<f32>(run.mapZ) * mapSize - reach;
    wideSim.n = static_cast<u32>(std::lround((mapSize + 2.0f * reach) /
                                             params.macroTexel)) +
                1;
    const TileStage1 wide =
        bakeTileStage1(run.mapParams, wideSim, run.coarse.get(), run.cancel);
    if (run.cancelled()) {
        return false;
    }
    struct RingSlice {
        i32 tx;
        i32 tz;
        size_t owner; // into `drainages`
    };
    vector<MapDrainage> drainages;
    vector<RingSlice> ring;
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dz == 0) {
                continue;
            }
            const i32 nx = run.mapX + dx;
            const i32 nz = run.mapZ + dz;
            drainages.push_back(computeMapDrainage(
                params, run.coarse->grid, run.coarse->height, nx, nz, tps));
            for (i32 sz = 0; sz < tps; ++sz) {
                for (i32 sx = 0; sx < tps; ++sx) {
                    const bool touchesX = dx == 0 || sx == (dx < 0 ? tps - 1 : 0);
                    const bool touchesZ = dz == 0 || sz == (dz < 0 ? tps - 1 : 0);
                    if (touchesX && touchesZ) {
                        ring.push_back({ nx * tps + sx, nz * tps + sz,
                                         drainages.size() - 1 });
                    }
                }
            }
        }
    }
    run.ring.assign(ring.size(), {});
    vector<std::function<void()>> tasks;
    for (size_t i = 0; i < ring.size(); ++i) {
        tasks.push_back([&, i] {
            if (run.cancelled()) {
                return;
            }
            const RingSlice& r = ring[i];
            const FinalizeResult ground = bakeSliceGround(
                params, r.tx, r.tz, wide, drainages[r.owner], run.cancel);
            if (!run.cancelled()) {
                run.ring[i] = lineSliceOf(params, r.tx, r.tz, ground);
            }
        });
    }
    runAll(run, tasks);
    run.stats.ringSeconds = secondsSince(ringStart);
    return !run.cancelled();
}

// The map's four lines, read on the fine ground (MapLine.hpp): the ring
// and the map's own slices, one slice deep on each side of a line.
bool readMapLines(MapBakeRun& run) {
    const TileBakeParams& params = run.params;
    if (!run.ringTask.valid()) {
        return true;
    }
    const i32 tps = run.tilesPerSide;
    const f32 mapSize = run.mapParams.tileSize;
    const auto waitStart = std::chrono::steady_clock::now();
    if (!run.ringTask.get() || run.cancelled()) {
        run.stats.cancelled = true;
        return false;
    }
    const f64 waited = secondsSince(waitStart);
    const size_t ringCount = run.ring.size();
    vector<LineSlice> slices(ringCount + run.grounds.size());
    for (size_t i = 0; i < ringCount; ++i) {
        slices[i] = run.ring[i];
    }
    vector<std::function<void()>> tasks;
    for (size_t slot = 0; slot < run.grounds.size(); ++slot) {
        tasks.push_back([&, slot] {
            const i32 tx = run.tx0 + static_cast<i32>(slot) % tps;
            const i32 tz = run.tz0 + static_cast<i32>(slot) / tps;
            slices[ringCount + slot] =
                lineSliceOf(params, tx, tz, run.grounds[slot]);
        });
    }
    runAll(run, tasks);
    if (run.cancelled()) {
        run.stats.cancelled = true;
        return false;
    }

    const auto lineStart = std::chrono::steady_clock::now();
    run.lines.assign(4, {});
    tasks.clear();
    for (i32 k = 0; k < 4; ++k) {
        tasks.push_back([&, k] {
            const bool vertical = k < 2;
            const i32 lineIndex = (vertical ? run.mapX : run.mapZ) + (k & 1);
            run.lines[static_cast<size_t>(k)] = computeFineMapLine(
                params, *run.coarse, slices, mapSize, tps, lineIndex,
                vertical ? run.mapZ : run.mapX, vertical, run.cancel);
        });
    }
    runAll(run, tasks);
    if (run.cancelled()) {
        run.stats.cancelled = true;
        return false;
    }
    run.stats.lineSeconds = secondsSince(lineStart);
    size_t gates = 0, lakes = 0, basins = 0;
    u32 missing = 0;
    for (const auto& line : run.lines) {
        gates += line.gates.size();
        lakes += line.lakes.size();
        basins += line.basins.size();
        missing += line.missingSlices;
        for (const auto& lake : line.lakes) {
            LOG_INFO("map bake ({}, {}): line {} = {:.0f} floods "
                     "{:.0f}..{:.0f} at {:.1f} m",
                     run.mapX, run.mapZ, line.vertical ? "x" : "z",
                     line.lineAt, lake.from, lake.to, lake.level);
        }
    }
    if (missing > 0) {
        LOG_ERROR("map bake ({}, {}): {} line slice(s) missing from the ring",
                  run.mapX, run.mapZ, missing);
    }
    LOG_INFO("map bake ({}, {}): ring of {} slice(s) in {:.1f} s ({:.1f} s "
             "of it after the ground pass), four fine lines in {:.1f} s — {} "
             "gate(s), {} lake stretch(es), {} basin(s)",
             run.mapX, run.mapZ, ringCount, run.stats.ringSeconds, waited,
             run.stats.lineSeconds, gates, lakes, basins);
    run.stats.lines = run.lines;
    return true;
}

// TWO-PHASE slice bake (docs/PAYSAGE.md §7.8):
// A. every slice's final GROUND (parallel, held in memory);
// B. ONE map hydrology ON those grounds — water placed on the
//    terrain the player walks is correct by construction;
// C. every slice's water carves + files (parallel).
// Phase A. The slice clock starts here and runs through phase C.
bool bakeSliceGrounds(MapBakeRun& run) {
    const TileBakeParams& params = run.params;
    const TileStage1& mapS1 = run.mapS1;
    const i32 tilesPerSide = run.tilesPerSide;
    const u32 total = run.total;
    run.s2Start = std::chrono::steady_clock::now();
    const MapDrainage drainage =
        computeMapDrainage(params, mapS1, run.mapX, run.mapZ, tilesPerSide);
    vector<FinalizeResult>& grounds = run.grounds;
    grounds = vector<FinalizeResult>(total);
    runShared(
        run, total,
        [&](u32 slot) {
            if (run.cancelled()) {
                return;
            }
            const i32 tx = run.tx0 + static_cast<i32>(slot) % tilesPerSide;
            const i32 tz = run.tz0 + static_cast<i32>(slot) / tilesPerSide;
            grounds[slot] = bakeSliceGround(params, tx, tz, mapS1, drainage,
                                            run.cancel);
        },
        [&](u32 landed) {
            if (run.progress) {
                run.progress(landed, total * 2);
            }
        });
    if (run.cancelled()) {
        run.stats.cancelled = true;
        return false;
    }
    logContinentDrift(run, "after the ground pass (A)", [&](f32 x, f32 z) {
        for (const FinalizeResult& g : grounds) {
            const GridSpec& fs = g.fineSpec;
            const auto cell = fs.cellOf(x, z);
            if (cell.col < 0 || cell.row < 0 ||
                cell.col >= static_cast<i32>(fs.n) ||
                cell.row >= static_cast<i32>(fs.n)) {
                continue;
            }
            return g.height[static_cast<size_t>(cell.row) * fs.n +
                            static_cast<size_t>(cell.col)];
        }
        return std::numeric_limits<f32>::quiet_NaN();
    });
    if (run.probe) {
        run.probe("slice ground", [&](f32 x, f32 z) {
            return sliceGroundAt(grounds, x, z);
        });
    }
    return true;
}

// Phase B: the one map hydrology on the phase-A grounds.
bool extractHydrology(MapBakeRun& run) {
    const auto hydroStart = std::chrono::steady_clock::now();
    vector<const FinalizeResult*> groundPtrs;
    groundPtrs.reserve(run.grounds.size());
    for (const FinalizeResult& g : run.grounds) {
        groundPtrs.push_back(&g);
    }
    run.mapHydro = extractMapHydrology(
        run.params, run.mapS1, run.mapX, run.mapZ, run.tilesPerSide,
        groundPtrs, run.cancel, run.lines, run.ring);
    run.ring = {};
    if (run.cancelled()) {
        run.stats.cancelled = true;
        return false;
    }
    const MapHydrology& mapHydro = run.mapHydro;
    if (!mapHydro.pierceDelta.empty()) {
        f64 sum = 0.0;
        f32 deepest = 0.0f;
        u32 cut1 = 0, cut10 = 0;
        for (const f32 d : mapHydro.pierceDelta) {
            sum += d;
            deepest = glm::min(deepest, d);
            cut1 += d < -1.0f;
            cut10 += d < -10.0f;
        }
        LOG_INFO("map bake ({}, {}): pierce delta — mean {:+.2f} m, "
                 "deepest {:.1f} m, {:.1f} % texels cut > 1 m, {:.1f} % "
                 "> 10 m",
                 run.mapX, run.mapZ,
                 sum / static_cast<f64>(mapHydro.pierceDelta.size()),
                 deepest,
                 100.0 * cut1 / mapHydro.pierceDelta.size(),
                 100.0 * cut10 / mapHydro.pierceDelta.size());
    }
    LOG_INFO("map bake ({}, {}): map hydrology {}x{} in {:.1f} s — {} "
             "lake(s), {} river(s)",
             run.mapX, run.mapZ, mapHydro.window.n, mapHydro.window.n,
             secondsSince(hydroStart), mapHydro.hydro.lakes.size(),
             mapHydro.hydro.rivers.size());
    if (run.probe) {
        // What applyPierceDelta is about to do to every slice.
        const GridSpec& win = mapHydro.window;
        const f32 span = static_cast<f32>(win.n - 1) * win.texelSize;
        run.probe("pierced", [&](f32 x, f32 z) {
            f32 h = sliceGroundAt(run.grounds, x, z);
            if (!mapHydro.pierceDelta.empty() && x >= win.originX &&
                z >= win.originZ && x <= win.originX + span &&
                z <= win.originZ + span) {
                const f32 d = render::terraingen::bilinearWorld(
                    win, mapHydro.pierceDelta, x, z);
                h += d < -0.01f ? d : 0.0f;
            }
            return h;
        });
    }
    return true;
}

// Phase C: every slice's water carves + files, splatting the overview
// lattice as it lands. Closes the slice clock and the written count.
bool carveSlicesAndWrite(MapBakeRun& run) {
    const TileBakeParams& params = run.params;
    const TileStage1& mapS1 = run.mapS1;
    const MapHydrology& mapHydro = run.mapHydro;
    const i32 tilesPerSide = run.tilesPerSide;
    const u32 total = run.total;
    const auto& mapDir = run.mapDir;
    std::atomic<u32> writtenCount { 0 };
    // Overview lattice, filled by the slices as they land: the far
    // ground must be the FINAL carved fine ground, not the pre-carve
    // window — the published water now seats on the fine floor, and a
    // far terrain without the carved canyons buried every ribbon
    // metres under its own décor (measured). Tile rects partition the
    // map, so each worker writes disjoint texels (no lock); the
    // completion queue orders the main thread's read. Texels no slice
    // owns (apron, window ring) keep the window/stage-1 fallback.
    render::terraingen::GridSpec& ovGrid = run.ovGrid;
    ovGrid.originX = mapS1.sim.originX;
    ovGrid.originZ = mapS1.sim.originZ;
    ovGrid.texelSize =
        mapS1.sim.texelSize * static_cast<f32>(kOverviewStep);
    ovGrid.n = (mapS1.sim.n - 1) / kOverviewStep + 1;
    vector<f32>& ovFine = run.ovFine;
    ovFine = vector<f32>(ovGrid.cells(), kOvUnset);
    const auto bakeSlice = [&](u32 slot) {
        const i32 tx = run.tx0 + static_cast<i32>(slot) % tilesPerSide;
        const i32 tz = run.tz0 + static_cast<i32>(slot) / tilesPerSide;
        if (run.cancelled()) {
            return;
        }
        TileBakeResult slice =
            bakeSliceWater(params, tx, tz, mapS1, mapHydro,
                           std::move(run.grounds[slot]), run.cancel);
        if (run.cancelled()) {
            return;
        }
        {
            const f32 tileMinX =
                static_cast<f32>(tx) * params.tileSize;
            const f32 tileMinZ =
                static_cast<f32>(tz) * params.tileSize;
            const auto& region = slice.region;
            for (u32 row = 0; row < ovGrid.n; ++row) {
                const f32 z = ovGrid.z(row);
                if (z < tileMinZ || z >= tileMinZ + params.tileSize) {
                    continue;
                }
                for (u32 col = 0; col < ovGrid.n; ++col) {
                    const f32 x = ovGrid.x(col);
                    if (x < tileMinX ||
                        x >= tileMinX + params.tileSize) {
                        continue;
                    }
                    const i32 ix = glm::clamp(
                        static_cast<i32>(std::lround(
                            (x - region.originX) /
                            region.texelSize)),
                        0, static_cast<i32>(region.width) - 1);
                    const i32 iz = glm::clamp(
                        static_cast<i32>(std::lround(
                            (z - region.originZ) /
                            region.texelSize)),
                        0, static_cast<i32>(region.height) - 1);
                    ovFine[static_cast<size_t>(row) * ovGrid.n +
                           col] =
                        region.heights[static_cast<size_t>(iz) *
                                           region.width +
                                       static_cast<size_t>(ix)];
                }
            }
        }
        char stem[64];
        std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u", tx, tz,
                      kTileBakeVersion);
        const bool ok =
            world::writeTrgFile(mapDir / (str { stem } + ".trg"),
                                slice.region) &&
            writeWaterFile(mapDir / (str { stem } + ".twb"),
                           slice.lakes, slice.rivers);
        if (!ok) {
            LOG_ERROR("map bake: cannot write slice ({}, {})", tx, tz);
            return;
        }
        writtenCount.fetch_add(1);
    };
    runShared(run, total, bakeSlice, [&](u32 landed) {
        if (run.progress) {
            run.progress(total + landed, total * 2);
        }
    });
    const u32 written = writtenCount.load();
    run.stats.sliceSeconds = secondsSince(run.s2Start);
    run.stats.slicesWritten = written;
    if (run.cancelled() || written != total) {
        run.stats.cancelled = run.cancelled();
        LOG_WARN("map bake ({}, {}): incomplete ({}/{} slices) — no "
                 "manifest written",
                 run.mapX, run.mapZ, written, total);
        return false;
    }
    return true;
}

// The overview: the shared surface decimated to 64 m (exact texel
// picks — rim and shaped apron included), the runtime fallback inside
// the map.
bool writeOverview(MapBakeRun& run) {
    const TileStage1& mapS1 = run.mapS1;
    const MapHydrology& mapHydro = run.mapHydro;
    const vector<f32>& ovFine = run.ovFine;
    MapOverview overview;
    overview.grid = run.ovGrid;
    overview.heights.resize(overview.grid.cells());
    for (u32 row = 0; row < overview.grid.n; ++row) {
        for (u32 col = 0; col < overview.grid.n; ++col) {
            const size_t idx =
                static_cast<size_t>(row) * overview.grid.n + col;
            // A slice-owned texel carries the FINAL carved fine
            // ground (splatted in phase C); outside the tiles, the
            // pierced window inside the hydrology window and the
            // stage-1 on the apron.
            if (ovFine[idx] > kOvUnset * 0.5f) {
                overview.heights[idx] = ovFine[idx];
                continue;
            }
            const f32 x = overview.grid.x(col);
            const f32 z = overview.grid.z(row);
            const f32 s1 =
                mapS1.eroded[static_cast<size_t>(row) *
                                 kOverviewStep * mapS1.sim.n +
                             static_cast<size_t>(col) *
                                 kOverviewStep];
            const render::terraingen::GridSpec& win =
                mapHydro.window;
            const f32 winMaxX =
                win.originX +
                static_cast<f32>(win.n - 1) * win.texelSize;
            const f32 winMaxZ =
                win.originZ +
                static_cast<f32>(win.n - 1) * win.texelSize;
            overview.heights[idx] =
                (x >= win.originX && x <= winMaxX &&
                 z >= win.originZ && z <= winMaxZ)
                    ? render::terraingen::bilinearWorld(
                          win, mapHydro.ground, x, z)
                    : s1;
        }
    }
    logContinentDrift(run, "published ground", [&](f32 x, f32 z) {
        const auto cell = overview.grid.cellOf(x, z);
        if (cell.col < 0 || cell.row < 0 ||
            cell.col >= static_cast<i32>(overview.grid.n) ||
            cell.row >= static_cast<i32>(overview.grid.n)) {
            return std::numeric_limits<f32>::quiet_NaN();
        }
        return overview.heights[static_cast<size_t>(cell.row) *
                                    overview.grid.n +
                                static_cast<size_t>(cell.col)];
    });
    std::ofstream file { run.mapDir / "overview.bin",
                         std::ios::binary | std::ios::trunc };
    const auto write = [&](const auto& value) {
        file.write(reinterpret_cast<const char*>(&value),
                   sizeof(value));
    };
    file.write(kOverviewMagic, 4);
    write(overview.grid.originX);
    write(overview.grid.originZ);
    write(overview.grid.texelSize);
    write(overview.grid.n);
    file.write(
        reinterpret_cast<const char*>(overview.heights.data()),
        static_cast<std::streamsize>(overview.heights.size() *
                                     sizeof(f32)));
    if (!file) {
        LOG_ERROR("map bake: cannot write overview in {}",
                  run.mapDir.string());
        return false;
    }
    return true;
}

// The manifest marks the map COMPLETE and carries what the runtime
// needs before any slice is read. Written last: its absence means the
// map must be (re)baked.
bool writeManifest(MapBakeRun& run) {
    const i32 tilesPerSide = run.tilesPerSide;
    if (!writeMapSettlements(run.mapDir, run.mapHydro.villages,
                             run.mapHydro.paths)) {
        LOG_ERROR("map bake: cannot write the settlements in {}",
                  run.mapDir.string());
        return false;
    }
    std::ofstream manifest { run.mapDir / "manifest.txt",
                             std::ios::trunc };
    manifest << "meadows-map " << kMapBakeVersion << "\n"
             << "map " << run.mapX << " " << run.mapZ << "\n"
             << "mapSize " << run.mapParams.tileSize << "\n"
             << "tileSize " << run.params.tileSize << "\n"
             << "tilesPerSide " << tilesPerSide << "\n"
             << "seed " << run.params.worldSeed << "\n"
             << "bakeVersion " << kTileBakeVersion << "\n"
             << "key " << mapBakeKey(run.params, tilesPerSide) << "\n";
    for (i32 dz = 0; dz < tilesPerSide; ++dz) {
        for (i32 dx = 0; dx < tilesPerSide; ++dx) {
            manifest << "slice " << (run.tx0 + dx) << " " << (run.tz0 + dz)
                     << "\n";
        }
    }
    if (!manifest) {
        LOG_ERROR("map bake: cannot write manifest in {}",
                  run.mapDir.string());
        return false;
    }
    LOG_INFO("map bake ({}, {}): {} slice(s) in {:.1f} s (+ {:.1f} s "
             "stage-1, {:.1f} s continent) -> {}",
             run.mapX, run.mapZ, run.stats.slicesWritten,
             run.stats.sliceSeconds, run.stats.stage1Seconds,
             run.stats.continentSeconds, run.mapDir.string());
    return true;
}

} // namespace

bool writeMapSettlements(const std::filesystem::path& mapDir,
                         const vector<render::terraingen::Village>& villages,
                         const vector<render::terraingen::MapPath>& paths) {
    std::ofstream file { mapDir / kMapSettlementsFile, std::ios::trunc };
    file << std::setprecision(9);
    for (const auto& v : villages) {
        file << (v.hamlet ? "hamlet " : "village ") << v.x << " " << v.z << " " << v.theta << " "
             << v.radius << " " << (v.mound ? 1 : 0) << " " << v.levels;
        for (u32 k = 0; k < v.levels; ++k) {
            file << " " << v.level[k];
        }
        file << " " << v.hash << "\n";
    }
    for (const auto& path : paths) {
        file << "path " << path.from << " " << path.to << " " << static_cast<u32>(path.tier)
             << " " << path.length << " " << path.points.size() << " "
             << path.crossings.size() << "\n";
        for (size_t i = 0; i < path.points.size(); ++i) {
            const Vec3& p = path.points[i];
            file << p.x << " " << p.y << " " << p.z << " "
                 << static_cast<u32>(i < path.footing.size() ? path.footing[i]
                                                   : render::terraingen::PathFooting::Bench)
                 << "\n";
        }
        for (const auto& crossing : path.crossings) {
            file << crossing.at.x << " " << crossing.at.y << " "
                 << crossing.at.z << " " << static_cast<u32>(crossing.kind) << "\n";
        }
        // The slope the path was cut in, per point, in thousandths.
        if (path.country.size() == path.points.size()) {
            file << "country " << path.country.size();
            for (const f32 slope : path.country) {
                file << " " << std::lround(slope * 1000.0f);
            }
            file << "\n";
        }
    }
    return static_cast<bool>(file);
}

bool readMapSettlements(const std::filesystem::path& mapDir,
                        vector<render::terraingen::Village>& villages,
                        vector<render::terraingen::MapPath>& paths) {
    std::ifstream file { mapDir / kMapSettlementsFile };
    if (!file) {
        return false;
    }
    str kind;
    while (file >> kind) {
        if (kind == "village" || kind == "hamlet") {
            render::terraingen::Village v;
            v.hamlet = kind == "hamlet";
            int mound = 0;
            file >> v.x >> v.z >> v.theta >> v.radius >> mound >> v.levels;
            v.levels = glm::clamp(
                v.levels, 1u, render::terraingen::Village::kMaxLevels);
            for (u32 k = 0; k < v.levels; ++k) {
                file >> v.level[k];
            }
            file >> v.hash;
            v.mound = mound != 0;
            villages.push_back(v);
        } else if (kind == "path") {
            render::terraingen::MapPath path;
            size_t count = 0, crossings = 0;
            u32 tier = 0;
            file >> path.from >> path.to >> tier >> path.length >> count >>
                crossings;
            // By value (PathTier's order is the format); past the last, a
            // damaged file reads as a chemin.
            path.tier = static_cast<render::terraingen::PathTier>(
                std::min(tier, static_cast<u32>(render::terraingen::PathTier::Chemin)));
            // A path that lands on no settlement repeats `from` as `to`: a
            // sentier then joins a path, a chemin leaves on the map's line.
            using render::terraingen::PathEnd;
            path.end = path.to != path.from ? PathEnd::Settlement
                       : path.tier == render::terraingen::PathTier::Sentier
                           ? PathEnd::Path
                           : PathEnd::MapLine;
            // A count no map holds: a damaged file, not an allocation.
            constexpr size_t kMostPoints = 1u << 20;
            if (!file || count > kMostPoints || crossings > kMostPoints) {
                return false;
            }
            path.points.resize(count);
            path.footing.resize(count);
            // The footing by value (PathFooting's order is the format);
            // past the last, a damaged file reads as a terrace.
            for (size_t i = 0; i < count; ++i) {
                u32 footing = 0;
                Vec3& p = path.points[i];
                file >> p.x >> p.y >> p.z >> footing;
                path.footing[i] = static_cast<render::terraingen::PathFooting>(
                    std::min(footing, static_cast<u32>(render::terraingen::PathFooting::Terrace)));
            }
            path.crossings.resize(crossings);
            for (auto& crossing : path.crossings) {
                u32 how = 0;
                file >> crossing.at.x >> crossing.at.y >> crossing.at.z >> how;
                // By value (CrossingKind's order is the format); past the
                // last, a damaged file reads as a bridge site.
                crossing.kind = how <= static_cast<u32>(
                                           render::terraingen::CrossingKind::FleuveFord)
                                    ? static_cast<render::terraingen::CrossingKind>(how)
                                    : render::terraingen::CrossingKind::Bridge;
            }
            paths.push_back(std::move(path));
        } else if (kind == "country" && !paths.empty()) {
            size_t count = 0;
            file >> count;
            if (count != paths.back().points.size()) {
                return false;
            }
            vector<f32>& country = paths.back().country;
            country.resize(count);
            for (f32& slope : country) {
                i32 thousandths = 0;
                file >> thousandths;
                slope = static_cast<f32>(thousandths) * 0.001f;
            }
        } else {
            return false;
        }
        if (!file) {
            return false;
        }
    }
    return true;
}

MapBakeStats bakeMap(const TileBakeParams& params, i32 mapX, i32 mapZ,
                     const std::filesystem::path& cacheDir,
                     core::JobSystem* jobs, i32 tilesPerSide,
                     const std::function<void(u32, u32)>& progress,
                     const MapBakeProbe& probe) {
    MapBakeRun run { params, mapX, mapZ, cacheDir, jobs, tilesPerSide,
                     progress, probe };
    // The stage order IS the map pipeline's contract: a stage that
    // stops (cancelled or failed) leaves `stats` saying how far it got.
    using Stage = bool (*)(MapBakeRun&);
    constexpr Stage kStages[] = {
        createMapDir,     bakeGlobalStage1,    bakeSliceGrounds,
        readMapLines,     extractHydrology,    carveSlicesAndWrite,
        writeOverview,    writeManifest,
    };
    for (const Stage stage : kStages) {
        if (!stage(run)) {
            break;
        }
    }
    return run.stats;
}

namespace {

void collectSeamCrossings(const std::filesystem::path& mapDir, i32 tx, i32 tz,
                          bool vertical, f32 lineAt, f32 alongMin,
                          f32 alongMax, f32 band,
                          vector<MapSeamCrossing>& out, vector<Vec2>& ribbon) {
    char stem[64];
    std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u.twb", tx, tz,
                  render::terraingen::kTileBakeVersion);
    vector<render::terraingen::Lake> lakes;
    vector<render::terraingen::River> rivers;
    if (!readWaterFile(mapDir / stem, lakes, rivers)) {
        return;
    }
    // A course that comes to the line and turns back within kTouch of
    // where it came crosses nothing.
    constexpr f32 kTouch = 16.0f;
    for (const auto& river : rivers) {
        for (const auto& pt : river.points) {
            if (pt.halfWidth > 0.0f &&
                std::abs((vertical ? pt.x : pt.z) - lineAt) <= band) {
                ribbon.push_back({ pt.x, pt.z });
            }
        }
        const size_t first = out.size();
        bool lastForward = false;
        for (size_t i = 0; i + 1 < river.points.size(); ++i) {
            const auto& a = river.points[i];
            const auto& b = river.points[i + 1];
            // A point that publishes no ribbon crosses nothing.
            if (a.halfWidth <= 0.0f || b.halfWidth <= 0.0f) {
                continue;
            }
            const f32 da = (vertical ? a.x : a.z) - lineAt;
            const f32 db = (vertical ? b.x : b.z) - lineAt;
            if ((da < 0.0f) == (db < 0.0f)) {
                continue;
            }
            const f32 t = da / (da - db);
            const f32 along =
                glm::mix(vertical ? a.z : a.x, vertical ? b.z : b.x, t);
            if (along < alongMin || along >= alongMax) {
                continue;
            }
            const bool forward = da < 0.0f;
            if (out.size() > first && forward != lastForward &&
                std::abs(out.back().along - along) <= kTouch) {
                out.pop_back();
                lastForward = !forward;
                continue;
            }
            lastForward = forward;
            out.push_back({ along, glm::mix(a.surface, b.surface, t),
                            glm::mix(a.halfWidth, b.halfWidth, t),
                            glm::max(a.tier, b.tier) });
        }
    }
}

} // namespace

std::optional<MapSeam> measureMapSeam(
    const render::terraingen::TileBakeParams& params,
    const std::filesystem::path& cacheDir, i32 tilesPerSide, i32 mapX,
    i32 mapZ, i32 pairX, i32 pairZ) {
    if (std::abs(pairX - mapX) + std::abs(pairZ - mapZ) != 1) {
        return std::nullopt;
    }
    const f32 tileSize = params.tileSize;
    const f32 margin = params.overlapMargin;
    const auto dirA = mapCacheDir(cacheDir, mapX, mapZ);
    const auto dirB = mapCacheDir(cacheDir, pairX, pairZ);
    const auto readSlice = [](const std::filesystem::path& dir, i32 tx,
                              i32 tz) {
        char stem[64];
        std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u.trg", tx, tz,
                      render::terraingen::kTileBakeVersion);
        return world::readTrgFile(dir / stem);
    };
    MapSeam seam;
    seam.vertical = pairX != mapX;
    const f32 mapSize = tileSize * static_cast<f32>(tilesPerSide);
    seam.lineAt = static_cast<f32>(seam.vertical ? glm::max(mapX, pairX)
                                                 : glm::max(mapZ, pairZ)) *
                  mapSize;
    // The facing slices: the first map's edge column (or row) against
    // the second's.
    const bool pairAfter = seam.vertical ? pairX > mapX : pairZ > mapZ;
    const i32 edgeA = pairAfter ? tilesPerSide - 1 : 0;
    const i32 edgeB = pairAfter ? 0 : tilesPerSide - 1;
    f64 sum2 = 0.0;
    vector<MapSeamCrossing> crossA, crossB;
    vector<Vec2> ribbonA, ribbonB; // the ribbon points of the band
    for (i32 k = 0; k < tilesPerSide; ++k) {
        const i32 taX = mapX * tilesPerSide + (seam.vertical ? edgeA : k);
        const i32 taZ = mapZ * tilesPerSide + (seam.vertical ? k : edgeA);
        const i32 tbX = pairX * tilesPerSide + (seam.vertical ? edgeB : k);
        const i32 tbZ = pairZ * tilesPerSide + (seam.vertical ? k : edgeB);
        const auto a = readSlice(dirA, taX, taZ);
        const auto b = readSlice(dirB, tbX, tbZ);
        if (!a || !b) {
            return std::nullopt;
        }
        const f32 alongMin =
            static_cast<f32>(seam.vertical ? taZ : taX) * tileSize;
        for (f32 d = -margin + 2.0f; d <= margin - 2.0f; d += 4.0f) {
            for (f32 along = alongMin + 2.0f; along < alongMin + tileSize;
                 along += 4.0f) {
                const f32 x = seam.vertical ? seam.lineAt + d : along;
                const f32 z = seam.vertical ? along : seam.lineAt + d;
                const f32 delta = render::terrain::baseHeight(*a, x, z) -
                                  render::terrain::baseHeight(*b, x, z);
                sum2 += static_cast<f64>(delta) * static_cast<f64>(delta);
                ++seam.groundSamples;
                if (std::abs(delta) > seam.groundWorst) {
                    seam.groundWorst = std::abs(delta);
                    seam.groundWorstX = x;
                    seam.groundWorstZ = z;
                }
            }
        }
        collectSeamCrossings(dirA, taX, taZ, seam.vertical, seam.lineAt,
                             alongMin, alongMin + tileSize, margin, crossA,
                             ribbonA);
        collectSeamCrossings(dirB, tbX, tbZ, seam.vertical, seam.lineAt,
                             alongMin, alongMin + tileSize, margin, crossB,
                             ribbonB);
    }
    seam.groundRms = seam.groundSamples > 0
                         ? static_cast<f32>(std::sqrt(
                               sum2 / static_cast<f64>(seam.groundSamples)))
                         : 0.0f;
    const auto byAlong = [](const MapSeamCrossing& l, const MapSeamCrossing& r) {
        return l.along < r.along;
    };
    std::stable_sort(crossA.begin(), crossA.end(), byAlong);
    std::stable_sort(crossB.begin(), crossB.end(), byAlong);
    // An unpaired crossing is a course CUT at the line when the other
    // map draws no ribbon within reach of it (each map draws its courses
    // up to overlapMargin past the line; a ribbon that only starts or
    // joins a few metres off is the same water).
    const auto cut = [&](const MapSeamCrossing& c, const vector<Vec2>& other) {
        const f32 x = seam.vertical ? seam.lineAt : c.along;
        const f32 z = seam.vertical ? c.along : seam.lineAt;
        for (const Vec2& p : other) {
            if (dmath::hypot(p.x - x, p.y - z) <= kMapSeamCrossingMatch) {
                return false;
            }
        }
        return true;
    };
    vector<u8> taken(crossB.size(), 0);
    f64 levelSum = 0.0;
    for (const MapSeamCrossing& ca : crossA) {
        size_t best = crossB.size();
        f32 bestD = kMapSeamCrossingMatch;
        for (size_t j = 0; j < crossB.size(); ++j) {
            const f32 d = std::abs(crossB[j].along - ca.along);
            if (!taken[j] && d <= bestD) {
                bestD = d;
                best = j;
            }
        }
        if (best == crossB.size()) {
            if (cut(ca, ribbonB)) {
                seam.loneFirst.push_back(ca);
            }
            continue;
        }
        taken[best] = 1;
        const f32 level = std::abs(ca.surface - crossB[best].surface);
        ++seam.paired;
        seam.placeWorst = glm::max(seam.placeWorst, bestD);
        seam.levelWorst = glm::max(seam.levelWorst, level);
        seam.widthWorst =
            glm::max(seam.widthWorst,
                     std::abs(ca.halfWidth - crossB[best].halfWidth));
        levelSum += level;
    }
    for (size_t j = 0; j < crossB.size(); ++j) {
        if (!taken[j] && cut(crossB[j], ribbonA)) {
            seam.loneSecond.push_back(crossB[j]);
        }
    }
    seam.levelMean =
        seam.paired ? static_cast<f32>(levelSum / seam.paired) : 0.0f;
    return seam;
}

} // namespace game
