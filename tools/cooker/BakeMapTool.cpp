#include "BakeMapTool.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "data/forms/LandscapeForms.hpp"
#include "data/plugins/EditSession.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "data/plugins/Resolver.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/core/Log.hpp"
#include "engine/terrain/TerrainBase.hpp"
#include "engine/terrain/generation/Finalize.hpp"
#include "engine/terrain/generation/GridOps.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/MapLine.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "game/AllForms.hpp"
#include "game/TerrainGenTuning.hpp"
#include "game/MapBaker.hpp"
#include "game/TerrainBakeStreamer.hpp"
#include "engine/assets/CookedMesh.hpp"
#include "world/building/BuildingRecords.hpp"
#include "world/terrain/MapRecords.hpp"
#include "world/worldspace/WorldForms.hpp"
#include "world/terrain/TerrainRegions.hpp"

namespace cooker {

namespace {

// Max |baseHeight(A) - baseHeight(B)| over the shared band of two
// adjacent slices (the map-proto metric — the acceptance number).
f32 bandDivergence(const render::TerrainRegion& ra,
                   const render::TerrainRegion& rb, bool axisZ,
                   f32 border, f32 alongMin, f32 alongMax, f32 margin) {
    f32 bandMax = 0.0f;
    for (f32 d = -margin + 2.0f; d <= margin - 2.0f; d += 2.0f) {
        for (f32 s = alongMin + 2.0f; s < alongMax; s += 4.0f) {
            const f32 x = axisZ ? s : border + d;
            const f32 z = axisZ ? border + d : s;
            const f32 ha = render::terrain::baseHeight(ra, x, z);
            const f32 hb = render::terrain::baseHeight(rb, x, z);
            bandMax = glm::max(bandMax, std::abs(ha - hb));
        }
    }
    return bandMax;
}

std::optional<render::TerrainRegion> readSlice(
    const std::filesystem::path& mapDir, i32 tx, i32 tz) {
    char stem[64];
    std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u.trg", tx, tz,
                  render::terraingen::kTileBakeVersion);
    return world::readTrgFile(mapDir / stem);
}

// The seam instrument of two ADJACENT maps (`--pair`): the two bakes
// never share a window, so the shared overlap band (±overlapMargin) is
// where their divergence is measured — heights as RMS + max, water as
// orphan river points (a course on one side with no counterpart within
// `kPairWaterMatch` on the other) and the surface delta of the matched
// ones.
constexpr f32 kPairWaterMatch = 50.0f;

struct PairWater {
    u32 pointsA { 0 };
    u32 pointsB { 0 };
    u32 orphans { 0 };
    f32 orphanWidestHalf { 0.0f };
    f32 surfaceDeltaMax { 0.0f };
};

void collectLinePoints(const std::filesystem::path& mapDir, i32 tx,
                       i32 tz, bool vertical, f32 lineAt, f32 band,
                       vector<render::terraingen::RiverPoint>& out) {
    char stem[64];
    std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u", tx, tz,
                  render::terraingen::kTileBakeVersion);
    vector<render::terraingen::Lake> lakes;
    vector<render::terraingen::River> rivers;
    if (!game::readWaterFile(mapDir / (str { stem } + ".twb"), lakes,
                             rivers)) {
        return;
    }
    for (const auto& river : rivers) {
        for (const auto& pt : river.points) {
            const f32 across = vertical ? pt.x : pt.z;
            if (std::abs(across - lineAt) <= band) {
                out.push_back(pt);
            }
        }
    }
}

// `--pair --dump <along>`: what a map's slice publishes within `reach`
// of one place of the line — its lakes and every course point, the
// ones that publish no ribbon (half-width 0) included.
void dumpLineWater(const std::filesystem::path& mapDir, i32 tx, i32 tz,
                   bool vertical, f32 lineAt, f32 along) {
    constexpr f32 kReach = 220.0f;
    char stem[64];
    std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u", tx, tz,
                  render::terraingen::kTileBakeVersion);
    vector<render::terraingen::Lake> lakes;
    vector<render::terraingen::River> rivers;
    if (!game::readWaterFile(mapDir / (str { stem } + ".twb"), lakes,
                             rivers)) {
        return;
    }
    const str map = mapDir.filename().string();
    for (const auto& lake : lakes) {
        const f32 lo = vertical ? lake.minZ : lake.minX;
        const f32 hi = vertical ? lake.maxZ : lake.maxX;
        const f32 clo = vertical ? lake.minX : lake.minZ;
        const f32 chi = vertical ? lake.maxX : lake.maxZ;
        if (hi > along - kReach && lo < along + kReach &&
            chi > lineAt - kReach && clo < lineAt + kReach) {
            LOG_INFO("bake-map: dump {} slice ({}, {}) lake at {:.2f} m, {} "
                     "cell(s), dug {}, x {:.0f}..{:.0f}, z {:.0f}..{:.0f}",
                     map, tx, tz, lake.level, lake.cells,
                     static_cast<i32>(lake.dug), lake.minX, lake.maxX,
                     lake.minZ, lake.maxZ);
        }
    }
    u32 index = 0;
    for (const auto& river : rivers) {
        ++index;
        for (size_t i = 0; i < river.points.size(); ++i) {
            const auto& pt = river.points[i];
            if (std::abs((vertical ? pt.z : pt.x) - along) < kReach &&
                std::abs((vertical ? pt.x : pt.z) - lineAt) < kReach) {
                LOG_INFO("bake-map: dump {} slice ({}, {}) course {} point "
                         "{}/{}: ({:.1f}, {:.1f}) level {:.2f} m, half {:.1f} "
                         "m, tier {}",
                         map, tx, tz, index, i, river.points.size(), pt.x,
                         pt.z, pt.surface, pt.halfWidth, pt.tier);
            }
        }
    }
}

PairWater pairWater(const vector<render::terraingen::RiverPoint>& a,
                    const vector<render::terraingen::RiverPoint>& b) {
    PairWater out;
    out.pointsA = static_cast<u32>(a.size());
    out.pointsB = static_cast<u32>(b.size());
    const auto match = [&](const auto& from, const auto& to) {
        for (const auto& p : from) {
            f32 best = 1.0e30f;
            f32 surface = 0.0f;
            for (const auto& q : to) {
                const f32 d = std::hypot(p.x - q.x, p.z - q.z);
                if (d < best) {
                    best = d;
                    surface = q.surface;
                }
            }
            if (best > kPairWaterMatch) {
                ++out.orphans;
                out.orphanWidestHalf =
                    glm::max(out.orphanWidestHalf, p.halfWidth);
            } else {
                const f32 delta = std::abs(p.surface - surface);
                out.surfaceDeltaMax = glm::max(out.surfaceDeltaMax, delta);
            }
        }
    };
    match(a, b);
    match(b, a);
    return out;
}

// The command line: <gameDir> <mapX> <mapZ> [tilesPerSide] then the
// optional flags — "--" disables the border transitions (calibration
// bakes), "--export-plugin <name>" also emits the map as an ordinary
// §5 plugin, "--pair <x> <z>" measures the seam with an adjacent map.
struct BakeMapArgs {
    std::filesystem::path gameDir;
    i32 mapX { 0 };
    i32 mapZ { 0 };
    i32 tilesPerSide { game::kMapTilesPerSide };
    bool borders { true };
    const char* exportName { nullptr };
    bool pair { false };
    i32 pairX { 0 };
    i32 pairZ { 0 };
    bool continent { true }; // stage 0 bis A/B: off = lone erosion
    bool keep { false };     // a valid cached map is read, not rebaked
    bool stages { false };   // with --pair: the seam after each stage
    f32 band { 0.0f };       // --stages over +-band m instead of the overlap
    bool dump { false };     // with --pair: the water near one place of the line
    f32 dumpAlong { 0.0f };
    bool gates { false };    // with --pair: the line's own hydrology
    bool lineLocks { true }; // TileBakeParams::lineLocks (--no-line-locks)
    bool ring { false };      // with --pair: a neighbour slice's ground
                              //   computed outside its own map
};

// What the steps share once the game's params are resolved: the slice
// lattice of the map and where its cache lives.
struct BakeMapContext {
    BakeMapArgs args;
    data::FormTypeRegistry formTypes;
    data::FormDatabase forms; // the resolved game data
    render::terraingen::TileBakeParams params;
    std::filesystem::path cacheDir;
    std::filesystem::path mapDir;
    i32 tx0 { 0 };
    i32 tz0 { 0 };
};

bool parseArgs(char** argv, int argc, BakeMapArgs& args) {
    args.gameDir = argv[2];
    args.mapX = std::atoi(argv[3]);
    args.mapZ = std::atoi(argv[4]);
    const bool tilesGiven = argc >= 6 && argv[5][0] != '-';
    args.tilesPerSide =
        tilesGiven ? std::atoi(argv[5]) : game::kMapTilesPerSide;
    if (args.tilesPerSide < 2 || args.tilesPerSide > 8) {
        LOG_ERROR("bake-map: tilesPerSide must be 2-8");
        return false;
    }
    for (int i = 5; i < argc; ++i) {
        if (std::strcmp(argv[i], "--") == 0) {
            args.borders = false;
        } else if (std::strcmp(argv[i], "--export-plugin") == 0 &&
                   i + 1 < argc) {
            args.exportName = argv[++i];
        } else if (std::strcmp(argv[i], "--no-continent") == 0) {
            args.continent = false;
        } else if (std::strcmp(argv[i], "--keep") == 0) {
            args.keep = true;
        } else if (std::strcmp(argv[i], "--line-locks") == 0) {
            args.lineLocks = true;
        } else if (std::strcmp(argv[i], "--no-line-locks") == 0) {
            args.lineLocks = false;
        } else if (std::strcmp(argv[i], "--ring") == 0) {
            args.ring = true;
        } else if (std::strcmp(argv[i], "--gates") == 0) {
            args.gates = true;
        } else if (std::strcmp(argv[i], "--stages") == 0) {
            args.stages = true;
        } else if (std::strcmp(argv[i], "--band") == 0 && i + 1 < argc) {
            args.band = static_cast<f32>(std::atof(argv[++i]));
        } else if (std::strcmp(argv[i], "--dump") == 0 && i + 1 < argc) {
            args.dump = true;
            args.dumpAlong = static_cast<f32>(std::atof(argv[++i]));
        } else if (std::strcmp(argv[i], "--pair") == 0 && i + 2 < argc) {
            args.pair = true;
            args.pairX = std::atoi(argv[++i]);
            args.pairZ = std::atoi(argv[++i]);
        }
    }
    if (args.pair &&
        std::abs(args.pairX - args.mapX) + std::abs(args.pairZ - args.mapZ) !=
            1) {
        LOG_ERROR("bake-map: --pair needs an ADJACENT map");
        return false;
    }
    return true;
}

