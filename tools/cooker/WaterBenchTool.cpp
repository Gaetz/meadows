#include "WaterBenchTool.hpp"

#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <string>

#include <glm/glm.hpp>
#include <stb_image_write.h>

#include "WaterReplayTool.hpp"
#include "data/forms/LandscapeForms.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/core/Log.hpp"
#include "engine/terrain/TerrainNoise.hpp"
#include "engine/terrain/WaterSim.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"
#include "engine/terrain/generation/WaterSolve.hpp"
#include "game/AllForms.hpp"
#include "game/MapBaker.hpp"
#include "game/MapView.hpp"
#include "game/TerrainGenTuning.hpp"

namespace cooker {

namespace {

using render::terrain::WaterSimParams;
using render::terrain::WaterSimSnapshot;
using render::terrain::WaterSimState;
using render::terraingen::GridSpec;
using render::terraingen::TileBakeParams;

// What the PLAYER sees of the brooks: the published (hysteretic)
// snapshot over the brook cells, not the raw film.
void printPublishedBrooks(WaterSimState& state, const WaterSimParams& params,
                          const char* label) {
    if (state.brookMask.size() != state.spec.cells()) {
        return;
    }
    WaterSimSnapshot snap;
    render::terrain::extractSnapshot(state, params, snap);
    u32 cells = 0;
    u32 shown = 0;
    f64 sum = 0.0;
    for (size_t i = 0; i < state.spec.cells(); ++i) {
        if (state.brookMask[i] == 0) {
            continue;
        }
        ++cells;
        if (i < snap.depth.size() && snap.depth[i] > 0.0f) {
            ++shown;
            sum += snap.depth[i];
        }
    }
    if (cells > 0) {
        LOG_INFO("water-bench [{}]: brook cells {} | published {:.1f} % | "
                 "published mean depth {:.1f} mm",
                 label, cells,
                 100.0f * static_cast<f32>(shown) / static_cast<f32>(cells),
                 shown > 0 ? 1000.0 * sum / shown : 0.0);
    }
}

// The sim's sheet against each baked lake of the window: per zone of
// the lake's bbox (within two mask texels of its x edges, of its z
// edges, the rest), how the covered cells stand against the baked
// level. A handover from the baked sheet to the sim shows every cell
// that is not "at level".
void printLakes(const WaterSimState& state, const WaterSimParams& params,
                const render::WaterBodies& bodies, const char* label,
                const std::string& pngPath) {
    const GridSpec& spec = state.spec;
    // The judgment map of the handover: covered cells by bucket
    // (green at level, yellow 5-50 cm low, orange 0.5-2 m, red > 2 m,
    // white dry, grey ground above), pins darkened; uncovered wet
    // cells blue.
    constexpr u32 kZoom = 3;
    const u32 side = spec.n * kZoom;
    vector<u8> pixels(pngPath.empty() ? 0 : size_t { side } * side * 3, 0);
    const auto paint = [&](u32 col, u32 row, u8 red, u8 green, u8 blue) {
        if (pixels.empty()) {
            return;
        }
        for (u32 dz = 0; dz < kZoom; ++dz) {
            for (u32 dx = 0; dx < kZoom; ++dx) {
                const size_t at = (size_t { row * kZoom + dz } * side +
                                   col * kZoom + dx) * 3;
                pixels[at] = red;
                pixels[at + 1] = green;
                pixels[at + 2] = blue;
            }
        }
    };
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 0; col < spec.n; ++col) {
            const size_t i = static_cast<size_t>(row) * spec.n + col;
            if (state.depth[i] > params.dryThreshold) {
                paint(col, row, 30, 60, 200);
            } else {
                const u8 shade = static_cast<u8>(glm::clamp(
                    (state.terrain[i] - 540.0f) * 2.0f, 20.0f, 120.0f));
                paint(col, row, shade, shade, shade);
            }
        }
    }
    const f32 texel = spec.texelSize;
    const f32 maxX = spec.originX + static_cast<f32>(spec.n - 1) * texel;
    const f32 maxZ = spec.originZ + static_cast<f32>(spec.n - 1) * texel;
    for (const render::LakeSurface& lake : bodies.lakes) {
        if (lake.mask.empty() || lake.maxX < spec.originX ||
            lake.minX > maxX || lake.maxZ < spec.originZ ||
            lake.minZ > maxZ) {
            continue;
        }
        // Buckets: at level, 5-50 cm low, 0.5-2 m low, > 2 m low, high,
        // dry over submerged ground, ground above the level.
        struct Zone {
            u32 cells { 0 };
            u32 pinned { 0 };
            u32 bucket[7] {};
        };
        Zone zones[3]; // x edges, z edges, interior
        const f32 band = 2.0f * lake.maskTexel;
        for (u32 row = 0; row < spec.n; ++row) {
            for (u32 col = 0; col < spec.n; ++col) {
                const f32 x = spec.x(col);
                const f32 z = spec.z(row);
                if (!lake.covers(x, z)) {
                    continue;
                }
                const size_t i = static_cast<size_t>(row) * spec.n + col;
                const bool xEdge =
                    x - lake.minX < band || lake.maxX - x < band;
                const bool zEdge =
                    z - lake.minZ < band || lake.maxZ - z < band;
                Zone& zone = zones[xEdge ? 0 : zEdge ? 1 : 2];
                ++zone.cells;
                if (state.pinned[i] >
                    render::terrain::kWaterInfoDry + 1.0f) {
                    ++zone.pinned;
                }
                const f32 ground = state.terrain[i];
                const f32 depth = state.depth[i];
                u32 bucket = 6;
                if (ground >= lake.level - 0.02f) {
                    bucket = 6;
                } else if (depth <= params.dryThreshold) {
                    bucket = 5;
                } else {
                    const f32 low = lake.level - (ground + depth);
                    bucket = low < -0.05f  ? 4
                             : low < 0.05f ? 0
                             : low < 0.5f  ? 1
                             : low < 2.0f  ? 2
                                           : 3;
                }
                ++zone.bucket[bucket];
                const u8 colors[7][3] = { { 40, 200, 60 },  { 240, 230, 40 },
                                          { 250, 140, 20 }, { 230, 30, 30 },
                                          { 200, 60, 220 }, { 255, 255, 255 },
                                          { 150, 150, 150 } };
                const bool pin = state.pinned[i] >
                                 render::terrain::kWaterInfoDry + 1.0f;
                paint(col, row,
                      static_cast<u8>(colors[bucket][0] / (pin ? 2 : 1)),
                      static_cast<u8>(colors[bucket][1] / (pin ? 2 : 1)),
                      static_cast<u8>(colors[bucket][2] / (pin ? 2 : 1)));
            }
        }
        // The basin the mask misses: cells under the level reached
        // from the covered ones over the window's ground. The pins
        // and the seed stop at the mask (the fringe walks 12 cells of
        // shallow ground only), so this is water the sim has to pour
        // in from the core at the weir rate.
        u32 missed = 0;
        f32 missedDeepest = 0.0f;
        // By distance to the mask (sim cells): 1-2, 3-4, 5-8, 9-16, 17+.
        u32 ringCells[5] {};
        f64 ringDepth[5] {};
        {
            vector<u8> seen(spec.cells(), 0);
            vector<u16> dist(spec.cells(), 0);
            std::deque<u32> stack;
            for (u32 row = 0; row < spec.n; ++row) {
                for (u32 col = 0; col < spec.n; ++col) {
                    if (lake.covers(spec.x(col), spec.z(row))) {
                        const u32 i = row * spec.n + col;
                        seen[i] = 1;
                        stack.push_back(i);
                    }
                }
            }
            while (!stack.empty()) {
                const u32 i = stack.front();
                stack.pop_front();
                const i32 col = static_cast<i32>(i % spec.n);
                const i32 row = static_cast<i32>(i / spec.n);
                const i32 dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 },
                                         { 0, -1 } };
                for (const auto& d : dirs) {
                    const i32 nc = col + d[0];
                    const i32 nr = row + d[1];
                    if (nc < 0 || nr < 0 ||
                        nc >= static_cast<i32>(spec.n) ||
                        nr >= static_cast<i32>(spec.n)) {
                        continue;
                    }
                    const u32 j = static_cast<u32>(nr) * spec.n +
                                  static_cast<u32>(nc);
                    if (seen[j] ||
                        state.terrain[j] > lake.level - 0.5f) {
                        continue;
                    }
                    seen[j] = 1;
                    dist[j] = static_cast<u16>(dist[i] + 1);
                    stack.push_back(j);
                    ++missed;
                    missedDeepest = glm::max(
                        missedDeepest, lake.level - state.terrain[j]);
                    const u32 ring = dist[j] <= 2    ? 0
                                     : dist[j] <= 4  ? 1
                                     : dist[j] <= 8  ? 2
                                     : dist[j] <= 16 ? 3
                                                     : 4;
                    ++ringCells[ring];
                    ringDepth[ring] += lake.level - state.terrain[j];
                }
            }
        }
        LOG_INFO("water-bench [{}]: lake {:.1f} m — basin cells the mask "
                 "misses: {} ({:.2f} ha), deepest {:.1f} m under the level",
                 label, lake.level, missed,
                 static_cast<f32>(missed) * texel * texel / 10000.0f,
                 missedDeepest);
        LOG_INFO("water-bench [{}]:   by distance to the mask (cells, mean "
                 "depth m): 1-2 {} ({:.1f}) | 3-4 {} ({:.1f}) | 5-8 {} "
                 "({:.1f}) | 9-16 {} ({:.1f}) | 17+ {} ({:.1f})",
                 label, ringCells[0],
                 ringCells[0] ? ringDepth[0] / ringCells[0] : 0.0,
                 ringCells[1],
                 ringCells[1] ? ringDepth[1] / ringCells[1] : 0.0,
                 ringCells[2],
                 ringCells[2] ? ringDepth[2] / ringCells[2] : 0.0,
                 ringCells[3],
                 ringCells[3] ? ringDepth[3] / ringCells[3] : 0.0,
                 ringCells[4],
                 ringCells[4] ? ringDepth[4] / ringCells[4] : 0.0);
        LOG_INFO("water-bench [{}]: lake {:.1f} m, bbox ({:.0f}, {:.0f}) "
                 "-> ({:.0f}, {:.0f}), mask {} m",
                 label, lake.level, lake.minX, lake.minZ, lake.maxX,
                 lake.maxZ, lake.maskTexel);
        const char* names[3] = { "x edges", "z edges", "interior" };
        for (u32 k = 0; k < 3; ++k) {
            const Zone& zone = zones[k];
            if (zone.cells == 0) {
                continue;
            }
            LOG_INFO("water-bench [{}]:   {} — {} cells, {} pinned | at "
                     "level {} | low 5-50 cm {} | low 0.5-2 m {} | low > "
                     "2 m {} | high {} | dry {} | ground above {}",
                     label, names[k], zone.cells, zone.pinned,
                     zone.bucket[0], zone.bucket[1], zone.bucket[2],
                     zone.bucket[3], zone.bucket[4], zone.bucket[5],
                     zone.bucket[6]);
        }
    }
    if (!pixels.empty()) {
        stbi_write_png(pngPath.c_str(), static_cast<int>(side),
                       static_cast<int>(side), 3, pixels.data(),
                       static_cast<int>(side * 3));
    }
}

} // namespace

