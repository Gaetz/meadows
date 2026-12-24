#include "ScatterBenchTool.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>

#include <glm/glm.hpp>

#include "data/forms/LandscapeForms.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "engine/core/Log.hpp"
#include "engine/render/landscape/GrassSystem.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "engine/terrain/TerrainNoise.hpp"
#include "engine/terrain/WaterBodies.hpp"
#include "game/AllForms.hpp"
#include "game/MapBaker.hpp"
#include "game/MapView.hpp"
#include "game/TerrainGenTuning.hpp"
#include "world/terrain/BiomeMapBuilder.hpp"
#include "world/terrain/GrassFloraBuilder.hpp"
#include "world/terrain/TreeFloraBuilder.hpp"

namespace cooker {

namespace {

using Clock = std::chrono::steady_clock;

f64 msSince(Clock::time_point t0) {
    return std::chrono::duration<f64, std::milli>(Clock::now() - t0).count();
}

const char* familyName(size_t i) {
    static const char* const kNames[] = { "tree",  "rock", "bush", "debris",
                                          "plant", "mass", "pebble" };
    return i < 7 ? kNames[i] : "?";
}

} // namespace

int scatterBench(char** argv, int argc) {
    const std::filesystem::path gameDir = argv[2];
    const i32 mapX = std::atoi(argv[3]);
    const i32 mapZ = std::atoi(argv[4]);
    const f32 atX = static_cast<f32>(std::atof(argv[5]));
    const f32 atZ = static_cast<f32>(std::atof(argv[6]));
    i32 radius = 4;
    bool grass = false;
    for (int a = 7; a < argc; ++a) {
        if (std::string(argv[a]) == "--grass") {
            grass = true;
        } else {
            radius = std::atoi(argv[a]);
        }
    }

    // The game's data stack: forms, assets, tuning, bake params.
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
        LOG_ERROR("scatter-bench: no plugins under {} — wrong gameDir?",
                  dataDir.string());
        return 1;
    }
    data::FormDatabase forms;
    data::resolve(data::pointersOf(stack), formTypes, forms);
    assets::AssetDatabase assetDb;
    for (const data::Plugin& plugin : stack.plugins) {
        for (const data::AssetEntry& entry : plugin.assets) {
            assetDb.add(entry.id, plugin.baseDir, entry.path);
        }
    }
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);
    const render::terraingen::TileBakeParams params =
        game::makeTerrainBakeParams(
            tuning, data::resolveTerrainGenTuning(forms), &forms);
    const auto cacheDir = gameDir / "terrain-cache" /
                          std::to_string(tuning.terrainSeed);
    render::terraingen::setMasterNetworkCacheDir(cacheDir);
    std::optional<game::MapView> view = game::loadMapView(
        params, mapX, mapZ, game::kMapTilesPerSide, cacheDir);
    if (!view || view->slicesLoaded == 0 || !view->sandbox) {
        LOG_ERROR("scatter-bench: cannot read the baked map ({}, {}) under "
                  "{} — run landscape-report first",
                  mapX, mapZ, cacheDir.string());
        return 1;
    }
    // The scatter's terrain params as the scene wires them (base, water,
    // biome table, the gates' lines) — applyTuning needs a renderer, so
    // the shape fields that gate the rules are set here by hand.
    render::TerrainParams tp = view->tp;
    tp.biomes = world::buildBiomeSet(forms, assetDb);
    tp.seaLevel = tuning.seaLevel;
    tp.snowLine = tuning.sandboxSnowLine;
    tp.treeLineFactor = tuning.treeLineFactor;
    using Veg = render::VegetationSystem;
    tp.treeFlora =
        world::buildTreeCast(forms, Veg::kBroadleafVariants,
                             Veg::kTreeVariants - Veg::kBroadleafVariants,
                             Veg::kBushVariants)
            .flora;
    tp.treeScaleMin = tuning.treeScaleMin;
    tp.treeScaleMax = tuning.treeScaleMax;
    tp.outcropDensity = tuning.outcrops ? tuning.outcropDensity : 0.0f;
    tp.outcropScaleMin = tuning.outcropScaleMin;
    tp.outcropScaleMax = tuning.outcropScaleMax;

    constexpr f32 kChunk = render::TerrainSystem::kChunkSize;
    const i32 ccx = static_cast<i32>(std::floor(atX / kChunk));
    const i32 ccz = static_cast<i32>(std::floor(atZ / kChunk));
    const f32 minX = static_cast<f32>(ccx - radius) * kChunk;
    const f32 minZ = static_cast<f32>(ccz - radius) * kChunk;
    const f32 span = static_cast<f32>(2 * radius + 1) * kChunk;
    LOG_INFO("scatter-bench: map ({}, {}) at ({:.0f}, {:.0f}) — {}x{} chunks "
             "of {:.0f} m from ({:.0f}, {:.0f}); biomes {} (table {}), "
             "water {} lakes + {} rivers, tree line {:.0f} m",
             mapX, mapZ, atX, atZ, 2 * radius + 1, 2 * radius + 1, kChunk,
             minX, minZ, tp.biomes ? "yes" : "no",
             tp.biomes ? tp.biomes->table.size() : 0,
             tp.water ? tp.water->lakes.size() : 0,
             tp.water ? tp.water->rivers.size() : 0,
             render::terrain::treeLine(tp));

    // Unit costs of the queries the rules call, at random points of the
    // square (the same points for every query).
    {
        constexpr u32 kSamples = 20000;
        vector<f32> xs(kSamples), zs(kSamples), hs(kSamples);
        vector<Vec3> ns(kSamples);
        u32 s = 0x9e3779b9u;
        const auto next = [&] {
            s = s * 1664525u + 1013904223u;
            return static_cast<f32>(s >> 8) / 16777216.0f;
        };
        for (u32 i = 0; i < kSamples; ++i) {
            xs[i] = minX + next() * span;
            zs[i] = minZ + next() * span;
        }
        f64 sink = 0.0;
        auto t0 = Clock::now();
        for (u32 i = 0; i < kSamples; ++i) {
            hs[i] = render::terrain::height(tp, xs[i], zs[i]);
        }
        const f64 heightUs = msSince(t0) * 1000.0 / kSamples;
        t0 = Clock::now();
        for (u32 i = 0; i < kSamples; ++i) {
            ns[i] = render::terrain::normal(tp, xs[i], zs[i]);
        }
        const f64 normalUs = msSince(t0) * 1000.0 / kSamples;
        t0 = Clock::now();
        for (u32 i = 0; i < kSamples; ++i) {
            sink += render::terrain::regionFieldsAt(tp, xs[i], zs[i]).rockiness;
        }
        const f64 fieldsUs = msSince(t0) * 1000.0 / kSamples;
        t0 = Clock::now();
        for (u32 i = 0; i < kSamples; ++i) {
            sink += render::terrain::materialWeightsAt(tp, xs[i], zs[i], hs[i],
                                                       ns[i])
                        .grass;
        }
        const f64 weightsUs = msSince(t0) * 1000.0 / kSamples;
        t0 = Clock::now();
        for (u32 i = 0; i < kSamples; ++i) {
            sink += render::forestAt(tp, xs[i], zs[i]);
        }
        const f64 forestUs = msSince(t0) * 1000.0 / kSamples;
        t0 = Clock::now();
        for (u32 i = 0; i < kSamples; ++i) {
            sink += static_cast<f64>(
                render::terrain::grassZoneAt(xs[i], zs[i]).variantA);
        }
        const f64 zoneUs = msSince(t0) * 1000.0 / kSamples;
        const render::terrain::WaterBodiesSubset subset =
            tp.water ? render::terrain::waterBodiesInRect(
                           *tp.water, minX - 8.0f, minZ - 8.0f,
                           minX + span + 8.0f, minZ + span + 8.0f)
                     : render::terrain::WaterBodiesSubset {};
        t0 = Clock::now();
        for (u32 i = 0; i < kSamples; ++i) {
            sink += render::terrain::underLocalWater(tp, subset, xs[i], zs[i],
                                                     hs[i], 0.3f)
                        ? 1.0
                        : 0.0;
        }
        const f64 waterUs = msSince(t0) * 1000.0 / kSamples;
        LOG_INFO("scatter-bench: unit costs (us/call, {} pts): height {:.2f} "
                 "| normal {:.2f} | regionFieldsAt {:.2f} | materialWeightsAt "
                 "{:.2f} | forestAt {:.2f} | grassZoneAt {:.2f} | "
                 "underLocalWater (square subset of {} bodies) {:.2f} "
                 "[sink {:.0f}]",
                 kSamples, heightUs, normalUs, fieldsUs, weightsUs, forestUs,
                 zoneUs, subset.lakes.size() + subset.rivers.size(), waterUs,
                 sink);
    }

    if (grass) {
        // The grass job: the scatter tuning as the scene wires it from
        // the record (RenderTuningIo's grass lanes; the synced render
        // knobs keep their defaults).
        render::GrassScatterTuning gt;
        gt.spacing = tuning.grassSpacing;
        gt.turfSpacing = tuning.grassTurfSpacing;
        gt.flora = world::buildGrassFlora(forms);
        gt.patchBroadScale = tuning.grassPatchBroadScale;
        gt.patchDetailScale = tuning.grassPatchDetailScale;
        gt.patchThresholdLo = tuning.grassPatchThresholdLo;
        gt.patchThresholdHi = tuning.grassPatchThresholdHi;
        gt.presenceLo = tuning.grassPresenceLo;
        gt.presenceHi = tuning.grassPresenceHi;
        gt.materialCutoff = tuning.grassMaterialCutoff;
        gt.coarseTint = tuning.grassCoarseTint;
        render::GrassTiming gtiming {};
        vector<f64> ms;
        u64 blades = 0;
        // What each species' tufts measure: the height of the longest blade,
        // standing straight (grass.vert's own lean lowers it a little).
        array<vector<f32>, render::kGrassSpeciesCount> heights;
        const auto tAll = Clock::now();
        for (i32 cz = ccz - radius; cz <= ccz + radius; ++cz) {
            for (i32 cx = ccx - radius; cx <= ccx + radius; ++cx) {
                const auto t0 = Clock::now();
                const auto tufts =
                    render::scatterGrass(tp, gt, cx, cz, &gtiming);
                ms.push_back(msSince(t0));
                blades += tufts.size();
                for (const auto& tuft : tufts) {
                    const u32 kind = static_cast<u32>(tuft.packed.w) & 15u;
                    heights[kind].push_back(tuft.root.w);
                }
            }
        }
        const f64 total = msSince(tAll);
        const f64 n = static_cast<f64>(ms.size());
        std::sort(ms.begin(), ms.end());
        LOG_INFO("scatter-bench: grass — {} chunks in {:.0f} ms — per chunk "
                 "avg {:.2f} / median {:.2f} / max {:.2f} ms, {} blades "
                 "({:.0f} per chunk); spacing {:.2f} m, {} cells per chunk",
                 ms.size(), total, total / n, ms[ms.size() / 2], ms.back(),
                 blades, static_cast<f64>(blades) / n, gt.spacing,
                 gtiming.cells / ms.size());
        LOG_INFO("scatter-bench: grass phases per chunk — lattice {:.2f} ms "
                 "({:.0f} corners) | cells {:.2f} ms ({:.0f} cells, {:.1f} % "
                 "in a patch, {:.1f} % grown) | blades {:.2f} ms ({:.0f} "
                 "candidates, {:.0f} blades) | sort {:.2f} ms",
                 gtiming.latticeMs / n, static_cast<f64>(gtiming.corners) / n,
                 gtiming.cellsMs / n, static_cast<f64>(gtiming.cells) / n,
                 100.0 * static_cast<f64>(gtiming.cellsInPatch) /
                     static_cast<f64>(gtiming.cells),
                 100.0 * static_cast<f64>(gtiming.cellsGrown) /
                     static_cast<f64>(gtiming.cells),
                 gtiming.bladesMs / n, static_cast<f64>(gtiming.candidates) / n,
                 static_cast<f64>(gtiming.blades) / n, gtiming.sortMs / n);
        for (size_t i = 0; i < gt.flora->species.size(); ++i) {
            vector<f32>& of = heights[i];
            if (of.empty()) {
                continue;
            }
            std::sort(of.begin(), of.end());
            LOG_INFO("scatter-bench: grass heights — species {} ({}): {:.0f} % "
                     "of the tufts; half above {:.0f} cm, a tenth above {:.0f} "
                     "cm, tallest {:.0f} cm",
                     i,
                     gt.flora->species[i].tier == render::GrassTier::Turf
                         ? "turf"
                         : "tall",
                     100.0 * static_cast<f64>(of.size()) /
                         static_cast<f64>(blades),
                     of[of.size() / 2] * 100.0f, of[of.size() * 9 / 10] * 100.0f,
                     of.back() * 100.0f);
        }
        return 0;
    }

    // The chunks, timed as the worker job runs them.
    render::ScatterTiming timing {};
    vector<f64> chunkMs;
    u64 instances = 0;
    // Trees by storey (below 0.45 of the tree line, to 0.7, above):
    // broadleaves, then conifers.
    array<array<u64, 2>, 3> storeys {};
    const auto tAll = Clock::now();
    for (i32 cz = ccz - radius; cz <= ccz + radius; ++cz) {
        for (i32 cx = ccx - radius; cx <= ccx + radius; ++cx) {
            const auto t0 = Clock::now();
            const render::VegetationSystem::VariantBuckets buckets =
                render::scatterProps(tp, cx, cz, 880.0f, &timing);
            chunkMs.push_back(msSince(t0));
            for (const auto& bucket : buckets) {
                instances += bucket.size();
            }
            for (u32 v = 0; v < Veg::kTreeVariants; ++v) {
                for (const auto& tree : buckets[v]) {
                    const f32 high = tree.positionScale.y /
                                     render::terrain::treeLine(tp);
                    auto& storey = storeys[high < 0.45f  ? 0
                                           : high < 0.7f ? 1
                                                         : 2];
                    ++storey[v < Veg::kBroadleafVariants ? 0 : 1];
                }
            }
        }
    }
    const f64 totalMs = msSince(tAll);
    const f64 chunks = static_cast<f64>(chunkMs.size());
    std::sort(chunkMs.begin(), chunkMs.end());
    LOG_INFO("scatter-bench: {} chunks in {:.0f} ms — per chunk avg {:.2f} / "
             "median {:.2f} / max {:.2f} ms (timing probes on), {} instances "
             "({:.0f} per chunk)",
             chunkMs.size(), totalMs, totalMs / chunks,
             chunkMs[chunkMs.size() / 2], chunkMs.back(), instances,
             static_cast<f64>(instances) / chunks);
    for (size_t f = 0; f < 7; ++f) {
        const render::ScatterTiming::Row& row = timing.rows[f];
        if (row.candidates == 0 && row.skipped == 0) {
            continue;
        }
        LOG_INFO("scatter-bench:   {:<7} skipped {:>3} chunks | candidates "
                 "{:>6.0f}/chunk | past "
                 "gates {:>5.1f} % | accepted {:>6.1f}/chunk | ground "
                 "{:>5.2f} ms | water {:>5.2f} ms | accept {:>5.2f} ms per "
                 "chunk ({:.1f} us per accept call)",
                 familyName(f), row.skipped,
                 static_cast<f64>(row.candidates) / chunks,
                 row.candidates > 0 ? 100.0 * static_cast<f64>(row.gated) /
                                          static_cast<f64>(row.candidates)
                                    : 0.0,
                 static_cast<f64>(row.accepted) / chunks, row.groundMs / chunks,
                 row.waterMs / chunks, row.acceptMs / chunks,
                 row.gated > 0 ? 1000.0 * row.acceptMs /
                                     static_cast<f64>(row.gated)
                               : 0.0);
    }
    LOG_INFO("scatter-bench: trees, broadleaf + conifer — low {} + {}, mixed "
             "storey {} + {}, high {} + {}",
             storeys[0][0], storeys[0][1], storeys[1][0], storeys[1][1],
             storeys[2][0], storeys[2][1]);
    return 0;
}

} // namespace cooker