// Game bake params (the pre-bake resolution path: the SAME plugin-
// resolved tuning the game bakes with).
bool loadGameParams(BakeMapContext& ctx) {
    const BakeMapArgs& args = ctx.args;
    const auto dataDir = args.gameDir / "data";
    data::FormTypeRegistry& formTypes = ctx.formTypes;
    game::registerAllFormTypes(formTypes);
    data::PluginConfig pluginConfig;
    if (const auto loaded =
            data::loadPluginConfigFile(dataDir / "plugins.toml")) {
        pluginConfig = *loaded;
    } else {
        pluginConfig = data::defaultConfigFromDirectory(dataDir / "base");
        for (auto& entry : pluginConfig.entries) {
            entry.file = "base/" + entry.file;
        }
    }
    data::PluginStack stack =
        data::loadPluginStack(dataDir, pluginConfig, formTypes);
    if (stack.plugins.empty()) {
        LOG_ERROR("bake-map: no plugins under {} — wrong gameDir?",
                  dataDir.string());
        return false;
    }
    data::FormDatabase& forms = ctx.forms;
    data::resolve(data::pointersOf(stack), formTypes, forms);
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);

    render::terraingen::TileBakeParams& params = ctx.params;
    params = game::makeTerrainBakeParams(
        tuning, data::resolveTerrainGenTuning(forms), &forms);
    params.mapGrid.valid = args.borders; // MapBaker fills the spec
    params.lineLocks = args.lineLocks;
    params.continent.enabled = params.continent.enabled && args.continent;

    ctx.cacheDir = args.gameDir / "terrain-cache" /
                   std::to_string(tuning.terrainSeed);
    ctx.mapDir = game::mapCacheDir(ctx.cacheDir, args.mapX, args.mapZ);
    ctx.tx0 = args.mapX * args.tilesPerSide;
    ctx.tz0 = args.mapZ * args.tilesPerSide;
    render::terraingen::setMasterNetworkCacheDir(ctx.cacheDir);
    LOG_INFO("bake-map: seed {} | map ({}, {}) = {}x{} slices "
             "({:.0f} m)",
             params.worldSeed, args.mapX, args.mapZ, args.tilesPerSide,
             args.tilesPerSide,
             params.tileSize * static_cast<f32>(args.tilesPerSide));
    return true;
}

bool bakeMainMap(const BakeMapContext& ctx, core::JobSystem& jobs) {
    const BakeMapArgs& args = ctx.args;
    if (args.keep &&
        game::mapBakedAndValid(ctx.cacheDir, args.mapX, args.mapZ,
                               args.tilesPerSide, &ctx.params)) {
        LOG_INFO("bake-map: map ({}, {}) kept from its cache", args.mapX,
                 args.mapZ);
        return true;
    }
    const game::MapBakeStats stats = game::bakeMap(
        ctx.params, args.mapX, args.mapZ, ctx.cacheDir, &jobs,
        args.tilesPerSide, [](u32 landed, u32 total) {
            LOG_INFO("bake-map: [{}/{}] slice landed", landed, total);
        });
    if (stats.slicesWritten != static_cast<u32>(args.tilesPerSide) *
                                   static_cast<u32>(args.tilesPerSide)) {
        LOG_ERROR("bake-map: incomplete bake");
        return false;
    }
    return true;
}

// Interior-border acceptance sweep, read back from the WRITTEN slices
// (two resident at a time — memory-bounded). `worst` is the band max
// over every interior line.
bool reportInteriorBorders(const BakeMapContext& ctx, f32& worst) {
    const i32 tilesPerSide = ctx.args.tilesPerSide;
    const auto& mapDir = ctx.mapDir;
    const f32 tileSize = ctx.params.tileSize;
    const f32 margin = ctx.params.overlapMargin;
    const i32 tx0 = ctx.tx0;
    const i32 tz0 = ctx.tz0;
    worst = 0.0f;
    for (i32 dz = 0; dz < tilesPerSide; ++dz) {
        for (i32 dx = 0; dx < tilesPerSide; ++dx) {
            const i32 tx = tx0 + dx;
            const i32 tz = tz0 + dz;
            const auto a = readSlice(mapDir, tx, tz);
            if (!a) {
                LOG_ERROR("bake-map: cannot re-read slice ({}, {})",
                          tx, tz);
                return false;
            }
            if (dx + 1 < tilesPerSide) {
                if (const auto b = readSlice(mapDir, tx + 1, tz)) {
                    const f32 alongMin =
                        static_cast<f32>(tz) * tileSize;
                    const f32 band = bandDivergence(
                        *a, *b, false,
                        static_cast<f32>(tx + 1) * tileSize, alongMin,
                        alongMin + tileSize, margin);
                    if (band > 2.0f) {
                        LOG_INFO("bake-map: border x={:.0f} z=[{:.0f}.."
                                 "{:.0f}] — band max {:.3f} m",
                                 static_cast<f32>(tx + 1) * tileSize,
                                 alongMin, alongMin + tileSize, band);
                    }
                    worst = glm::max(worst, band);
                }
            }
            if (dz + 1 < tilesPerSide) {
                if (const auto b = readSlice(mapDir, tx, tz + 1)) {
                    const f32 alongMin =
                        static_cast<f32>(tx) * tileSize;
                    const f32 band = bandDivergence(
                        *a, *b, true,
                        static_cast<f32>(tz + 1) * tileSize, alongMin,
                        alongMin + tileSize, margin);
                    if (band > 2.0f) {
                        LOG_INFO("bake-map: border z={:.0f} x=[{:.0f}.."
                                 "{:.0f}] — band max {:.3f} m",
                                 static_cast<f32>(tz + 1) * tileSize,
                                 alongMin, alongMin + tileSize, band);
                    }
                    worst = glm::max(worst, band);
                }
            }
        }
    }
    // With the shared surface AND the shared map hydrology, the only
    // per-slice pass left is the fine erosion (support-bounded, max
    // depth 3.5 m) plus the ±1.1 m relief damp — the gate is their
    // stack (docs/PAYSAGE.md §1.1; windowed tiles measured 200-441 m).
    LOG_INFO("bake-map: worst interior band divergence {:.3f} m "
             "(acceptance <= 5 m — fine-erosion residual)",
             worst);
    return true;
}

// Mirror calibration report: mean/max (baked - shaped analytic) per
// 100 m analytic band — the data that refits the macroHeightAnalytic
// compression (its constants were fitted to the WINDOWED bake; a
// drifted mirror pops the ground when slices land and draws a long
// straight step at the streaming frontier).
void reportMirrorCalibration(const BakeMapContext& ctx) {
    const i32 tilesPerSide = ctx.args.tilesPerSide;
    const auto& mapDir = ctx.mapDir;
    const render::terraingen::TileBakeParams& params = ctx.params;
    const f32 tileSize = params.tileSize;
    const i32 tx0 = ctx.tx0;
    const i32 tz0 = ctx.tz0;
    const render::terraingen::ProceduralControls controls {
        [&] {
            render::terraingen::ProceduralControlParams cp =
                params.controls;
            cp.seed = params.worldSeed;
            return cp;
        }()
    };
    render::terraingen::MapGridSpec gridSpec = params.mapGrid;
    if (gridSpec.valid) {
        gridSpec.seed = params.worldSeed;
        gridSpec.mapSize =
            tileSize * static_cast<f32>(tilesPerSide);
        gridSpec.seaLevel = params.macro.seaLevel;
    }
    const auto overview = game::loadMapOverview(mapDir);
    const auto fallbackAt = [&](f32 x, f32 z, f32 analytic) {
        if (!overview) {
            return analytic;
        }
        const auto& g = overview->grid;
        const f32 u = (x - g.originX) / g.texelSize;
        const f32 v = (z - g.originZ) / g.texelSize;
        if (u < 0.0f || v < 0.0f ||
            u > static_cast<f32>(g.n - 1) ||
            v > static_cast<f32>(g.n - 1)) {
            return analytic;
        }
        const u32 c0 = glm::min(static_cast<u32>(u), g.n - 2);
        const u32 r0 = glm::min(static_cast<u32>(v), g.n - 2);
        const f32 tu = u - static_cast<f32>(c0);
        const f32 tv = v - static_cast<f32>(r0);
        const auto at = [&](u32 c, u32 r) {
            return overview
                ->heights[static_cast<size_t>(r) * g.n + c];
        };
        return glm::mix(
            glm::mix(at(c0, r0), at(c0 + 1, r0), tu),
            glm::mix(at(c0, r0 + 1), at(c0 + 1, r0 + 1), tu), tv);
    };
    // The continent ground under the map (when baked): the SECOND
    // mirror — how far the fine ground drifts from the band every
    // map of the continent shares (the seam budget of a map line).
    std::optional<render::terraingen::ContinentGround> continent;
    if (params.continent.enabled) {
        const f32 mapSize = tileSize * static_cast<f32>(tilesPerSide);
        const f32 cx = (static_cast<f32>(ctx.args.mapX) + 0.5f) * mapSize;
        const f32 cz = (static_cast<f32>(ctx.args.mapZ) + 0.5f) * mapSize;
        continent = render::terraingen::loadContinentGround(
            ctx.cacheDir, params, mapSize,
            render::terraingen::continentSuperIndex(params.network, cx),
            render::terraingen::continentSuperIndex(params.network, cz));
    }
    const auto continentAt = [&](f32 x, f32 z, f32 analytic) {
        f32 h = analytic;
        if (continent) {
            continent->heightAt(x, z, h);
        }
        return h;
    };
    const auto bands = [&](const char* label, const auto& groundAt) {
    LOG_INFO("bake-map: mirror report vs {}", label);
    constexpr u32 kBands = 12;
    f64 sum[kBands] = {};
    f32 worstBand[kBands] = {};
    u32 n[kBands] = {};
    for (i32 dz = 0; dz < tilesPerSide; ++dz) {
        for (i32 dx = 0; dx < tilesPerSide; ++dx) {
            const auto slice =
                readSlice(mapDir, tx0 + dx, tz0 + dz);
            if (!slice) {
                continue;
            }
            for (f32 z = slice->originZ + 128.0f;
                 z < slice->originZ + slice->spanZ() - 128.0f;
                 z += 96.0f) {
                for (f32 x = slice->originX + 128.0f;
                     x < slice->originX + slice->spanX() - 128.0f;
                     x += 96.0f) {
                    const f32 fallback = groundAt(
                        x, z,
                        render::terraingen::applyMapGridShape(
                            controls, params.macro, gridSpec, x, z,
                            render::terraingen::
                                macroHeightAnalytic(
                                    controls, params.macro, x,
                                    z)));
                    const f32 rel =
                        fallback - params.macro.seaLevel;
                    if (rel < 0.0f) {
                        continue; // the sea agrees by decree
                    }
                    const u32 band = glm::min(
                        kBands - 1,
                        static_cast<u32>(rel / 100.0f));
                    const f32 delta =
                        render::terrain::baseHeight(*slice, x,
                                                    z) -
                        fallback;
                    sum[band] += delta;
                    worstBand[band] = glm::max(
                        worstBand[band], std::abs(delta));
                    ++n[band];
                }
            }
        }
    }
    for (u32 b = 0; b < kBands; ++b) {
        if (n[b] == 0) {
            continue;
        }
        LOG_INFO("bake-map: mirror band {:>4}-{:<4} m — mean "
                 "delta {:+7.1f} m, max |delta| {:6.1f} m ({} "
                 "samples)",
                 b * 100, (b + 1) * 100,
                 sum[b] / static_cast<f64>(n[b]), worstBand[b],
                 n[b]);
    }
    };
    bands(overview ? "the 64 m overview" : "the shaped analytic",
          fallbackAt);
    if (continent) {
        bands("the continent ground", continentAt);
    }
}