int waterBench(char** argv, int argc) {
    const std::filesystem::path gameDir = argv[2];
    const i32 mapX = std::atoi(argv[3]);
    const i32 mapZ = std::atoi(argv[4]);
    const f32 atX = static_cast<f32>(std::atof(argv[5]));
    const f32 atZ = static_cast<f32>(std::atof(argv[6]));
    u32 substeps = 3000; // 100 s of sim at dt 1/30
    f32 boost = -1.0f;   // < 0: the tuning form's value
    f32 pinHw = -1.0f;
    std::string probePath;
    std::string pngPrefix;
    for (int a = 7; a < argc; ++a) {
        const std::string arg = argv[a];
        if (arg == "--boost" && a + 1 < argc) {
            boost = static_cast<f32>(std::atof(argv[++a]));
        } else if (arg == "--pin" && a + 1 < argc) {
            pinHw = static_cast<f32>(std::atof(argv[++a]));
        } else if (arg == "--probe" && a + 1 < argc) {
            probePath = argv[++a];
        } else if (arg == "--png" && a + 1 < argc) {
            pngPrefix = argv[++a];
        } else {
            substeps = static_cast<u32>(std::atoi(argv[a]));
        }
    }

    // The game's data stack -> the game's bake params and sim tuning
    // (same resolution as landscape-report).
    const auto dataDir = gameDir / "data";
    data::FormTypeRegistry formTypes;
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
        LOG_ERROR("water-bench: no plugins under {} — wrong gameDir?",
                  dataDir.string());
        return 1;
    }
    data::FormDatabase forms;
    data::resolve(data::pointersOf(stack), formTypes, forms);
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);
    const TileBakeParams params = game::makeTerrainBakeParams(
        tuning, data::resolveTerrainGenTuning(forms), &forms);
    const auto cacheDir = gameDir / "terrain-cache" /
                          std::to_string(tuning.terrainSeed);
    render::terraingen::setMasterNetworkCacheDir(cacheDir);
    std::optional<game::MapView> view = game::loadMapView(
        params, mapX, mapZ, game::kMapTilesPerSide, cacheDir);
    if (!view || view->slicesLoaded == 0 || !view->sandbox) {
        LOG_ERROR("water-bench: cannot read the baked map ({}, {}) under {} "
                  "— run landscape-report first",
                  mapX, mapZ, cacheDir.string());
        return 1;
    }

    // The sim's tuning, as the game resolves it from the form.
    WaterSimParams simParams;
    simParams.rainRate = tuning.waterSimRainRate;
    simParams.reservoirOutflow = tuning.waterSimReservoirOutflow;
    simParams.bakedDischargeBoost =
        boost >= 0.0f ? boost : tuning.waterSimBakedDischargeBoost;
    simParams.seaLevel = params.macro.seaLevel;
    if (pinHw < 0.0f) {
        pinHw = tuning.waterSimPinRiverHalfWidth;
    }
    const f32 texel = tuning.waterSimTexel;
    const f32 span = tuning.waterSimSpan;
    GridSpec spec;
    spec.texelSize = texel;
    spec.n = static_cast<u32>(span / texel) + 1;
    spec.originX = std::floor((atX - span * 0.5f) / texel) * texel;
    spec.originZ = std::floor((atZ - span * 0.5f) / texel) * texel;
    const f32 maxX =
        spec.originX + static_cast<f32>(spec.n - 1) * spec.texelSize;
    const f32 maxZ =
        spec.originZ + static_cast<f32>(spec.n - 1) * spec.texelSize;

    // Boundary inflow: the master network at the rect, then the baked
    // ribbons' entries, heads and distributed runoff (the game's
    // pre-roll recipe, WaterSimControl::simMaybeEnter).
    render::terraingen::ProceduralControlParams cp = params.controls;
    cp.seed = params.worldSeed;
    render::terraingen::MasterNetworkParams net = params.network;
    net.seaLevel = params.macro.seaLevel;
    net.mapGrid = view->sandbox->grid;
    render::terraingen::WaterSolveParams solveParams = params.waterSolve;
    solveParams.seaLevel = params.macro.seaLevel;
    vector<render::terraingen::WaterSource> sources =
        render::terraingen::masterBoundarySources(
            render::terraingen::ProceduralControls { cp }, params.macro,
            net, solveParams, spec.originX, spec.originZ, maxX, maxZ);
    const size_t masterCount = sources.size();
    const auto baked = render::terrain::entrySourcesFromBodies(
        view->bodies, spec, sources, simParams, pinHw);
    sources.insert(sources.end(), baked.begin(), baked.end());
    f64 masterQ = 0.0;
    f64 bakedQ = 0.0;
    for (size_t i = 0; i < sources.size(); ++i) {
        (i < masterCount ? masterQ : bakedQ) += sources[i].discharge;
    }
    for (size_t i = 0; i < sources.size(); ++i) {
        LOG_INFO("water-bench: source {} ({:.0f}, {:.0f}) {:.2f} m3/s",
                 i < masterCount ? "master" : "baked", sources[i].x,
                 sources[i].z, sources[i].discharge);
    }
    LOG_INFO("water-bench: map ({}, {}) at ({:.0f}, {:.0f}) — window {}x{} "
             "at {} m, origin ({:.0f}, {:.0f}); pin >= {:.1f} m; boost "
             "x{:.2f}; sources: {} master ({:.1f} m3/s) + {} baked "
             "({:.1f} m3/s)",
             mapX, mapZ, atX, atZ, spec.n, spec.n, texel, spec.originX,
             spec.originZ, pinHw, simParams.bakedDischargeBoost,
             masterCount, masterQ, baked.size(), bakedQ);

    const render::TerrainParams& tp = view->tp;
    const auto heightFn = [&tp](f32 x, f32 z) {
        return render::terrain::height(tp, x, z);
    };
    WaterSimState state =
        render::terrain::preRollWindow(spec, heightFn, simParams, sources);
    render::terrain::pinLakes(state, view->bodies);
    render::terrain::pinRivers(state, view->bodies, pinHw);
    render::terrain::stepWindow(state, simParams, sources, 450);

    printStats("entry", stats(state, simParams));
    printPublishedBrooks(state, simParams, "entry");
    printLakes(state, simParams, view->bodies, "entry",
               pngPrefix.empty() ? "" : pngPrefix + "-lakes-entry.png");
    if (!pngPrefix.empty()) {
        renderMap(state, simParams, pngPrefix + "-entry.png");
    }
    if (!probePath.empty()) {
        printProbe(state, simParams, probePath, "entry");
    }
    if (substeps > 0) {
        render::terrain::stepWindow(state, simParams, sources, substeps);
        const std::string label =
            "t+" + std::to_string(substeps) + " substeps";
        printStats(label.c_str(), stats(state, simParams));
        printPublishedBrooks(state, simParams, label.c_str());
        printLakes(state, simParams, view->bodies, label.c_str(),
                   pngPrefix.empty() ? "" : pngPrefix + "-lakes-t" +
                                                std::to_string(substeps) +
                                                ".png");
        if (!pngPrefix.empty()) {
            renderMap(state, simParams,
                      pngPrefix + "-t" + std::to_string(substeps) + ".png");
        }
        if (!probePath.empty()) {
            printProbe(state, simParams, probePath, label.c_str());
        }
    }
    return 0;
}

} // namespace cooker
