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
                out.surfaceDeltaMax = glm::max(
                    out.surfaceDeltaMax, std::abs(p.surface - surface));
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
    bool gates { false };    // with --pair: the line's own hydrology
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
        } else if (std::strcmp(argv[i], "--gates") == 0) {
            args.gates = true;
        } else if (std::strcmp(argv[i], "--stages") == 0) {
            args.stages = true;
        } else if (std::strcmp(argv[i], "--band") == 0 && i + 1 < argc) {
            args.band = static_cast<f32>(std::atof(argv[++i]));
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

// `--pair X Z --gates`: the hydrology of the LINE, computed once from
// what both maps share before any water — the stage-1 ground, the same
// on both sides out to the apron — and compared with what each map
// publishes at the line today. A gate is where a course of that
// hydrology crosses the line: a place, a water level, a width. The
// stage-1 is read through each map's own bake, so the report also
// proves the two maps would compute the same gates.
struct LineGate {
    f32 along { 0.0f };
    f32 surface { 0.0f };
    f32 halfWidth { 0.0f };
    f32 area { 0.0f };
    u32 tier { 0 };
    f32 bed { 0.0f };    // the line ground under the crossing
    f32 pierce { 0.0f }; // what the line's own piercing cut there (<= 0)
    // The seat: the lowest line ground within kGateSeatReach of the
    // crossing, and where it lies — the talweg the course sits in.
    f32 floor { 0.0f };
    f32 floorAlong { 0.0f };
};

constexpr f32 kGateSeatReach = 48.0f;
constexpr f32 kGateSeatDepth = 0.3f; // the water over its seat

// A stretch of the line under a lake, and the lake's level.
struct LineLake {
    f32 from { 0.0f };
    f32 to { 0.0f };
    f32 level { 0.0f };
};

// The stretches of [alongMin, alongMax) where `covering(along)` names a
// lake level (NaN = dry), sampled every 8 m.
template <typename Covering>
void lakeStretches(f32 alongMin, f32 alongMax, const Covering& covering,
                   vector<LineLake>& out) {
    for (f32 a = alongMin; a < alongMax; a += 8.0f) {
        const f32 level = covering(a);
        if (std::isnan(level)) {
            continue;
        }
        if (!out.empty() && a - out.back().to <= 8.5f &&
            std::abs(out.back().level - level) < 0.05f) {
            out.back().to = a;
        } else {
            out.push_back({ a, a, level });
        }
    }
}

constexpr f32 kGateReach = 3072.0f;  // the shared ground past the line
constexpr f32 kGateStride = 2048.0f; // one square window per stride
constexpr f32 kGateCoarse = 16.0f;   // the stage-1 lattice

// The square windows of a line's hydrology: `count` squares of half-side
// `reach` centred on the line, the first `first` metres along from the
// line's start, one every `stride`; a crossing belongs to the square
// centred nearest.
struct LineWindows {
    f32 reach;
    f32 first;
    f32 stride;
    u32 count;
};

vector<LineGate> lineGates(const render::terraingen::TileBakeParams& params,
                           const std::function<f32(f32, f32)>& coarseAt,
                           const LineWindows& win, bool vertical,
                           f32 lineAt, f32 alongMin, f32 mapSize,
                           vector<LineLake>* lakes = nullptr) {
    using namespace render::terraingen;
    vector<LineGate> gates;
    const u32 side =
        static_cast<u32>(2.0f * win.reach / kGateCoarse) + 1;
    HydrologyParams hydrology = params.hydrology;
    hydrology.seaLevel = params.macro.seaLevel;
    ProceduralControlParams cp = params.controls;
    cp.seed = params.worldSeed;
    MasterNetworkParams network = params.network;
    network.seaLevel = params.macro.seaLevel;
    network.mapGrid = params.mapGrid;
    network.mapGrid.seed = params.worldSeed;
    network.mapGrid.mapSize = mapSize;
    network.mapGrid.seaLevel = params.macro.seaLevel;
    for (u32 k = 0; k < win.count; ++k) {
        const f32 centre =
            alongMin + win.first + win.stride * static_cast<f32>(k);
        GridSpec cs;
        cs.texelSize = kGateCoarse;
        cs.n = side;
        cs.originX = vertical ? lineAt - win.reach : centre - win.reach;
        cs.originZ = vertical ? centre - win.reach : lineAt - win.reach;
        vector<f32> cg(cs.cells());
        for (u32 row = 0; row < side; ++row) {
            for (u32 col = 0; col < side; ++col) {
                cg[static_cast<size_t>(row) * side + col] =
                    coarseAt(cs.x(col), cs.z(row));
            }
        }
        MapHydrology mh;
        mh.window = cs;
        mh.window.texelSize = params.hydroTexelResolved();
        mh.window.n = static_cast<u32>(2.0f * win.reach /
                                       mh.window.texelSize) +
                      1;
        mh.ground.resize(mh.window.cells());
        for (u32 row = 0; row < mh.window.n; ++row) {
            for (u32 col = 0; col < mh.window.n; ++col) {
                mh.ground[static_cast<size_t>(row) * mh.window.n + col] =
                    bilinearWorld(cs, cg, mh.window.x(col),
                                  mh.window.z(row));
            }
        }
        if (params.finalize.drainageCarveHalf > 0.0f) {
            carveCoarseDrainage(cs, cg, mh.window, mh.ground,
                                params.finalize.drainageCarveHalf);
        }
        const vector<f32> pre = mh.ground;
        pierceLakeOutlets(mh.window, mh.ground, hydrology);
        mh.hydro = extractHydrology(mh.window, mh.ground, hydrology);
        const f32 span =
            static_cast<f32>(mh.window.n - 1) * mh.window.texelSize;
        const vector<MasterRiver> master = masterRiversNear(
            ProceduralControls { cp }, params.macro, network,
            mh.window.originX, mh.window.originZ,
            mh.window.originX + span, mh.window.originZ + span);
        classifyRivers(mh.hydro.rivers, hydrology, params.worldSeed,
                       master);
        if (lakes) {
            lakeStretches(
                glm::max(centre - 0.5f * win.stride, alongMin),
                glm::min(centre + 0.5f * win.stride, alongMin + mapSize),
                [&](f32 along) {
                    for (const Lake& lake : mh.hydro.lakes) {
                        if (lake.covers(vertical ? lineAt : along,
                                        vertical ? along : lineAt)) {
                            return lake.level;
                        }
                    }
                    return std::numeric_limits<f32>::quiet_NaN();
                },
                *lakes);
        }
        for (const River& river : mh.hydro.rivers) {
            for (size_t i = 0; i + 1 < river.points.size(); ++i) {
                const RiverPoint& a = river.points[i];
                const RiverPoint& b = river.points[i + 1];
                const f32 da = (vertical ? a.x : a.z) - lineAt;
                const f32 db = (vertical ? b.x : b.z) - lineAt;
                if ((da < 0.0f) == (db < 0.0f)) {
                    continue;
                }
                const f32 t = da / (da - db);
                const f32 along = glm::mix(vertical ? a.z : a.x,
                                           vertical ? b.z : b.x, t);
                // A crossing belongs to the square centred nearest.
                if (std::abs(along - centre) > 0.5f * win.stride ||
                    along < alongMin || along >= alongMin + mapSize) {
                    continue;
                }
                const f32 gx = vertical ? lineAt : along;
                const f32 gz = vertical ? along : lineAt;
                LineGate gate;
                gate.along = along;
                gate.surface = glm::mix(a.surface, b.surface, t);
                gate.halfWidth = glm::mix(a.halfWidth, b.halfWidth, t);
                gate.area = glm::max(a.area, b.area);
                gate.tier = glm::max(a.tier, b.tier);
                gate.bed = bilinearWorld(mh.window, mh.ground, gx, gz);
                gate.pierce =
                    gate.bed - bilinearWorld(mh.window, pre, gx, gz);
                gate.floor = gate.bed;
                gate.floorAlong = along;
                for (f32 o = -kGateSeatReach; o <= kGateSeatReach;
                     o += 4.0f) {
                    const f32 h = bilinearWorld(
                        mh.window, mh.ground, vertical ? lineAt : along + o,
                        vertical ? along + o : lineAt);
                    if (h < gate.floor) {
                        gate.floor = h;
                        gate.floorAlong = along + o;
                    }
                }
                gates.push_back(gate);
            }
        }
    }
    std::sort(gates.begin(), gates.end(),
              [](const LineGate& l, const LineGate& r) {
                  return l.along < r.along;
              });
    return gates;
}

bool reportLineGates(const BakeMapContext& ctx, core::JobSystem& jobs) {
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
    const u32 nAcross =
        static_cast<u32>(2.0f * kGateReach / kGateCoarse) + 1;
    const u32 nAlong = static_cast<u32>(
                           (mapSize + 2.0f * kGateReach) / kGateCoarse) +
                       1;
    vector<f32> coarse[2];
    // The fine slice ground ON the line (before any water), every 2 m:
    // each map's own, to seat the gates on the ground the player walks.
    constexpr f32 kFineStep = 2.0f;
    const u32 nFine = static_cast<u32>(mapSize / kFineStep);
    vector<f32> fine[2];
    const auto bake = [&](i32 mx, i32 mz, vector<f32>& out,
                          vector<f32>& fineOut) {
        const game::MapBakeStats stats = game::bakeMap(
            params, mx, mz, ctx.cacheDir, &jobs, tilesPerSide, {},
            [&](const char* stage, const std::function<f32(f32, f32)>& at) {
                if (std::strcmp(stage, "slice ground") == 0) {
                    fineOut.resize(nFine);
                    for (u32 i = 0; i < nFine; ++i) {
                        const f32 along =
                            alongMin + kFineStep * static_cast<f32>(i);
                        fineOut[i] = vertical ? at(lineAt, along)
                                              : at(along, lineAt);
                    }
                }
                if (std::strcmp(stage, "stage-1") != 0) {
                    return;
                }
                out.resize(static_cast<size_t>(nAlong) * nAcross);
                for (u32 ia = 0; ia < nAlong; ++ia) {
                    for (u32 ic = 0; ic < nAcross; ++ic) {
                        const f32 across = lineAt - kGateReach +
                                           kGateCoarse * static_cast<f32>(ic);
                        const f32 along = alongMin - kGateReach +
                                          kGateCoarse * static_cast<f32>(ia);
                        out[static_cast<size_t>(ia) * nAcross + ic] =
                            vertical ? at(across, along) : at(along, across);
                    }
                }
            });
        return stats.slicesWritten == static_cast<u32>(tilesPerSide) *
                                          static_cast<u32>(tilesPerSide);
    };
    if (!bake(args.mapX, args.mapZ, coarse[0], fine[0]) ||
        !bake(args.pairX, args.pairZ, coarse[1], fine[1])) {
        LOG_ERROR("bake-map: incomplete bake under --gates");
        return false;
    }
    size_t missing = 0, differing = 0;
    for (size_t i = 0; i < coarse[0].size(); ++i) {
        missing += std::isnan(coarse[0][i]) || std::isnan(coarse[1][i]);
        differing += coarse[0][i] != coarse[1][i];
    }
    LOG_INFO("bake-map: gates — stage-1 over +-{:.0f} m of the line: {} "
             "nodes, {} differ between the two maps, {} without a ground",
             kGateReach, coarse[0].size(), differing, missing);
    if (missing > 0) {
        return false;
    }
    const auto fromRect = [&](const vector<f32>& rect) {
        return [&, vertical, lineAt, alongMin, nAcross](f32 x, f32 z) {
            const f32 across = vertical ? x : z;
            const f32 along = vertical ? z : x;
            const u32 ic = static_cast<u32>(std::lround(
                (across - (lineAt - kGateReach)) / kGateCoarse));
            const u32 ia = static_cast<u32>(std::lround(
                (along - (alongMin - kGateReach)) / kGateCoarse));
            return rect[static_cast<size_t>(ia) * nAcross + ic];
        };
    };
    const LineWindows narrow { kGateReach, 0.0f, kGateStride,
                               static_cast<u32>(mapSize / kGateStride) + 1 };
    vector<LineLake> lineLakes;
    const vector<LineGate> gates =
        lineGates(params, fromRect(coarse[0]), narrow, vertical, lineAt,
                  alongMin, mapSize, &lineLakes);
    const vector<LineGate> gatesB =
        lineGates(params, fromRect(coarse[1]), narrow, vertical, lineAt,
                  alongMin, mapSize);
    bool same = gates.size() == gatesB.size();
    for (size_t i = 0; same && i < gates.size(); ++i) {
        same = gates[i].along == gatesB[i].along &&
               gates[i].surface == gatesB[i].surface &&
               gates[i].halfWidth == gatesB[i].halfWidth;
    }
    LOG_INFO("bake-map: gates — {} from the first map's stage-1, {} from "
             "the second's: {}",
             gates.size(), gatesB.size(),
             same ? "identical" : "DIFFERENT");

    // What each map publishes beside the line today.
    vector<render::terraingen::RiverPoint> pts[2];
    for (i32 k = 0; k < tilesPerSide; ++k) {
        const auto facing = [&](i32 mx, i32 mz, i32 ox, i32 oz,
                                vector<render::terraingen::RiverPoint>& out) {
            const bool high = vertical ? mx > ox : mz > oz;
            const i32 edge = high ? 0 : tilesPerSide - 1;
            collectLinePoints(game::mapCacheDir(ctx.cacheDir, mx, mz),
                              mx * tilesPerSide + (vertical ? edge : k),
                              mz * tilesPerSide + (vertical ? k : edge),
                              vertical, lineAt, 48.0f, out);
        };
        facing(args.mapX, args.mapZ, args.pairX, args.pairZ, pts[0]);
        facing(args.pairX, args.pairZ, args.mapX, args.mapZ, pts[1]);
    }
    const auto nearest = [&](const vector<render::terraingen::RiverPoint>& from,
                             f32 along, f32 reach) {
        const render::terraingen::RiverPoint* best = nullptr;
        f32 bestD = reach;
        for (const auto& pt : from) {
            const f32 d = std::hypot((vertical ? pt.z : pt.x) - along,
                                     (vertical ? pt.x : pt.z) - lineAt);
            if (d < bestD) {
                bestD = d;
                best = &pt;
            }
        }
        return best;
    };
    u32 both = 0, one = 0, none = 0, big = 0, bigBoth = 0;
    f64 sumAB = 0.0, sumGate = 0.0;
    f32 worstAB = 0.0f, worstGate = 0.0f;
    for (const LineGate& gate : gates) {
        const auto* a = nearest(pts[0], gate.along, 120.0f);
        const auto* b = nearest(pts[1], gate.along, 120.0f);
        const bool isBig = gate.tier >= 1;
        big += isBig;
        (a && b ? both : (a || b) ? one : none) += 1;
        bigBoth += isBig && a && b;
        if (a && b) {
            const f32 ab = std::abs(a->surface - b->surface);
            const f32 g = std::abs(
                gate.surface - 0.5f * (a->surface + b->surface));
            sumAB += ab;
            sumGate += g;
            worstAB = glm::max(worstAB, ab);
            worstGate = glm::max(worstGate, g);
        }
        if (!isBig && a && b &&
            std::abs(a->surface - b->surface) < 1.0f) {
            continue; // an agreed brook: counted, not listed
        }
        char ca[80] = "none", cb[80] = "none";
        if (a) {
            std::snprintf(ca, sizeof(ca), "tier %u half %.1f surface %.1f",
                          a->tier, a->halfWidth, a->surface);
        }
        if (b) {
            std::snprintf(cb, sizeof(cb), "tier %u half %.1f surface %.1f",
                          b->tier, b->halfWidth, b->surface);
        }
        LOG_INFO("bake-map: gate at {:6.0f}: tier {} {:6.2f} km2 half "
                 "{:5.1f} surface {:7.1f} bed {:7.1f} (pierced {:+.1f}) | "
                 "first: {} | second: {}",
                 gate.along, gate.tier, gate.area / 1.0e6f, gate.halfWidth,
                 gate.surface, gate.bed, gate.pierce, ca, cb);
    }
    LOG_INFO("bake-map: gates — {} on the line ({} riviere or fleuve): a "
             "published course within 120 m on both maps {} ({} of the "
             "big ones), on one map {}, on neither {}",
             gates.size(), big, both, bigBoth, one, none);
    if (both > 0) {
        LOG_INFO("bake-map: gates — where both maps publish the course: "
                 "the two maps differ by {:.1f} m of water level on "
                 "average (worst {:.1f}); the gate sits {:.1f} m from "
                 "their middle on average (worst {:.1f})",
                 sumAB / both, worstAB, sumGate / both, worstGate);
    }
    // The seats. On the stage-1 line ground the seat is the same for
    // both maps by construction; on the fine ground each map has its
    // own, a few centimetres apart at most if the fine grounds agree.
    struct FineSeat {
        f32 floor;
        f32 along;
        f32 wetHalf; // half the stretch under the seated water + 0.7 m
    };
    const auto fineSeat = [&](const vector<f32>& line, f32 along) {
        FineSeat seat { 1.0e30f, along, 0.0f };
        const auto at = [&](f32 a) {
            const i32 i = glm::clamp(
                static_cast<i32>(std::lround((a - alongMin) / kFineStep)), 0,
                static_cast<i32>(nFine) - 1);
            return line[static_cast<size_t>(i)];
        };
        for (f32 o = -kGateSeatReach; o <= kGateSeatReach; o += kFineStep) {
            const f32 h = at(along + o);
            if (h < seat.floor) {
                seat.floor = h;
                seat.along = along + o;
            }
        }
        f32 lo = seat.along, hi = seat.along;
        while (seat.along - lo < 200.0f &&
               at(lo - kFineStep) <= seat.floor + 1.0f) {
            lo -= kFineStep;
        }
        while (hi - seat.along < 200.0f &&
               at(hi + kFineStep) <= seat.floor + 1.0f) {
            hi += kFineStep;
        }
        seat.wetHalf = 0.5f * (hi - lo) + 0.5f * kFineStep;
        return seat;
    };
    const auto wide = [&](const vector<render::terraingen::RiverPoint>& from,
                          f32 along) {
        const render::terraingen::RiverPoint* best = nullptr;
        f32 bestD = 120.0f;
        for (const auto& pt : from) {
            const f32 d = std::hypot((vertical ? pt.z : pt.x) - along,
                                     (vertical ? pt.x : pt.z) - lineAt);
            if (pt.halfWidth > 0.0f && d < bestD) {
                bestD = d;
                best = &pt;
            }
        }
        return best;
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
    Tally fineAB { "fine seat, first map against second" };
    Tally coarseFine { "stage-1 seat against the fine seat" };
    Tally seatPub { "fine seat against the published level, agreed courses" };
    Tally seatPubGorge { "fine seat against the published level, split courses" };
    Tally halfPub { "seated half-width against the published one" };
    Tally alongAB { "seat place along the line, first against second" };
    for (const LineGate& gate : gates) {
        const FineSeat sa = fineSeat(fine[0], gate.along);
        const FineSeat sb = fineSeat(fine[1], gate.along);
        const auto* a = wide(pts[0], gate.along);
        const auto* b = wide(pts[1], gate.along);
        const f32 seatA = sa.floor + kGateSeatDepth;
        const f32 seatB = sb.floor + kGateSeatDepth;
        const f32 halfA = glm::max(2.5f, glm::min(gate.halfWidth, sa.wetHalf));
        fineAB.add(seatA - seatB);
        alongAB.add(sa.along - sb.along);
        coarseFine.add(gate.floor + kGateSeatDepth - seatA);
        const bool split =
            a && b && std::abs(a->surface - b->surface) > 3.0f;
        if (a) {
            (split ? seatPubGorge : seatPub).add(seatA - a->surface);
            halfPub.add(halfA - a->halfWidth);
        }
        if (b) {
            (split ? seatPubGorge : seatPub).add(seatB - b->surface);
            halfPub.add(halfA - b->halfWidth);
        }
        if (gate.tier < 1 && !split) {
            continue;
        }
        LOG_INFO("bake-map: seat at {:6.0f}: tier {} | stage-1 seat {:7.1f} "
                 "| fine seat {:7.1f} / {:7.1f} (at {:+.0f} / {:+.0f} m), "
                 "half {:4.1f} (law {:4.1f}, wet {:4.1f}) | published "
                 "{:7.1f} half {:4.1f} / {:7.1f} half {:4.1f}{}",
                 gate.along, gate.tier, gate.floor + kGateSeatDepth, seatA,
                 seatB, sa.along - gate.along, sb.along - gate.along, halfA,
                 gate.halfWidth, sa.wetHalf, a ? a->surface : 0.0f,
                 a ? a->halfWidth : 0.0f, b ? b->surface : 0.0f,
                 b ? b->halfWidth : 0.0f, split ? " SPLIT" : "");
    }
    for (const Tally& t :
         { fineAB, alongAB, coarseFine, seatPub, seatPubGorge, halfPub }) {
        LOG_INFO("bake-map: seats — {:<55} mean {:5.2f} m, worst {:6.2f} m "
                 "({} values)",
                 t.name, t.n ? t.sum / t.n : 0.0, t.worst, t.n);
    }
    // The same line read on the CONTINENT ground, one map deep on each
    // side: one square of two map sizes centred on the line's middle.
    {
        const f32 cx = (static_cast<f32>(args.mapX) + 0.5f) * mapSize;
        const f32 cz = (static_cast<f32>(args.mapZ) + 0.5f) * mapSize;
        const auto continent = render::terraingen::loadContinentGround(
            ctx.cacheDir, params, mapSize,
            render::terraingen::continentSuperIndex(params.network, cx),
            render::terraingen::continentSuperIndex(params.network, cz));
        if (!continent) {
            LOG_WARN("bake-map: gates — no continent ground in the cache");
        } else {
            size_t apart = 0;
            f32 worst = 0.0f;
            for (u32 ia = 0; ia < nAlong; ++ia) {
                for (u32 ic = 0; ic < nAcross; ++ic) {
                    const f32 across = lineAt - kGateReach +
                                       kGateCoarse * static_cast<f32>(ic);
                    const f32 along = alongMin - kGateReach +
                                      kGateCoarse * static_cast<f32>(ia);
                    f32 h = 0.0f;
                    continent->heightAt(vertical ? across : along,
                                        vertical ? along : across, h);
                    const f32 d = std::abs(
                        h - coarse[0][static_cast<size_t>(ia) * nAcross + ic]);
                    apart += d > 0.0f;
                    worst = glm::max(worst, d);
                }
            }
            LOG_INFO("bake-map: gates — continent ground against the "
                     "stage-1 over +-{:.0f} m: {} node(s) apart, worst "
                     "{:.3f} m",
                     kGateReach, apart, worst);
            size_t outside = 0;
            const auto fromContinent = [&](f32 x, f32 z) {
                f32 h = 0.0f;
                if (!continent->heightAt(x, z, h)) {
                    ++outside;
                    return params.macro.seaLevel - 50.0f;
                }
                return h;
            };
            const LineWindows deep { mapSize, 0.5f * mapSize, mapSize, 1 };
            vector<LineLake> deepLakes;
            const auto t0 = std::chrono::steady_clock::now();
            const vector<LineGate> deepGates =
                lineGates(params, fromContinent, deep, vertical, lineAt,
                          alongMin, mapSize, &deepLakes);
            const f64 seconds = std::chrono::duration<f64>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
            u32 matched = 0;
            f64 sumLevel = 0.0, sumPlace = 0.0;
            f32 worstLevel = 0.0f;
            vector<u8> taken(gates.size(), 0);
            std::string lone;
            for (const LineGate& g : deepGates) {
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
                    sumLevel += dl;
                    sumPlace += bestD;
                    worstLevel = glm::max(worstLevel, dl);
                    if (dl > 1.0f || gates[best].tier != g.tier) {
                        std::snprintf(buf, sizeof(buf),
                                      " | at %.0f: tier %u->%u, %.1f->%.1f m",
                                      g.along, gates[best].tier, g.tier,
                                      gates[best].surface, g.surface);
                        lone += buf;
                    }
                } else {
                    std::snprintf(buf, sizeof(buf),
                                  " | NEW at %.0f: tier %u, %.2f km2, %.1f m",
                                  g.along, g.tier, g.area / 1.0e6f, g.surface);
                    lone += buf;
                }
            }
            for (size_t i = 0; i < gates.size(); ++i) {
                if (!taken[i]) {
                    char buf[128];
                    std::snprintf(buf, sizeof(buf),
                                  " | GONE at %.0f: tier %u, %.2f km2, %.1f m",
                                  gates[i].along, gates[i].tier,
                                  gates[i].area / 1.0e6f, gates[i].surface);
                    lone += buf;
                }
            }
            LOG_INFO("bake-map: gates — one map deep on the continent "
                     "ground ({:.1f} s, {} node(s) off the continent): {} "
                     "gate(s) against {} at 3 km, {} matched within 60 m "
                     "(place {:.1f} m apart, level {:.2f} m apart on "
                     "average, worst {:.2f}){}",
                     seconds, outside, deepGates.size(), gates.size(),
                     matched, matched ? sumPlace / matched : 0.0,
                     matched ? sumLevel / matched : 0.0, worstLevel, lone);
            f32 total = 0.0f;
            std::string text;
            for (const LineLake& lake : deepLakes) {
                total += lake.to - lake.from + 8.0f;
                char buf[96];
                std::snprintf(buf, sizeof(buf), " | %.0f..%.0f at %.1f m",
                              lake.from, lake.to, lake.level);
                text += buf;
            }
            LOG_INFO("bake-map: lakes on the line, one map deep: {} "
                     "stretch(es), {:.0f} m of the line{}",
                     deepLakes.size(), total, text);
        }
    }
    // Lakes on the line: what the line's hydrology floods there, and
    // what each map publishes just inside its own side.
    vector<LineLake> mapLakes[2];
    for (u32 m = 0; m < 2; ++m) {
        const i32 mx = m == 0 ? args.mapX : args.pairX;
        const i32 mz = m == 0 ? args.mapZ : args.pairZ;
        const i32 ox = m == 0 ? args.pairX : args.mapX;
        const i32 oz = m == 0 ? args.pairZ : args.mapZ;
        const bool high = vertical ? mx > ox : mz > oz;
        const f32 inside = lineAt + (high ? 4.0f : -4.0f);
        vector<render::terraingen::Lake> lakes;
        for (i32 k = 0; k < tilesPerSide; ++k) {
            const i32 edge = high ? 0 : tilesPerSide - 1;
            char stem[64];
            std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u.twb",
                          mx * tilesPerSide + (vertical ? edge : k),
                          mz * tilesPerSide + (vertical ? k : edge),
                          render::terraingen::kTileBakeVersion);
            vector<render::terraingen::River> rivers;
            game::readWaterFile(game::mapCacheDir(ctx.cacheDir, mx, mz) / stem,
                                lakes, rivers);
        }
        lakeStretches(alongMin, alongMin + mapSize,
                      [&](f32 along) {
                          for (const auto& lake : lakes) {
                              if (lake.covers(vertical ? inside : along,
                                              vertical ? along : inside)) {
                                  return lake.level;
                              }
                          }
                          return std::numeric_limits<f32>::quiet_NaN();
                      },
                      mapLakes[m]);
    }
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
    listLakes("line:", lineLakes);
    listLakes("first map:", mapLakes[0]);
    listLakes("second map:", mapLakes[1]);
    {
        // Where the two maps both publish a lake: do they agree on it?
        f32 shared = 0.0f, lone = 0.0f, worst = 0.0f;
        for (f32 a = alongMin; a < alongMin + mapSize; a += 8.0f) {
            const auto levelAt = [&](const vector<LineLake>& list) {
                for (const LineLake& lake : list) {
                    if (a >= lake.from && a <= lake.to) {
                        return lake.level;
                    }
                }
                return std::numeric_limits<f32>::quiet_NaN();
            };
            const f32 la = levelAt(mapLakes[0]);
            const f32 lb = levelAt(mapLakes[1]);
            if (!std::isnan(la) && !std::isnan(lb)) {
                shared += 8.0f;
                worst = glm::max(worst, std::abs(la - lb));
            } else if (!std::isnan(la) || !std::isnan(lb)) {
                lone += 8.0f;
            }
        }
        LOG_INFO("bake-map: lakes on the line — both maps {:.0f} m (worst "
                 "level gap {:.2f} m), one map only {:.0f} m",
                 shared, worst, lone);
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
        u32 within64 = 0, pathPoints = 0;
        for (const auto& v : villages) {
            nearVillage = glm::min(
                nearVillage,
                std::abs((vertical ? v.x : v.z) - lineAt) - v.radius);
        }
        for (const auto& path : paths) {
            for (const Vec3& pt : path.points) {
                const f32 d = std::abs((vertical ? pt.x : pt.z) - lineAt);
                nearPath = glm::min(nearPath, d);
                within64 += d < 64.0f;
                ++pathPoints;
            }
        }
        LOG_INFO("bake-map: line keep-out, {} map — {} village(s), the "
                 "nearest footprint {:.0f} m from the line; {} path(s), the "
                 "nearest point {:.0f} m from the line, {} of {} points "
                 "within 64 m",
                 m == 0 ? "first" : "second", villages.size(), nearVillage,
                 paths.size(), nearPath, within64, pathPoints);
    }
    // The other way round: published crossings no gate answers.
    for (u32 m = 0; m < 2; ++m) {
        u32 lone = 0;
        f32 widest = 0.0f;
        f32 last = -1.0e9f;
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
        LOG_INFO("bake-map: gates — {} map: {} published crossing(s) "
                 "with no gate within 120 m (widest half {:.1f} m)",
                 m == 0 ? "first" : "second", lone, widest);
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