// --pair: the SEAM instrument of two adjacent maps. Two independent
// bakes meet on their shared overlap band: heights compared as RMS +
// max there, river points matched across the line (orphans = a course
// one bake has and the other does not).
bool reportPairSeam(const BakeMapContext& ctx, core::JobSystem& jobs) {
    const BakeMapArgs& args = ctx.args;
    const i32 mapX = args.mapX;
    const i32 mapZ = args.mapZ;
    const i32 pairX = args.pairX;
    const i32 pairZ = args.pairZ;
    const i32 tilesPerSide = args.tilesPerSide;
    const auto& mapDir = ctx.mapDir;
    const auto& cacheDir = ctx.cacheDir;
    const render::terraingen::TileBakeParams& params = ctx.params;
    const f32 tileSize = params.tileSize;
    const f32 margin = params.overlapMargin;
    const i32 tx0 = ctx.tx0;
    const i32 tz0 = ctx.tz0;
    if (!game::mapBakedAndValid(cacheDir, pairX, pairZ, tilesPerSide,
                                &params)) {
        const game::MapBakeStats statsB = game::bakeMap(
            params, pairX, pairZ, cacheDir, &jobs, tilesPerSide);
        if (statsB.slicesWritten !=
            static_cast<u32>(tilesPerSide) *
                static_cast<u32>(tilesPerSide)) {
            LOG_ERROR("bake-map: incomplete pair bake");
            return false;
        }
    }
    const auto mapDirB = game::mapCacheDir(cacheDir, pairX, pairZ);
    const bool vertical = pairX != mapX;
    const f32 mapSize = tileSize * static_cast<f32>(tilesPerSide);
    const i32 lineIndex =
        vertical ? glm::max(mapX, pairX) : glm::max(mapZ, pairZ);
    const f32 lineAt = static_cast<f32>(lineIndex) * mapSize;
    f64 sum2 = 0.0;
    u64 nSamples = 0;
    f32 worstPair = 0.0f;
    vector<render::terraingen::RiverPoint> ptsA;
    vector<render::terraingen::RiverPoint> ptsB;
    for (i32 k = 0; k < tilesPerSide; ++k) {
        i32 taX, taZ, tbX, tbZ;
        if (vertical) {
            taX = (pairX > mapX ? tx0 + tilesPerSide - 1 : tx0);
            tbX = (pairX > mapX ? pairX * tilesPerSide
                                : pairX * tilesPerSide +
                                      tilesPerSide - 1);
            taZ = tz0 + k;
            tbZ = taZ;
        } else {
            taZ = (pairZ > mapZ ? tz0 + tilesPerSide - 1 : tz0);
            tbZ = (pairZ > mapZ ? pairZ * tilesPerSide
                                : pairZ * tilesPerSide +
                                      tilesPerSide - 1);
            taX = tx0 + k;
            tbX = taX;
        }
        const auto a = readSlice(mapDir, taX, taZ);
        const auto b = readSlice(mapDirB, tbX, tbZ);
        if (!a || !b) {
            LOG_ERROR("bake-map: pair cannot re-read facing slices "
                      "({}, {}) / ({}, {})",
                      taX, taZ, tbX, tbZ);
            return false;
        }
        const f32 alongMin =
            (vertical ? static_cast<f32>(taZ)
                      : static_cast<f32>(taX)) *
            tileSize;
        for (f32 d = -margin + 2.0f; d <= margin - 2.0f; d += 4.0f) {
            for (f32 s = alongMin + 2.0f; s < alongMin + tileSize;
                 s += 4.0f) {
                const f32 x = vertical ? lineAt + d : s;
                const f32 z = vertical ? s : lineAt + d;
                const f32 delta =
                    render::terrain::baseHeight(*a, x, z) -
                    render::terrain::baseHeight(*b, x, z);
                sum2 += static_cast<f64>(delta) *
                        static_cast<f64>(delta);
                ++nSamples;
                worstPair = glm::max(worstPair, std::abs(delta));
            }
        }
        collectLinePoints(mapDir, taX, taZ, vertical, lineAt, margin,
                          ptsA);
        collectLinePoints(mapDirB, tbX, tbZ, vertical, lineAt,
                          margin, ptsB);
        if (args.dump) {
            dumpLineWater(mapDir, taX, taZ, vertical, lineAt, args.dumpAlong);
            dumpLineWater(mapDirB, tbX, tbZ, vertical, lineAt,
                          args.dumpAlong);
        }
    }
    const PairWater water = pairWater(ptsA, ptsB);
    const render::terraingen::ProceduralControls styleControls { [&] {
        render::terraingen::ProceduralControlParams cp =
            params.controls;
        cp.seed = params.worldSeed;
        return cp;
    }() };
    render::terraingen::MapGridSpec styleSpec = params.mapGrid;
    styleSpec.seed = params.worldSeed;
    styleSpec.mapSize = mapSize;
    styleSpec.seaLevel = params.macro.seaLevel;
    const auto style = render::terraingen::mapBorderStyleResolved(
        styleControls, params.macro, styleSpec, lineIndex,
        vertical ? mapZ : mapX, vertical);
    const char* styleName =
        style == render::terraingen::MapEdgeStyle::Sea ? "Sea"
        : style == render::terraingen::MapEdgeStyle::Ridges
            ? "Ridges"
            : "Open";
    const f32 rms =
        nSamples > 0
            ? static_cast<f32>(std::sqrt(
                  sum2 / static_cast<f64>(nSamples)))
            : 0.0f;
    LOG_INFO("bake-map: pair ({}, {})/({}, {}) line {} [{}] — "
             "heights RMS {:.2f} m, max {:.2f} m ({} samples) | "
             "water: {}+{} line points, {} orphans (widest half "
             "{:.1f} m), matched surface delta max {:.2f} m",
             mapX, mapZ, pairX, pairZ,
             vertical ? "vertical" : "horizontal", styleName, rms,
             worstPair, nSamples, water.pointsA, water.pointsB,
             water.orphans, water.orphanWidestHalf,
             water.surfaceDeltaMax);
    if (const auto seam = game::measureMapSeam(
            params, cacheDir, tilesPerSide, mapX, mapZ, pairX, pairZ)) {
        const auto lone = [](const char* who,
                             const vector<game::MapSeamCrossing>& list) {
            for (const game::MapSeamCrossing& c : list) {
                LOG_INFO("bake-map: crossing at {:6.0f} on the {} map only — "
                         "tier {}, half {:.1f} m, level {:.1f} m",
                         c.along, who, c.tier, c.halfWidth, c.surface);
            }
        };
        LOG_INFO("bake-map: pair ({}, {})/({}, {}) ground of the band — RMS "
                 "{:.2f} m, worst {:.2f} m at ({:.0f}, {:.0f})",
                 mapX, mapZ, pairX, pairZ, seam->groundRms, seam->groundWorst,
                 seam->groundWorstX, seam->groundWorstZ);
        lone("first", seam->loneFirst);
        lone("second", seam->loneSecond);
        LOG_INFO("bake-map: pair ({}, {})/({}, {}) crossings of the line — {} "
                 "on both maps (place {:.1f} m apart at worst, level {:.2f} m "
                 "on average, {:.2f} at worst, half-width {:.1f} m at worst), "
                 "{} on one map only",
                 mapX, mapZ, pairX, pairZ, seam->paired, seam->placeWorst,
                 seam->levelMean, seam->levelWorst, seam->widthWorst,
                 seam->loneFirst.size() + seam->loneSecond.size());
    }
    return true;
}

// `--pair X Z --stages`: where two adjacent maps part. Both maps are
// baked with a probe that samples the ground on the shared band after
// every stage of the pipeline; the table gives, stage by stage, how far
// the two grounds are from each other — over the whole overlap band
// (±overlapMargin) and on the line itself, where the player sees the
// step. The last row reads the published slices back.
bool reportSeamStages(const BakeMapContext& ctx, core::JobSystem& jobs) {
    const BakeMapArgs& args = ctx.args;
    const render::terraingen::TileBakeParams& params = ctx.params;
    const i32 tilesPerSide = args.tilesPerSide;
    const bool vertical = args.pairX != args.mapX;
    const f32 mapSize = params.tileSize * static_cast<f32>(tilesPerSide);
    const f32 lineAt =
        static_cast<f32>(vertical ? glm::max(args.mapX, args.pairX)
                                  : glm::max(args.mapZ, args.pairZ)) *
        mapSize;
    const f32 alongMin =
        static_cast<f32>(vertical ? args.mapZ : args.mapX) * mapSize;
    // `--band`: how far from the line the two maps still share a ground
    // (a wide band is sampled coarser and reported by distance).
    const bool wide = args.band > params.overlapMargin;
    const f32 margin = wide ? args.band : params.overlapMargin;
    const f32 step = wide ? 16.0f : 4.0f;
    struct Sample {
        f32 x, z, d;
    };
    vector<Sample> samples;
    for (f32 d = -margin + 0.5f * step; d <= margin - 0.5f * step;
         d += step) {
        for (f32 s = alongMin + 0.5f * step; s < alongMin + mapSize;
             s += step) {
            samples.push_back({ vertical ? lineAt + d : s,
                                vertical ? s : lineAt + d, d });
        }
    }
    struct Stage {
        str name;
        vector<f32> a, b;
    };
    vector<Stage> stages;
    const auto tapInto = [&](bool second) {
        return [&, second](const char* name,
                           const std::function<f32(f32, f32)>& at) {
            auto it = std::find_if(
                stages.begin(), stages.end(),
                [&](const Stage& s) { return s.name == name; });
            if (it == stages.end()) {
                stages.push_back({ name, {}, {} });
                it = stages.end() - 1;
            }
            vector<f32>& out = second ? it->b : it->a;
            out.resize(samples.size());
            for (size_t i = 0; i < samples.size(); ++i) {
                out[i] = at(samples[i].x, samples[i].z);
            }
        };
    };
    const auto bake = [&](i32 mx, i32 mz, bool second) {
        const game::MapBakeStats stats = game::bakeMap(
            params, mx, mz, ctx.cacheDir, &jobs, tilesPerSide, {},
            tapInto(second));
        return stats.slicesWritten == static_cast<u32>(tilesPerSide) *
                                          static_cast<u32>(tilesPerSide);
    };
    if (!bake(args.mapX, args.mapZ, false) ||
        !bake(args.pairX, args.pairZ, true)) {
        LOG_ERROR("bake-map: incomplete bake under --stages");
        return false;
    }
    // The published ground, read back from the slices facing the line.
    const auto published = [&](i32 mx, i32 mz, bool second) {
        const auto dir = game::mapCacheDir(ctx.cacheDir, mx, mz);
        const bool high = vertical ? mx > (second ? args.mapX : args.pairX)
                                   : mz > (second ? args.mapZ : args.pairZ);
        vector<render::TerrainRegion> regions;
        for (i32 k = 0; k < tilesPerSide; ++k) {
            const i32 edge = high ? 0 : tilesPerSide - 1;
            const i32 tx = mx * tilesPerSide + (vertical ? edge : k);
            const i32 tz = mz * tilesPerSide + (vertical ? k : edge);
            if (auto region = readSlice(dir, tx, tz)) {
                regions.push_back(std::move(*region));
            }
        }
        tapInto(second)("published", [&](f32 x, f32 z) {
            const f32 along = vertical ? z : x;
            const size_t k = static_cast<size_t>(glm::clamp(
                static_cast<i32>((along - alongMin) / params.tileSize), 0,
                tilesPerSide - 1));
            return k < regions.size()
                       ? render::terrain::baseHeight(regions[k], x, z)
                       : std::numeric_limits<f32>::quiet_NaN();
        });
    };
    published(args.mapX, args.mapZ, false);
    published(args.pairX, args.pairZ, true);

    // The lakes each map publishes, and how many sit by its lines (the
    // line lock keeps a basin it would have drained across a line).
    for (u32 m = 0; m < 2; ++m) {
        const i32 mx = m == 0 ? args.mapX : args.pairX;
        const i32 mz = m == 0 ? args.mapZ : args.pairZ;
        const f32 minX = static_cast<f32>(mx) * mapSize;
        const f32 minZ = static_cast<f32>(mz) * mapSize;
        u32 total = 0, near = 0, nearDug = 0;
        f64 area = 0.0, nearArea = 0.0;
        for (i32 dz = 0; dz < tilesPerSide; ++dz) {
            for (i32 dx = 0; dx < tilesPerSide; ++dx) {
                char stem[64];
                std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u.twb",
                              mx * tilesPerSide + dx, mz * tilesPerSide + dz,
                              render::terraingen::kTileBakeVersion);
                vector<render::terraingen::Lake> lakes;
                vector<render::terraingen::River> rivers;
                game::readWaterFile(
                    game::mapCacheDir(ctx.cacheDir, mx, mz) / stem, lakes,
                    rivers);
                for (const auto& lake : lakes) {
                    const f64 a = static_cast<f64>(lake.cells) *
                                  lake.maskTexel * lake.maskTexel;
                    const f32 toLine = glm::min(
                        glm::min(lake.minX - minX, minX + mapSize - lake.maxX),
                        glm::min(lake.minZ - minZ, minZ + mapSize - lake.maxZ));
                    ++total;
                    area += a;
                    if (toLine < 256.0f) {
                        ++near;
                        nearDug += lake.dug;
                        nearArea += a;
                        if (a > 3.0e4) {
                            LOG_INFO("bake-map: seam lake by a line, map "
                                     "({}, {}): {:.1f} ha at level {:.1f} m, "
                                     "x {:.0f}..{:.0f} z {:.0f}..{:.0f}, "
                                     "{:.0f} m from the line",
                                     mx, mz, a / 1.0e4, lake.level, lake.minX,
                                     lake.maxX, lake.minZ, lake.maxZ, toLine);
                        }
                    }
                }
            }
        }
        LOG_INFO("bake-map: seam lakes, {} map ({}, {}): {} lake(s), "
                 "{:.1f} ha; within 256 m of a line {} ({} dug ponds), "
                 "{:.1f} ha",
                 m == 0 ? "first" : "second", mx, mz, total, area / 1.0e4,
                 near, nearDug, nearArea / 1.0e4);
    }
    LOG_INFO("bake-map: seam ({}, {})/({}, {}) stage by stage — band = "
             "+-{:.0f} m around the line, line = +-2 m",
             args.mapX, args.mapZ, args.pairX, args.pairZ, margin);
    for (const Stage& stage : stages) {
        f64 sum2 = 0.0, lineSum2 = 0.0;
        f32 worst = 0.0f, lineWorst = 0.0f;
        u64 n = 0, lineN = 0, over1 = 0, over5 = 0;
        for (size_t i = 0;
             i < samples.size() && i < stage.a.size() && i < stage.b.size();
             ++i) {
            const f32 delta = stage.a[i] - stage.b[i];
            if (std::isnan(delta)) {
                continue;
            }
            const f32 mag = std::abs(delta);
            sum2 += static_cast<f64>(delta) * delta;
            worst = glm::max(worst, mag);
            ++n;
            if (std::abs(samples[i].d) <= 2.0f) {
                lineSum2 += static_cast<f64>(delta) * delta;
                lineWorst = glm::max(lineWorst, mag);
                ++lineN;
                over1 += mag > 1.0f;
                over5 += mag > 5.0f;
            }
        }
        LOG_INFO("bake-map: seam stage {:<13} band RMS {:6.2f} m max "
                 "{:6.2f} | line RMS {:6.2f} m max {:6.2f}, {:4.1f} % of "
                 "the line over 1 m, {:4.1f} % over 5 m ({} samples)",
                 stage.name, n ? std::sqrt(sum2 / static_cast<f64>(n)) : 0.0,
                 worst,
                 lineN ? std::sqrt(lineSum2 / static_cast<f64>(lineN)) : 0.0,
                 lineWorst, lineN ? 100.0 * over1 / lineN : 0.0,
                 lineN ? 100.0 * over5 / lineN : 0.0, n);
        if (!wide) {
            continue;
        }
        // By distance from the line: where the shared ground ends.
        for (f32 lo = 0.0f; lo < margin; lo = lo < 64.0f ? 64.0f : lo * 2.0f) {
            const f32 hi = lo < 64.0f ? 64.0f : lo * 2.0f;
            f64 ring2 = 0.0;
            f32 ringWorst = 0.0f;
            u64 ringN = 0, ringOver = 0, ringMissing = 0;
            for (size_t i = 0; i < samples.size() && i < stage.a.size() &&
                               i < stage.b.size();
                 ++i) {
                const f32 dist = std::abs(samples[i].d);
                if (dist < lo || dist >= hi) {
                    continue;
                }
                const f32 delta = stage.a[i] - stage.b[i];
                if (std::isnan(delta)) {
                    ++ringMissing;
                    continue;
                }
                ring2 += static_cast<f64>(delta) * delta;
                ringWorst = glm::max(ringWorst, std::abs(delta));
                ringOver += std::abs(delta) > 0.1f;
                ++ringN;
            }
            LOG_INFO("bake-map: seam stage {:<13} {:5.0f}..{:5.0f} m from "
                     "the line: RMS {:6.2f} m max {:6.2f}, {:5.1f} % over "
                     "0.1 m ({} samples, {} without a ground on one side)",
                     stage.name, lo, hi,
                     ringN ? std::sqrt(ring2 / static_cast<f64>(ringN)) : 0.0,
                     ringWorst, ringN ? 100.0 * ringOver / ringN : 0.0, ringN,
                     ringMissing);
        }
    }
    if (wide) {
        return true; // the stretches below are read on the overlap band
    }

    // What parts on the line: the stretches where the published grounds
    // differ by more than 1 m, each named by the water either map
    // publishes beside it (a course point within 80 m of the stretch).
    const auto stageNamed = [&](const char* name) -> const Stage* {
        for (const Stage& stage : stages) {
            if (stage.name == name) {
                return &stage;
            }
        }
        return nullptr;
    };
    const Stage* pub = stageNamed("published");
    const Stage* pierced = stageNamed("pierced");
    if (!pub) {
        return true;
    }
    vector<render::terraingen::RiverPoint> ptsA, ptsB;
    for (i32 k = 0; k < tilesPerSide; ++k) {
        const auto facing = [&](i32 mx, i32 mz, i32 ox, i32 oz,
                                vector<render::terraingen::RiverPoint>& out) {
            const bool high = vertical ? mx > ox : mz > oz;
            const i32 edge = high ? 0 : tilesPerSide - 1;
            collectLinePoints(game::mapCacheDir(ctx.cacheDir, mx, mz),
                              mx * tilesPerSide + (vertical ? edge : k),
                              mz * tilesPerSide + (vertical ? k : edge),
                              vertical, lineAt, 160.0f, out);
        };
        facing(args.mapX, args.mapZ, args.pairX, args.pairZ, ptsA);
        facing(args.pairX, args.pairZ, args.mapX, args.mapZ, ptsB);
    }
    const size_t perRow = samples.size() /
                          static_cast<size_t>(2.0f * (margin - 2.0f) / 4.0f + 1.5f);
    size_t rowNear = 0; // the first of the two sample rows beside the line
    while ((rowNear + 1) * perRow < samples.size() &&
           samples[(rowNear + 1) * perRow].d < 0.0f) {
        ++rowNear;
    }
    const auto lineDelta = [&](const Stage& stage, size_t si) {
        f32 worst = 0.0f;
        for (size_t row = rowNear; row <= rowNear + 1; ++row) {
            const size_t i = row * perRow + si;
            if (i < stage.a.size() && i < stage.b.size()) {
                const f32 d = std::abs(stage.a[i] - stage.b[i]);
                worst = std::isnan(d) ? worst : glm::max(worst, d);
            }
        }
        return worst;
    };
    struct Stretch {
        f32 from, to, worst, worstPierced;
    };
    vector<Stretch> stretches;
    for (size_t si = 0; si < perRow; ++si) {
        const f32 d = lineDelta(*pub, si);
        if (d <= 1.0f) {
            continue;
        }
        const f32 along = alongMin + 2.0f + 4.0f * static_cast<f32>(si);
        const f32 dp = pierced ? lineDelta(*pierced, si) : 0.0f;
        if (!stretches.empty() && along - stretches.back().to <= 16.0f) {
            stretches.back().to = along;
            stretches.back().worst = glm::max(stretches.back().worst, d);
            stretches.back().worstPierced =
                glm::max(stretches.back().worstPierced, dp);
        } else {
            stretches.push_back({ along, along, d, dp });
        }
    }
    const auto courseBy = [&](const vector<render::terraingen::RiverPoint>& pts,
                              const Stretch& st) {
        const render::terraingen::RiverPoint* best = nullptr;
        for (const auto& pt : pts) {
            const f32 along = vertical ? pt.z : pt.x;
            const f32 across = std::abs((vertical ? pt.x : pt.z) - lineAt);
            if (along >= st.from - 80.0f && along <= st.to + 80.0f &&
                across <= 80.0f && (!best || pt.area > best->area)) {
                best = &pt;
            }
        }
        return best;
    };
    struct Kind {
        const char* name;
        u32 count { 0 };
        f32 length { 0.0f };
        f32 worst { 0.0f };
    };
    Kind kinds[4] = { { "a course on both sides" },
                      { "a course on the first map only" },
                      { "a course on the second map only" },
                      { "no course" } };
    std::sort(stretches.begin(), stretches.end(),
              [](const Stretch& l, const Stretch& r) {
                  return l.worst > r.worst;
              });
    u32 shown = 0;
    for (const Stretch& st : stretches) {
        const auto* a = courseBy(ptsA, st);
        const auto* b = courseBy(ptsB, st);
        Kind& kind = kinds[a && b ? 0 : a ? 1 : b ? 2 : 3];
        const f32 len = st.to - st.from + 4.0f;
        ++kind.count;
        kind.length += len;
        kind.worst = glm::max(kind.worst, st.worst);
        if (shown++ < 14) {
            char ca[96] = "none", cb[96] = "none";
            if (a) {
                std::snprintf(ca, sizeof(ca),
                              "tier %u, %.2f km2, half %.1f m, surface %.1f",
                              a->tier, a->area / 1.0e6f, a->halfWidth,
                              a->surface);
            }
            if (b) {
                std::snprintf(cb, sizeof(cb),
                              "tier %u, %.2f km2, half %.1f m, surface %.1f",
                              b->tier, b->area / 1.0e6f, b->halfWidth,
                              b->surface);
            }
            LOG_INFO("bake-map: seam stretch at {:.0f}..{:.0f} ({:.0f} m) "
                     "max {:.1f} m (pierced {:.1f}) | first: {} | second: {}",
                     st.from, st.to, len, st.worst, st.worstPierced, ca, cb);
        }
    }
    for (const Kind& kind : kinds) {
        LOG_INFO("bake-map: seam stretches with {:<32} {:3} stretch(es), "
                 "{:5.0f} m of the line, worst {:.1f} m",
                 kind.name, kind.count, kind.length, kind.worst);
    }
    return true;
}

// `--pair X Z --gates`: the LINE between the two maps
// (terraingen::computeMapLine — its gates and its lakes, read on the
// continent ground) against what each map publishes at the line today.
// Both maps are baked with a probe that reads their fine ground ON the
// line before any water: the seat of a gate (the lowest line ground
// near the crossing) must come out the same from both.
constexpr f32 kGateSeatReach = 48.0f;
constexpr f32 kGateSeatDepth = 0.3f; // the water over its seat

bool reportLineGates(const BakeMapContext& ctx, core::JobSystem& jobs) {
    using render::terraingen::LineGate;
    using render::terraingen::LineLake;
    using render::terraingen::MapLine;
    const BakeMapArgs& args = ctx.args;
    const render::terraingen::TileBakeParams& params = ctx.params;
    const i32 tilesPerSide = args.tilesPerSide;
    const bool vertical = args.pairX != args.mapX;
    const f32 mapSize = params.tileSize * static_cast<f32>(tilesPerSide);
    const i32 lineIndex = vertical ? glm::max(args.mapX, args.pairX)
                                   : glm::max(args.mapZ, args.pairZ);
    const i32 cellCross = vertical ? args.mapZ : args.mapX;
    const f32 lineAt = static_cast<f32>(lineIndex) * mapSize;
    const f32 alongMin = static_cast<f32>(cellCross) * mapSize;

    // The fine slice ground ON the line (before any water), every 2 m.
    constexpr f32 kFineStep = 2.0f;
    const u32 nFine = static_cast<u32>(mapSize / kFineStep);
    vector<f32> fine[2];
    // Each map's whole fine ground at the routing texel: what a line
    // read on the fine ground of both maps would see.
    render::terraingen::GridSpec rectSpec[2];
    vector<f32> rectGround[2];
    // Under --line-locks: the four lines each bake read.
    vector<MapLine> bakedLines[2];
    const auto bake = [&](i32 mx, i32 mz, vector<f32>& fineOut) {
        const u32 slot = &fineOut == &fine[0] ? 0u : 1u;
        const game::MapBakeStats stats = game::bakeMap(
            params, mx, mz, ctx.cacheDir, &jobs, tilesPerSide, {},
            [&](const char* stage, const std::function<f32(f32, f32)>& at) {
                if (std::strcmp(stage, "slice ground") != 0) {
                    return;
                }
                fineOut.resize(nFine);
                for (u32 i = 0; i < nFine; ++i) {
                    const f32 along =
                        alongMin + kFineStep * static_cast<f32>(i);
                    fineOut[i] =
                        vertical ? at(lineAt, along) : at(along, lineAt);
                }
                render::terraingen::GridSpec& rs = rectSpec[slot];
                rs.texelSize = params.hydroTexelResolved();
                rs.n = static_cast<u32>(mapSize / rs.texelSize) + 1;
                rs.originX = static_cast<f32>(mx) * mapSize;
                rs.originZ = static_cast<f32>(mz) * mapSize;
                rectGround[slot].resize(rs.cells());
                for (u32 row = 0; row < rs.n; ++row) {
                    for (u32 col = 0; col < rs.n; ++col) {
                        rectGround[slot][static_cast<size_t>(row) * rs.n +
                                         col] = at(rs.x(col), rs.z(row));
                    }
                }
            });
        bakedLines[slot] = stats.lines;
        if (params.lineLocks) {
            LOG_INFO("bake-map: gates — map ({}, {}): ring {:.1f} s, lines "
                     "{:.1f} s, slices {:.1f} s, stage-1 {:.1f} s",
                     mx, mz, stats.ringSeconds, stats.lineSeconds,
                     stats.sliceSeconds, stats.stage1Seconds);
        }
        return stats.slicesWritten == static_cast<u32>(tilesPerSide) *
                                          static_cast<u32>(tilesPerSide);
    };
    if (!bake(args.mapX, args.mapZ, fine[0]) ||
        !bake(args.pairX, args.pairZ, fine[1])) {
        LOG_ERROR("bake-map: incomplete bake under --gates");
        return false;
    }
    if (bakedLines[0].size() == 4 && bakedLines[1].size() == 4) {
        // The shared line as each of the two bakes read it (west, east,
        // north, south): the rule of the lines says the same line.
        const bool mainLow = vertical ? args.mapX < args.pairX
                                      : args.mapZ < args.pairZ;
        const size_t base = vertical ? 0 : 2;
        const MapLine& mine = bakedLines[0][base + (mainLow ? 1 : 0)];
        const MapLine& theirs = bakedLines[1][base + (mainLow ? 0 : 1)];
        str what;
        const bool same = render::terraingen::sameMapLine(mine, theirs, what);
        f32 worstLevel = 0.0f, worstPlace = 0.0f;
        for (size_t i = 0;
             i < glm::min(mine.gates.size(), theirs.gates.size()); ++i) {
            worstLevel = glm::max(worstLevel,
                                  std::abs(mine.gates[i].surface -
                                           theirs.gates[i].surface));
            worstPlace = glm::max(worstPlace, std::abs(mine.gates[i].along -
                                                       theirs.gates[i].along));
        }
        LOG_INFO("bake-map: gates — the shared line as the two bakes read "
                 "it: {} ({} / {} gate(s), {} / {} lake stretch(es), {} / {} "
                 "basin(s), gates apart {:.3f} m in place, {:.3f} m in "
                 "level{}{})",
                 same ? "IDENTICAL" : "DIFFERENT", mine.gates.size(),
                 theirs.gates.size(), mine.lakes.size(), theirs.lakes.size(),
                 mine.basins.size(), theirs.basins.size(), worstPlace,
                 worstLevel, same ? "" : " — first difference: ", what);
        for (const auto& basin : mine.basins) {
            LOG_INFO("bake-map: gates — line basin at {:.1f} m, {:.1f} ha",
                     basin.level,
                     static_cast<f32>(basin.cells) * basin.maskTexel *
                         basin.maskTexel / 10000.0f);
        }
    }

    const f32 cx = (static_cast<f32>(args.mapX) + 0.5f) * mapSize;
    const f32 cz = (static_cast<f32>(args.mapZ) + 0.5f) * mapSize;
    const auto continent = render::terraingen::loadContinentGround(
        ctx.cacheDir, params, mapSize,
        render::terraingen::continentSuperIndex(params.network, cx),
        render::terraingen::continentSuperIndex(params.network, cz));
    if (!continent) {
        LOG_ERROR("bake-map: gates — no continent ground in the cache");
        return false;
    }
    const auto timedLine = [&](f32 texel, f64& seconds) {
        const auto t0 = std::chrono::steady_clock::now();
        MapLine out = render::terraingen::computeMapLine(
            params, *continent, mapSize, lineIndex, cellCross, vertical,
            texel);
        seconds = std::chrono::duration<f64>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
        return out;
    };
    f64 secFine = 0.0, secCoarse = 0.0;
    const MapLine line = timedLine(0.0f, secFine);
    const vector<LineGate>& gates = line.gates;
    LOG_INFO("bake-map: gates — line {} {} segment {}: {} gate(s), {} lake "
             "stretch(es), {} node(s) off the continent, {:.1f} s at the "
             "maps' routing texel",
             vertical ? "x" : "z", lineIndex, cellCross, gates.size(),
             line.lakes.size(), line.offContinent, secFine);
    {
        // The same line at the continent's own texel: cheaper — the same?
        const MapLine coarse =
            timedLine(continent->grid.texelSize, secCoarse);
        u32 matched = 0, tierChanged = 0;
        f64 sumPlace = 0.0, sumLevel = 0.0;
        f32 worstPlace = 0.0f, worstLevel = 0.0f;
        vector<u8> taken(gates.size(), 0);
        std::string lone;
        for (const LineGate& g : coarse.gates) {
            size_t best = gates.size();
            f32 bestD = 60.0f;
            for (size_t i = 0; i < gates.size(); ++i) {
                const f32 d = std::abs(gates[i].along - g.along);
                if (!taken[i] && d < bestD) {
                    bestD = d;
                    best = i;
                }
            }
            char buf[128];
            if (best < gates.size()) {
                taken[best] = 1;
                ++matched;
                const f32 dl = std::abs(gates[best].surface - g.surface);
                sumPlace += bestD;
                sumLevel += dl;
                worstPlace = glm::max(worstPlace, bestD);
                worstLevel = glm::max(worstLevel, dl);
                tierChanged += gates[best].tier != g.tier;
            } else {
                std::snprintf(buf, sizeof(buf),
                              " | NEW at %.0f: tier %u, %.2f km2", g.along,
                              g.tier, g.area / 1.0e6f);
                lone += buf;
            }
        }
        for (size_t i = 0; i < gates.size(); ++i) {
            if (!taken[i]) {
                char buf[128];
                std::snprintf(buf, sizeof(buf),
                              " | GONE at %.0f: tier %u, %.2f km2",
                              gates[i].along, gates[i].tier,
                              gates[i].area / 1.0e6f);
                lone += buf;
            }
        }
        LOG_INFO("bake-map: gates — at the continent's {:.0f} m texel "
                 "({:.1f} s): {} gate(s), {} matched within 60 m (place "
                 "{:.1f} m apart on average, worst {:.1f}; level {:.2f} m, "
                 "worst {:.2f}; {} tier change(s)), {} lake stretch(es){}",
                 continent->grid.texelSize, secCoarse, coarse.gates.size(),
                 matched, matched ? sumPlace / matched : 0.0, worstPlace,
                 matched ? sumLevel / matched : 0.0, worstLevel, tierChanged,
                 coarse.lakes.size(), lone);
        for (const LineLake& lake : coarse.lakes) {
            LOG_INFO("bake-map: gates — lake stretch at that texel: "
                     "{:.0f}..{:.0f} at {:.1f} m",
                     lake.from, lake.to, lake.level);
        }
    }

    // What each map publishes beside the line today.
    vector<render::terraingen::RiverPoint> pts[2];
    vector<render::terraingen::Lake> lakes[2];
    f32 inside[2] = { lineAt, lineAt };
    for (u32 m = 0; m < 2; ++m) {
        const i32 mx = m == 0 ? args.mapX : args.pairX;
        const i32 mz = m == 0 ? args.mapZ : args.pairZ;
        const i32 ox = m == 0 ? args.pairX : args.mapX;
        const i32 oz = m == 0 ? args.pairZ : args.mapZ;
        const bool high = vertical ? mx > ox : mz > oz;
        inside[m] = lineAt + (high ? 4.0f : -4.0f);
        const auto dir = game::mapCacheDir(ctx.cacheDir, mx, mz);
        for (i32 k = 0; k < tilesPerSide; ++k) {
            const i32 edge = high ? 0 : tilesPerSide - 1;
            const i32 tx = mx * tilesPerSide + (vertical ? edge : k);
            const i32 tz = mz * tilesPerSide + (vertical ? k : edge);
            collectLinePoints(dir, tx, tz, vertical, lineAt, 48.0f, pts[m]);
            char stem[64];
            std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u.twb", tx, tz,
                          render::terraingen::kTileBakeVersion);
            // readWaterFile replaces its outputs: one slice at a time.
            vector<render::terraingen::Lake> sliceLakes;
            vector<render::terraingen::River> rivers;
            game::readWaterFile(dir / stem, sliceLakes, rivers);
            lakes[m].insert(lakes[m].end(), sliceLakes.begin(),
                            sliceLakes.end());
        }
    }
    // Each basin the bakes held, against what each map publishes under
    // it: the lake of that level, and the published ground under its
    // footprint inside the map's rect (a sheet wants its bed below it).
    if (bakedLines[0].size() == 4) {
        const bool mainLow = vertical ? args.mapX < args.pairX
                                      : args.mapZ < args.pairZ;
        const MapLine& held =
            bakedLines[0][(vertical ? 0 : 2) + (mainLow ? 1 : 0)];
        for (const render::terraingen::Lake& basin : held.basins) {
            for (u32 m = 0; m < 2; ++m) {
                const i32 mx = m == 0 ? args.mapX : args.pairX;
                const i32 mz = m == 0 ? args.mapZ : args.pairZ;
                const f32 rectX = static_cast<f32>(mx) * mapSize;
                const f32 rectZ = static_cast<f32>(mz) * mapSize;
                const bool high = m == 0 ? !mainLow : mainLow;
                const auto dir = game::mapCacheDir(ctx.cacheDir, mx, mz);
                vector<render::TerrainRegion> regions;
                for (i32 k = 0; k < tilesPerSide; ++k) {
                    const i32 edge = high ? 0 : tilesPerSide - 1;
                    if (auto region = readSlice(
                            dir, mx * tilesPerSide + (vertical ? edge : k),
                            mz * tilesPerSide + (vertical ? k : edge))) {
                        regions.push_back(std::move(*region));
                    }
                }
                const render::terraingen::Lake* published = nullptr;
                for (const auto& l : lakes[m]) {
                    if (!l.dug && std::abs(l.level - basin.level) < 0.01f &&
                        l.minX <= basin.maxX && basin.minX <= l.maxX &&
                        l.minZ <= basin.maxZ && basin.minZ <= l.maxZ) {
                        published = &l;
                    }
                }
                u32 cells = 0, wet = 0, dry = 0, uncovered = 0;
                f32 deepest = 0.0f, highest = 0.0f;
                for (u32 mr = 0; mr < basin.maskHeight; ++mr) {
                    for (u32 mc = 0; mc < basin.maskWidth; ++mc) {
                        if (!basin.mask[static_cast<size_t>(mr) *
                                            basin.maskWidth +
                                        mc]) {
                            continue;
                        }
                        const f32 x =
                            basin.minX + static_cast<f32>(mc) * basin.maskTexel;
                        const f32 z =
                            basin.minZ + static_cast<f32>(mr) * basin.maskTexel;
                        if (x < rectX || x >= rectX + mapSize || z < rectZ ||
                            z >= rectZ + mapSize) {
                            continue;
                        }
                        const render::TerrainRegion* under = nullptr;
                        for (const auto& region : regions) {
                            const i32 tx = static_cast<i32>(
                                std::floor(x / params.tileSize));
                            const i32 tz = static_cast<i32>(
                                std::floor(z / params.tileSize));
                            const f32 cx = region.originX +
                                           0.5f * static_cast<f32>(
                                                      region.width - 1) *
                                               region.texelSize;
                            const f32 cz = region.originZ +
                                           0.5f * static_cast<f32>(
                                                      region.height - 1) *
                                               region.texelSize;
                            if (static_cast<i32>(
                                    std::floor(cx / params.tileSize)) == tx &&
                                static_cast<i32>(
                                    std::floor(cz / params.tileSize)) == tz) {
                                under = &region;
                            }
                        }
                        if (!under) {
                            continue;
                        }
                        ++cells;
                        const f32 ground =
                            render::terrain::baseHeight(*under, x, z);
                        if (ground <= basin.level) {
                            ++wet;
                            deepest = glm::max(deepest, basin.level - ground);
                        } else if (ground > basin.level + 0.3f) {
                            ++dry;
                            highest = glm::max(highest, ground - basin.level);
                        }
                        uncovered += !(published && published->covers(x, z));
                    }
                }
                const f32 ha = basin.maskTexel * basin.maskTexel / 10000.0f;
                LOG_INFO("bake-map: held lake {:.1f} m in map ({}, {}): {} — "
                         "{:.1f} ha of its footprint in the rect, {:.1f} ha "
                         "under water (deepest {:.1f} m), {:.1f} ha of ground "
                         "over the level + 0.3 m (highest +{:.1f} m), {:.1f} "
                         "ha the published lake does not cover",
                         basin.level, mx, mz,
                         published ? "published at that level"
                                   : "NOT published",
                         static_cast<f32>(cells) * ha,
                         static_cast<f32>(wet) * ha, deepest,
                         static_cast<f32>(dry) * ha, highest,
                         static_cast<f32>(uncovered) * ha);
            }
        }
    }
    {
        // The line read on the fine ground of the two maps (the
        // continent past their rects), one slice deep past each end.
        const auto groundAt = [&](f32 x, f32 z) {
            for (u32 m = 0; m < 2; ++m) {
                const render::terraingen::GridSpec& rs = rectSpec[m];
                const f32 span = static_cast<f32>(rs.n - 1) * rs.texelSize;
                if (x >= rs.originX && z >= rs.originZ &&
                    x <= rs.originX + span && z <= rs.originZ + span) {
                    const f32 h = render::terraingen::bilinearWorld(
                        rs, rectGround[m], x, z);
                    if (!std::isnan(h)) {
                        return h;
                    }
                }
            }
            f32 h = 0.0f;
            return continent->heightAt(x, z, h)
                       ? h
                       : params.macro.seaLevel - 50.0f;
        };
        const auto t0 = std::chrono::steady_clock::now();
        const MapLine onFine = render::terraingen::computeMapLineOn(
            params, groundAt, mapSize, lineIndex, cellCross, vertical,
            params.hydroTexelResolved(), params.tileSize);
        LOG_INFO("bake-map: fine line — read on the fine ground of both "
                 "maps in {:.1f} s: {} gate(s), {} lake stretch(es), {} "
                 "basin(s) in the band (the continent line: {} gate(s), {} "
                 "stretch(es), {} basin(s))",
                 std::chrono::duration<f64>(
                     std::chrono::steady_clock::now() - t0)
                     .count(),
                 onFine.gates.size(), onFine.lakes.size(),
                 onFine.basins.size(), line.gates.size(), line.lakes.size(),
                 line.basins.size());
        for (const LineLake& lake : onFine.lakes) {
            LOG_INFO("bake-map: fine line — lake stretch {:.0f}..{:.0f} at "
                     "{:.1f} m",
                     lake.from, lake.to, lake.level);
        }
        const auto against = [&](const char* name,
                                 const render::terraingen::Lake& basin) {
            std::string own;
            for (u32 m = 0; m < 2; ++m) {
                for (const render::terraingen::Lake& l : lakes[m]) {
                    if (l.dug || l.mask.empty()) {
                        continue;
                    }
                    u32 shared = 0;
                    for (u32 mr = 0; mr < l.maskHeight; ++mr) {
                        for (u32 mc = 0; mc < l.maskWidth; ++mc) {
                            shared +=
                                l.mask[static_cast<size_t>(mr) * l.maskWidth +
                                       mc] &&
                                basin.covers(
                                    l.minX +
                                        static_cast<f32>(mc) * l.maskTexel,
                                    l.minZ +
                                        static_cast<f32>(mr) * l.maskTexel);
                        }
                    }
                    if (shared > 0) {
                        char buf[96];
                        std::snprintf(
                            buf, sizeof(buf), " | map %u: %.1f m, %.1f ha "
                                              "shared",
                            m + 1, l.level,
                            static_cast<f32>(shared) * l.maskTexel *
                                l.maskTexel / 10000.0f);
                        own += buf;
                    }
                }
            }
            LOG_INFO("bake-map: {} basin at {:.1f} m, {:.1f} ha, x "
                     "{:.0f}..{:.0f}, z {:.0f}..{:.0f}{}",
                     name, basin.level,
                     static_cast<f32>(basin.cells) * basin.maskTexel *
                         basin.maskTexel / 10000.0f,
                     basin.minX, basin.maxX, basin.minZ, basin.maxZ,
                     own.empty() ? " | no map lake there" : own);
        };
        for (const auto& basin : onFine.basins) {
            against("fine line", basin);
        }
        for (const auto& basin : line.basins) {
            against("continent line", basin);
        }
        // The fine line's gates against the continent line's.
        u32 matched = 0;
        f64 sumPlace = 0.0, sumLevel = 0.0;
        f32 worstLevel = 0.0f;
        for (const LineGate& g : onFine.gates) {
            f32 bestD = 60.0f;
            const LineGate* best = nullptr;
            for (const LineGate& c : gates) {
                const f32 d = std::abs(c.along - g.along);
                if (d < bestD) {
                    bestD = d;
                    best = &c;
                }
            }
            if (best) {
                ++matched;
                sumPlace += bestD;
                sumLevel += std::abs(best->surface - g.surface);
                worstLevel = glm::max(worstLevel,
                                      std::abs(best->surface - g.surface));
            }
        }
        LOG_INFO("bake-map: fine line — {} of its {} gate(s) within 60 m of "
                 "a continent-line gate (place {:.1f} m, level {:.2f} m "
                 "apart on average, worst {:.2f})",
                 matched, onFine.gates.size(),
                 matched ? sumPlace / matched : 0.0,
                 matched ? sumLevel / matched : 0.0, worstLevel);
    }
    const auto published = [&](u32 m, f32 along) {
        const render::terraingen::RiverPoint* best = nullptr;
        f32 bestD = 120.0f;
        for (const auto& pt : pts[m]) {
            const f32 d = std::hypot((vertical ? pt.z : pt.x) - along,
                                     (vertical ? pt.x : pt.z) - lineAt);
            if (pt.halfWidth > 0.0f && d < bestD) {
                bestD = d;
                best = &pt;
            }
        }
        return best;
    };
    const auto fineSeat = [&](u32 m, f32 along) {
        f32 floor = 1.0e30f;
        for (f32 o = -kGateSeatReach; o <= kGateSeatReach; o += kFineStep) {
            const i32 i = glm::clamp(
                static_cast<i32>(
                    std::lround((along + o - alongMin) / kFineStep)),
                0, static_cast<i32>(nFine) - 1);
            floor = glm::min(floor, fine[m][static_cast<size_t>(i)]);
        }
        return floor + kGateSeatDepth;
    };
    struct Tally {
        const char* name;
        u32 n { 0 };
        f64 sum { 0.0 };
        f32 worst { 0.0f };
        void add(f32 v) {
            ++n;
            sum += std::abs(v);
            worst = glm::max(worst, std::abs(v));
        }
    };
    Tally seatAB { "seat on the fine ground, first map against second" };
    Tally mapsAB { "published level, first map against second" };
    Tally seatPub { "seat against the published level" };
    u32 both = 0, one = 0, none = 0;
    for (const LineGate& gate : gates) {
        const f32 seat[2] = { fineSeat(0, gate.along),
                              fineSeat(1, gate.along) };
        const auto* a = published(0, gate.along);
        const auto* b = published(1, gate.along);
        (a && b ? both : (a || b) ? one : none) += 1;
        seatAB.add(seat[0] - seat[1]);
        if (a && b) {
            mapsAB.add(a->surface - b->surface);
        }
        if (a) {
            seatPub.add(seat[0] - a->surface);
        }
        if (b) {
            seatPub.add(seat[1] - b->surface);
        }
        LOG_INFO("bake-map: gate at {:6.0f}: tier {} {:6.2f} km2 half "
                 "{:5.1f} | line surface {:7.1f} | seat {:7.1f} / {:7.1f} "
                 "| published {:7.1f} half {:4.1f} / {:7.1f} half {:4.1f}",
                 gate.along, gate.tier, gate.area / 1.0e6f, gate.halfWidth,
                 gate.surface, seat[0], seat[1], a ? a->surface : 0.0f,
                 a ? a->halfWidth : 0.0f, b ? b->surface : 0.0f,
                 b ? b->halfWidth : 0.0f);
    }
    LOG_INFO("bake-map: gates — a published course within 120 m on both "
             "maps {}, on one {}, on neither {}",
             both, one, none);
    for (const Tally& t : { seatAB, mapsAB, seatPub }) {
        LOG_INFO("bake-map: gates — {:<52} mean {:5.2f} m, worst {:6.2f} m "
                 "({} values)",
                 t.name, t.n ? t.sum / t.n : 0.0, t.worst, t.n);
    }
    // The other way round: published crossings no gate answers.
    for (u32 m = 0; m < 2; ++m) {
        u32 lone = 0;
        f32 widest = 0.0f, last = -1.0e9f;
        for (const auto& pt : pts[m]) {
            const f32 along = vertical ? pt.z : pt.x;
            if (std::abs((vertical ? pt.x : pt.z) - lineAt) > 8.0f) {
                continue;
            }
            bool answered = false;
            for (const LineGate& gate : gates) {
                answered = answered || std::abs(gate.along - along) <= 120.0f;
            }
            if (!answered && std::abs(along - last) > 120.0f) {
                ++lone;
                last = along;
                widest = glm::max(widest, pt.halfWidth);
            }
        }
        LOG_INFO("bake-map: gates — {} map: {} published crossing(s) with "
                 "no gate within 120 m (widest half {:.1f} m)",
                 m == 0 ? "first" : "second", lone, widest);
    }

    // Lakes on the line: the line's own, and what each map publishes
    // just inside its side.
    const auto listLakes = [&](const char* who, const vector<LineLake>& list) {
        f32 total = 0.0f;
        std::string text;
        for (const LineLake& lake : list) {
            total += lake.to - lake.from + 8.0f;
            char buf[96];
            std::snprintf(buf, sizeof(buf), " | %.0f..%.0f at %.1f m",
                          lake.from, lake.to, lake.level);
            if (text.size() < 900) {
                text += buf;
            }
        }
        LOG_INFO("bake-map: lakes on the line, {:<11} {} stretch(es), "
                 "{:.0f} m of the line{}",
                 who, list.size(), total, text);
    };
    listLakes("line:", line.lakes);
    for (u32 m = 0; m < 2; ++m) {
        vector<LineLake> list;
        for (f32 a = alongMin; a < alongMin + mapSize; a += 8.0f) {
            for (const auto& lake : lakes[m]) {
                if (!lake.covers(vertical ? inside[m] : a,
                                 vertical ? a : inside[m])) {
                    continue;
                }
                if (!list.empty() && a - list.back().to <= 8.5f &&
                    std::abs(list.back().level - lake.level) < 0.05f) {
                    list.back().to = a;
                } else {
                    list.push_back({ a, a, lake.level });
                }
                break;
            }
        }
        listLakes(m == 0 ? "first map:" : "second map:", list);
    }

    // Villages and paths: how near the line each map brings them.
    for (u32 m = 0; m < 2; ++m) {
        vector<render::terraingen::Village> villages;
        vector<render::terraingen::MapPath> paths;
        game::readMapSettlements(
            game::mapCacheDir(ctx.cacheDir, m == 0 ? args.mapX : args.pairX,
                              m == 0 ? args.mapZ : args.pairZ),
            villages, paths);
        f32 nearVillage = 1.0e9f, nearPath = 1.0e9f;
        for (const auto& v : villages) {
            nearVillage = glm::min(
                nearVillage,
                std::abs((vertical ? v.x : v.z) - lineAt) - v.radius);
        }
        for (const auto& path : paths) {
            for (const Vec3& pt : path.points) {
                nearPath = glm::min(
                    nearPath, std::abs((vertical ? pt.x : pt.z) - lineAt));
            }
        }
        LOG_INFO("bake-map: line keep-out, {} map — {} village(s), the "
                 "nearest footprint {:.0f} m from the line; {} path(s), the "
                 "nearest point {:.0f} m from the line",
                 m == 0 ? "first" : "second", villages.size(), nearVillage,
                 paths.size(), nearPath);
    }
    return true;
}

// The ring instrument (`--pair x z --ring`): is the fine ground of a
// slice the same whoever computes it? The slices of the pair map that
// touch the main map are baked three times (phase A only, no water):
// by their own map (the reference), then on ONE wide stage-1 window
// centred on the main map with their own map's drainage field, then on
// that wide window with a drainage field of the wide window. The
// stage-1 fields of the two windows are compared where they overlap.
bool reportRingGround(const BakeMapContext& ctx) {
    using namespace render::terraingen;
    const BakeMapArgs& args = ctx.args;
    const TileBakeParams& params = ctx.params;
    const i32 tps = args.tilesPerSide;
    const f32 mapSize = params.tileSize * static_cast<f32>(tps);
    const TileBakeParams mapParams = game::mapStage1Params(params, tps);
    const auto seconds = [](const std::chrono::steady_clock::time_point& t) {
        return std::chrono::duration<f64>(std::chrono::steady_clock::now() -
                                          t)
            .count();
    };

    const f32 cx = (static_cast<f32>(args.mapX) + 0.5f) * mapSize;
    const f32 cz = (static_cast<f32>(args.mapZ) + 0.5f) * mapSize;
    const sptr<const ContinentGround> coarse = continentGroundFor(
        params, mapSize, continentSuperIndex(mapParams.network, cx),
        continentSuperIndex(mapParams.network, cz));
    if (!coarse) {
        LOG_ERROR("bake-map: ring — no continent ground");
        return false;
    }

    // The reference: the pair map's own stage-1 and drainage.
    auto t0 = std::chrono::steady_clock::now();
    const TileStage1 own =
        bakeTileStage1(mapParams, args.pairX, args.pairZ, nullptr,
                       coarse.get());
    const f64 ownS1Sec = seconds(t0);
    t0 = std::chrono::steady_clock::now();
    const MapDrainage ownDrain =
        computeMapDrainage(params, own, args.pairX, args.pairZ, tps);
    const f64 ownDrainSec = seconds(t0);

    // The wide window: the main map, one slice of ring, the apron.
    const f32 reach = params.tileSize + kMapApron;
    GridSpec wideSim;
    wideSim.texelSize = params.macroTexel;
    wideSim.originX = static_cast<f32>(args.mapX) * mapSize - reach;
    wideSim.originZ = static_cast<f32>(args.mapZ) * mapSize - reach;
    wideSim.n = static_cast<u32>(std::lround((mapSize + 2.0f * reach) /
                                             params.macroTexel)) +
                1;
    {
        const GridSpec& cg = coarse->grid;
        const f32 cgMax = static_cast<f32>(cg.n - 1) * cg.texelSize;
        const f32 wideSpan =
            static_cast<f32>(wideSim.n - 1) * wideSim.texelSize;
        if (wideSim.originX < cg.originX || wideSim.originZ < cg.originZ ||
            wideSim.originX + wideSpan > cg.originX + cgMax ||
            wideSim.originZ + wideSpan > cg.originZ + cgMax) {
            LOG_WARN("bake-map: ring — the wide window leaves the continent "
                     "ground (continent x {:.0f}..{:.0f}, z {:.0f}..{:.0f})",
                     cg.originX, cg.originX + cgMax, cg.originZ,
                     cg.originZ + cgMax);
        }
    }
    t0 = std::chrono::steady_clock::now();
    const TileStage1 wide =
        bakeTileStage1(mapParams, wideSim, coarse.get(), nullptr);
    const f64 wideS1Sec = seconds(t0);
    t0 = std::chrono::steady_clock::now();
    MapDrainage wideDrain;
    {
        const f32 drainReach = params.tileSize + params.waterMargin;
        GridSpec& win = wideDrain.window;
        win.texelSize = params.macroTexel;
        win.originX = static_cast<f32>(args.mapX) * mapSize - drainReach;
        win.originZ = static_cast<f32>(args.mapZ) * mapSize - drainReach;
        win.n = static_cast<u32>(std::lround(
                    (mapSize + 2.0f * drainReach) / params.macroTexel)) +
                1;
        vector<f32> ground(win.cells());
        for (u32 row = 0; row < win.n; ++row) {
            for (u32 col = 0; col < win.n; ++col) {
                ground[static_cast<size_t>(row) * win.n + col] =
                    bilinearWorld(wide.sim, wide.eroded, win.x(col),
                                  win.z(row));
            }
        }
        HydrologyParams hydrology = params.hydrology;
        hydrology.seaLevel = params.macro.seaLevel;
        wideDrain.area = drainageArea(win, ground, hydrology);
    }
    const f64 wideDrainSec = seconds(t0);
    LOG_INFO("bake-map: ring — own stage-1 {}x{} {:.1f} s, own drainage "
             "{:.1f} s | wide stage-1 {}x{} {:.1f} s, wide drainage {}x{} "
             "{:.1f} s",
             own.sim.n, own.sim.n, ownS1Sec, ownDrainSec, wide.sim.n,
             wide.sim.n, wideS1Sec, wideDrain.window.n, wideDrain.window.n,
             wideDrainSec);

    // The fine windows of the pair map's slices along the shared line:
    // the part of the stage-1 fields their grounds read.
    const i32 dx = args.pairX - args.mapX;
    const i32 dz = args.pairZ - args.mapZ;
    const f32 fineRing = params.overlapMargin + kFineErosionHalo;
    const f32 pairMinX = static_cast<f32>(args.pairX) * mapSize;
    const f32 pairMinZ = static_cast<f32>(args.pairZ) * mapSize;
    const f32 readMinX =
        (dx < 0 ? pairMinX + mapSize - params.tileSize : pairMinX) - fineRing;
    const f32 readMaxX =
        (dx > 0 ? pairMinX + params.tileSize : pairMinX + mapSize) + fineRing;
    const f32 readMinZ =
        (dz < 0 ? pairMinZ + mapSize - params.tileSize : pairMinZ) - fineRing;
    const f32 readMaxZ =
        (dz > 0 ? pairMinZ + params.tileSize : pairMinZ + mapSize) + fineRing;

    // Stage-1 fields where the two windows overlap (same lattice).
    {
        const GridSpec& a = own.sim;
        const GridSpec& b = wide.sim;
        const i32 an = static_cast<i32>(a.n);
        const i32 bn = static_cast<i32>(b.n);
        const i32 dc = static_cast<i32>(
            std::lround((a.originX - b.originX) / a.texelSize));
        const i32 dr = static_cast<i32>(
            std::lround((a.originZ - b.originZ) / a.texelSize));
        const auto field = [&](const char* name, size_t sizeA, size_t sizeB,
                               const std::function<f32(size_t)>& fa,
                               const std::function<f32(size_t)>& fb) {
            if (sizeA != a.cells() || sizeB != b.cells()) {
                LOG_INFO("bake-map: ring — stage-1 {}: absent ({} / {})",
                         name, sizeA, sizeB);
                return;
            }
            u32 cells = 0, differ = 0, read = 0;
            f32 worst = 0.0f;
            i32 deepest = 0; // of a differing cell, in cells from an edge
            for (i32 row = 0; row < an; ++row) {
                const i32 br = row + dr;
                if (br < 0 || br >= bn) {
                    continue;
                }
                for (i32 col = 0; col < an; ++col) {
                    const i32 bc = col + dc;
                    if (bc < 0 || bc >= bn) {
                        continue;
                    }
                    ++cells;
                    const f32 va = fa(static_cast<size_t>(row) * a.n +
                                      static_cast<size_t>(col));
                    const f32 vb = fb(static_cast<size_t>(br) * b.n +
                                      static_cast<size_t>(bc));
                    if (va == vb) {
                        continue;
                    }
                    ++differ;
                    const f32 x = a.x(static_cast<u32>(col));
                    const f32 z = a.z(static_cast<u32>(row));
                    read += x >= readMinX && x <= readMaxX && z >= readMinZ &&
                            z <= readMaxZ;
                    worst = glm::max(worst, std::abs(va - vb));
                    const i32 edgeA = glm::min(glm::min(row, an - 1 - row),
                                               glm::min(col, an - 1 - col));
                    const i32 edgeB = glm::min(glm::min(br, bn - 1 - br),
                                               glm::min(bc, bn - 1 - bc));
                    deepest = glm::max(deepest, glm::min(edgeA, edgeB));
                }
            }
            LOG_INFO("bake-map: ring — stage-1 {}: {} of {} overlap cells "
                     "differ, worst {:.4f}, up to {:.0f} m from a window "
                     "edge, {} under the line slices' fine windows",
                     name, differ, cells, worst,
                     static_cast<f32>(deepest) * a.texelSize, read);
        };
        const auto floats = [&](const char* name, const vector<f32>& fa,
                                const vector<f32>& fb) {
            field(name, fa.size(), fb.size(),
                  [&](size_t i) { return fa[i]; },
                  [&](size_t i) { return fb[i]; });
        };
        floats("eroded", own.eroded, wide.eroded);
        floats("seaDist", own.seaDist, wide.seaDist);
        floats("gentle", own.gentle, wide.gentle);
        floats("calm", own.calm, wide.calm);
        floats("uplift", own.uplift, wide.uplift);
        field("biome", own.biome.size(), wide.biome.size(),
              [&](size_t i) { return static_cast<f32>(own.biome[i]); },
              [&](size_t i) { return static_cast<f32>(wide.biome[i]); });
    }

    for (i32 k = 0; k < tps; ++k) {
        const i32 tx =
            args.pairX * tps + (dx > 0 ? 0 : dx < 0 ? tps - 1 : k);
        const i32 tz =
            args.pairZ * tps + (dz > 0 ? 0 : dz < 0 ? tps - 1 : k);
        t0 = std::chrono::steady_clock::now();
        const FinalizeResult ref =
            bakeSliceGround(params, tx, tz, own, ownDrain);
        const f64 groundSec = seconds(t0);
        const FinalizeResult onWide =
            bakeSliceGround(params, tx, tz, wide, ownDrain);
        const FinalizeResult ring =
            bakeSliceGround(params, tx, tz, wide, wideDrain);
        LOG_INFO("bake-map: ring — slice ({}, {}) ground {}x{} in {:.1f} s",
                 tx, tz, ref.fineSpec.n, ref.fineSpec.n, groundSec);
        const f32 tileMinX = static_cast<f32>(tx) * params.tileSize;
        const f32 tileMinZ = static_cast<f32>(tz) * params.tileSize;
        const auto compare = [&](const char* name,
                                 const FinalizeResult& other) {
            if (other.height.size() != ref.height.size()) {
                LOG_ERROR("bake-map: ring — {}: another lattice", name);
                return;
            }
            const GridSpec& fs = ref.fineSpec;
            u32 differ = 0, kept = 0, keptDiffer = 0, over1 = 0;
            f64 sum2 = 0.0;
            f32 worst = 0.0f, keptWorst = 0.0f;
            for (u32 row = 0; row < fs.n; ++row) {
                const f32 z = fs.z(row);
                for (u32 col = 0; col < fs.n; ++col) {
                    const f32 x = fs.x(col);
                    const size_t i = static_cast<size_t>(row) * fs.n + col;
                    const f32 d = std::abs(other.height[i] - ref.height[i]);
                    differ += d != 0.0f;
                    worst = glm::max(worst, d);
                    const bool inKept =
                        x >= tileMinX - params.overlapMargin &&
                        z >= tileMinZ - params.overlapMargin &&
                        x <= tileMinX + params.tileSize +
                                 params.overlapMargin &&
                        z <= tileMinZ + params.tileSize +
                                 params.overlapMargin;
                    if (inKept) {
                        ++kept;
                        keptDiffer += d != 0.0f;
                        over1 += d > 1.0f;
                        keptWorst = glm::max(keptWorst, d);
                        sum2 += static_cast<f64>(d) * d;
                    }
                }
            }
            LOG_INFO("bake-map: ring — slice ({}, {}) {}: {:.3f} % of the "
                     "kept texels differ ({} of {}), RMS {:.3f} m, worst "
                     "{:.2f} m, {:.3f} % over 1 m | whole fine window: {} "
                     "differ, worst {:.2f} m",
                     tx, tz, name,
                     100.0 * keptDiffer / glm::max(kept, 1u), keptDiffer,
                     kept, std::sqrt(sum2 / glm::max(kept, 1u)), keptWorst,
                     100.0 * over1 / glm::max(kept, 1u), differ, worst);
        };
        compare("wide stage-1 + own drainage", onWide);
        compare("wide stage-1 + wide drainage", ring);
    }
    return true;
}

// --export-plugin: the baked map as an ORDINARY §5 mod — slices copied
// under data/mods/terrain/, records staged through stageMapRecords, one
// TOML out. Deterministic guids (map guid = f(seed, coords)) mean a
// re-export PATCHES the same world.
bool exportMapPlugin(BakeMapContext& ctx) {
    const BakeMapArgs& args = ctx.args;
    const i32 mapX = args.mapX;
    const i32 mapZ = args.mapZ;
    const i32 tilesPerSide = args.tilesPerSide;
    const char* exportName = args.exportName;
    const auto& mapDir = ctx.mapDir;
    const render::terraingen::TileBakeParams& params = ctx.params;
    data::FormTypeRegistry& formTypes = ctx.formTypes;
    const i32 tx0 = ctx.tx0;
    const i32 tz0 = ctx.tz0;
    const core::Guid mapGuid = world::mapWorldspaceGuid(
        params.worldSeed, mapX, mapZ);
    const auto modsDir = args.gameDir / "data" / "mods";
    char rel[64];
    std::snprintf(rel, sizeof(rel), "terrain/map_%d_%d", mapX,
                  mapZ);
    std::error_code errc;
    std::filesystem::create_directories(modsDir / rel, errc);

    vector<world::MapSliceRecord> slices;
    vector<data::AssetEntry> assetEntries;
    vector<render::terraingen::Lake> lakes;
    vector<render::terraingen::River> rivers;
    for (i32 dz = 0; dz < tilesPerSide; ++dz) {
        for (i32 dx = 0; dx < tilesPerSide; ++dx) {
            const i32 tx = tx0 + dx;
            const i32 tz = tz0 + dz;
            char stem[64];
            std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u",
                          tx, tz,
                          render::terraingen::kTileBakeVersion);
            const auto trg = mapDir / (str { stem } + ".trg");
            const auto dest = modsDir / rel / (str { stem } + ".trg");
            std::filesystem::copy_file(
                trg, dest,
                std::filesystem::copy_options::overwrite_existing,
                errc);
            if (errc) {
                LOG_ERROR("bake-map: cannot copy {} to the mod",
                          trg.string());
                return false;
            }
            const u32 index = static_cast<u32>(
                dz * tilesPerSide + dx);
            const core::Guid asset =
                world::mapSliceAssetGuid(mapGuid, index);
            slices.push_back(
                { tx, tz, asset,
                  render::terraingen::kRegionDetailAmplitude,
                  render::terraingen::kRegionDetailWavelength,
                  render::terraingen::kRegionDetailOctaves });
            assetEntries.push_back(
                { asset,
                  str { rel } + "/" + stem + ".trg" });
            vector<render::terraingen::Lake> sliceLakes;
            vector<render::terraingen::River> sliceRivers;
            if (game::readWaterFile(mapDir / (str { stem } + ".twb"),
                                    sliceLakes, sliceRivers)) {
                for (auto& lake : sliceLakes) {
                    lakes.push_back(std::move(lake));
                }
                for (auto& river : sliceRivers) {
                    rivers.push_back(std::move(river));
                }
            }
        }
    }

    char mapName[64];
    std::snprintf(mapName, sizeof(mapName), "Map_%d_%d", mapX,
                  mapZ);
    data::FormDatabase stageDb;
    data::EditSession session { stageDb, formTypes };
    world::stageMapRecords(session, stageDb, mapGuid, mapName,
                           mapX, mapZ,
                           params.tileSize *
                               static_cast<f32>(tilesPerSide),
                           params.worldSeed, slices, lakes,
                           rivers, 48.0f);
    {
        vector<render::terraingen::Village> villages;
        vector<render::terraingen::MapPath> paths;
        game::readMapSettlements(mapDir, villages, paths);
        world::stageMapSettlements(session, stageDb, mapGuid, mapName,
                                   villages, paths, 48.0f);
        // The villages' buildings: meshes beside the slices, records in
        // the map's own worldspace.
        if (!villages.empty()) {
            const world::VillageBuildingPlan plan =
                world::planVillageBuildings(ctx.forms, villages, paths,
                                            params.finalize.pathHalfWidth);
            const str buildingsRel = str { rel } + "/buildings";
            std::filesystem::create_directories(modsDir / buildingsRel, errc);
            const world::VillageExport buildings =
                world::exportVillageBuildings(
                    session, ctx.forms, mapGuid, mapName,
                    world::WorldspaceForm {}.cellSize, plan,
                    [&](const core::Guid& asset, const str& fileName,
                        const render::MeshData& mesh) {
                        if (!assets::saveCookedMesh(
                                modsDir / buildingsRel / fileName, mesh,
                                world::kVillageMeshVersion)) {
                            return false;
                        }
                        assetEntries.push_back(
                            { asset, buildingsRel + "/" + fileName });
                        return true;
                    });
            if (!buildings.ok) {
                LOG_ERROR("bake-map: cannot write the building meshes "
                          "under {}",
                          (modsDir / buildingsRel).string());
                return false;
            }
            LOG_INFO("bake-map: {} building(s) exported ({} mesh file(s)), "
                     "{} entered by {} door(s), {} piece(s) of furniture",
                     buildings.stage.buildings, buildings.meshes,
                     buildings.stage.interiors, buildings.stage.doors,
                     buildings.stage.furniture);
        }
    }
    data::Plugin plugin = session.exportPlugin(
        core::Guid::combine(mapGuid,
                            core::Guid { 1, 0x6d6170706c756731ull }),
        exportName);
    plugin.assets = std::move(assetEntries);
    const auto pluginPath =
        modsDir / (str { exportName } + ".toml");
    std::ofstream file { pluginPath, std::ios::trunc };
    if (!file) {
        LOG_ERROR("bake-map: cannot write {}",
                  pluginPath.string());
        return false;
    }
    file << data::writePluginToml(plugin, formTypes);
    LOG_INFO("bake-map: exported plugin {} ({} records, {} "
             "assets) — add 'mods/{}.toml' to plugins.toml",
             pluginPath.string(), plugin.records.size(),
             plugin.assets.size(), exportName);
    return true;
}

} // namespace

int bakeMapCmd(char** argv, int argc) {
    BakeMapContext ctx;
    if (!parseArgs(argv, argc, ctx.args) || !loadGameParams(ctx)) {
        return 1;
    }
    core::JobSystem jobs;
    if (ctx.args.pair && ctx.args.stages) {
        return reportSeamStages(ctx, jobs) ? 0 : 1;
    }
    if (ctx.args.pair && ctx.args.gates) {
        return reportLineGates(ctx, jobs) ? 0 : 1;
    }
    if (ctx.args.pair && ctx.args.ring) {
        return reportRingGround(ctx) ? 0 : 1;
    }
    if (!bakeMainMap(ctx, jobs)) {
        return 1;
    }
    f32 worst = 0.0f;
    if (!reportInteriorBorders(ctx, worst)) {
        return 1;
    }
    reportMirrorCalibration(ctx);
    if (ctx.args.pair && !reportPairSeam(ctx, jobs)) {
        return 1;
    }
    if (ctx.args.exportName && !exportMapPlugin(ctx)) {
        return 1;
    }
    return worst <= 5.0f ? 0 : 1;
}

} // namespace cooker
