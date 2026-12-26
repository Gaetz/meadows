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
#include "engine/render/landscape/CliffDressing.hpp"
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
    bool cliffs = false;
    bool slopeRocks = false;
    for (int a = 7; a < argc; ++a) {
        if (std::string(argv[a]) == "--grass") {
            grass = true;
        } else if (std::string(argv[a]) == "--cliffs") {
            cliffs = true;
        } else if (std::string(argv[a]) == "--slope-rocks") {
            slopeRocks = true;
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
    tp.slopeRocks = tuning.slopeRocks;
    tp.slopeRockSizeMin = tuning.slopeRockSizeMin;
    tp.slopeRockSizeMax = tuning.slopeRockSizeMax;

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

    if (slopeRocks) {
        // The rocks lying about the slopes, by setting: how many to a
        // hectare of slope, how wide, and where the most lie.
        using F = Veg::PropFamily;
        const auto& family = Veg::familyTraits(F::Rock);
        const auto rocksOf = [&](const Veg::VariantBuckets& buckets) {
            u32 all = 0;
            for (u32 v = family.first; v < family.end(); ++v) {
                all += static_cast<u32>(buckets[v].size());
            }
            return all;
        };
        u32 sloping = 0;
        u32 probes = 0;
        for (f32 z = minZ + 2.0f; z < minZ + span; z += 4.0f) {
            for (f32 x = minX + 2.0f; x < minX + span; x += 4.0f) {
                const f32 slope = 1.0f - render::terrain::normal(tp, x, z).y;
                ++probes;
                sloping += slope >= 0.05f &&
                                   slope <= render::terrain::kWalkableSlope
                               ? 1u
                               : 0u;
            }
        }
        const f32 hectares = static_cast<f32>(sloping) * 16.0f / 10000.0f;
        LOG_INFO("slope rocks: {:.1f} ha of slope (18 to 50 degrees), {:.0f} "
                 "% of the ground",
                 hectares, 100.0f * static_cast<f32>(sloping) /
                               static_cast<f32>(probes));
        for (const f32 share : { tuning.slopeRocks, 0.6f, 1.0f }) {
            render::TerrainParams without = tp;
            without.slopeRocks = 0.0f;
            render::TerrainParams with = tp;
            with.slopeRocks = share;
            u32 placed = 0;
            u32 most = 0;
            Vec2 mostAt { 0.0f };
            vector<f32> widths;
            for (i32 cz = ccz - radius; cz <= ccz + radius; ++cz) {
                for (i32 cx = ccx - radius; cx <= ccx + radius; ++cx) {
                    const auto before = render::scatterProps(without, cx, cz);
                    const auto after = render::scatterProps(with, cx, cz);
                    const u32 here = rocksOf(after) - rocksOf(before);
                    placed += here;
                    if (here > most) {
                        most = here;
                        mostAt = Vec2 { static_cast<f32>(cx) + 0.5f,
                                        static_cast<f32>(cz) + 0.5f } *
                                 kChunk;
                    }
                    for (u32 v = family.first; v < family.end(); ++v) {
                        for (size_t i = before[v].size(); i < after[v].size();
                             ++i) {
                            widths.push_back(after[v][i].positionScale.w * 1.5f);
                        }
                    }
                }
            }
            std::sort(widths.begin(), widths.end());
            const auto at = [&](f32 part) {
                return widths.empty()
                           ? 0.0f
                           : widths[static_cast<size_t>(
                                 part * static_cast<f32>(widths.size() - 1))];
            };
            LOG_INFO("slope rocks: share {:.2f}: {} placed, {:.1f} a hectare "
                     "of slope; width median {:.1f} m, a tenth over {:.1f} m; "
                     "most in a chunk {} at ({:.0f}, {:.0f})",
                     share, placed,
                     static_cast<f32>(placed) / std::max(hectares, 0.01f),
                     at(0.5f), at(0.9f), most, mostAt.x, mostAt.y);
        }
        return 0;
    }

    if (cliffs) {
        // One tile of far cliff against the blocks it stands for: how far
        // the forms a cliff takes with distance are from one another.
        const auto tileOf = [](f32 v) {
            return static_cast<i32>(
                std::floor(v / Veg::kFarCliffTile));
        };
        const i32 tx = tileOf(atX);
        const i32 tz = tileOf(atZ);
        const f32 x0 = static_cast<f32>(tx) * Veg::kFarCliffTile;
        const f32 z0 = static_cast<f32>(tz) * Veg::kFarCliffTile;
        constexpr f32 kCell = 2.0f;
        constexpr f32 kNone = -1.0e9f;
        const i32 n = static_cast<i32>(Veg::kFarCliffTile / kCell);
        // The highest of a mesh over each cell, in the world.
        const auto draw = [&](vector<f32>& tops, const render::MeshData& mesh,
                              auto&& place) {
            for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                Vec3 w[3];
                for (u32 k = 0; k < 3; ++k) {
                    w[k] = place(mesh.vertices[mesh.indices[i + k]].position);
                }
                const f32 area = (w[1].x - w[0].x) * (w[2].z - w[0].z) -
                                 (w[1].z - w[0].z) * (w[2].x - w[0].x);
                if (std::abs(area) < 1e-4f) {
                    continue;
                }
                const auto cell = [&](f32 v) {
                    return glm::clamp(static_cast<i32>(std::floor(v / kCell)),
                                      0, n - 1);
                };
                const i32 c0 = cell(std::min({ w[0].x, w[1].x, w[2].x }));
                const i32 c1 = cell(std::max({ w[0].x, w[1].x, w[2].x }));
                const i32 r0 = cell(std::min({ w[0].z, w[1].z, w[2].z }));
                const i32 r1 = cell(std::max({ w[0].z, w[1].z, w[2].z }));
                for (i32 r = r0; r <= r1; ++r) {
                    for (i32 c = c0; c <= c1; ++c) {
                        const f32 px = (static_cast<f32>(c) + 0.5f) * kCell;
                        const f32 pz = (static_cast<f32>(r) + 0.5f) * kCell;
                        const f32 b1 = ((px - w[0].x) * (w[2].z - w[0].z) -
                                        (pz - w[0].z) * (w[2].x - w[0].x)) /
                                       area;
                        const f32 b2 = ((w[1].x - w[0].x) * (pz - w[0].z) -
                                        (w[1].z - w[0].z) * (px - w[0].x)) /
                                       area;
                        if (b1 < 0.0f || b2 < 0.0f || b1 + b2 > 1.0f) {
                            continue;
                        }
                        f32& top = tops[static_cast<size_t>(r * n + c)];
                        top = glm::max(top, w[0].y + b1 * (w[1].y - w[0].y) +
                                                b2 * (w[2].y - w[0].y));
                    }
                }
            }
        };
        const size_t cells = static_cast<size_t>(n) * static_cast<size_t>(n);
        vector<f32> full(cells, kNone);
        vector<f32> plain(cells, kNone);
        vector<f32> shell(cells, kNone);
        Veg::CliffLook look;
        u64 fullTriangles = 0;
        vector<Vec3> sizes;
        f32 hangingArea = 0.0f;
        u32 hangingBlocks = 0;
        u64 plainTriangles = 0;
        const i32 chunks = static_cast<i32>(Veg::kFarCliffTile / 64.0f);
        for (i32 cz = 0; cz < chunks; ++cz) {
            for (i32 cx = 0; cx < chunks; ++cx) {
                const auto built = Veg::buildChunkCliff(
                    tp, look, tx * chunks + cx, tz * chunks + cz);
                const Vec4 at = built.instance.positionScale;
                const f32 c = std::cos(built.instance.params.x);
                const f32 s = std::sin(built.instance.params.x);
                const auto place = [&](const Vec3& p) {
                    return Vec3 { at.x + p.x * c - p.z * s - x0, at.y + p.y,
                                  at.z + p.x * s + p.z * c - z0 };
                };
                draw(full, built.mesh, place);
                draw(plain, built.scales, place);
                fullTriangles += built.mesh.indices.size() / 3;
                sizes.insert(sizes.end(), built.sizes.begin(),
                             built.sizes.end());
                // What of an underside shows: the points of the lowest
                // faces that stand clear of the ground.
                for (size_t i = 0; i + 2 < built.mesh.indices.size(); i += 3) {
                    Vec3 w[3];
                    for (u32 k = 0; k < 3; ++k) {
                        w[k] = place(built.mesh.vertices
                                         [built.mesh.indices[i + k]].position);
                    }
                    const Vec3 cross = glm::cross(w[1] - w[0], w[2] - w[0]);
                    const f32 length = glm::length(cross);
                    if (length < 1e-4f || cross.y / length > -0.7f) {
                        continue;
                    }
                    constexpr i32 kSteps = 6;
                    u32 clear = 0;
                    u32 all = 0;
                    for (i32 u = 0; u <= kSteps; ++u) {
                        for (i32 v = 0; u + v <= kSteps; ++v) {
                            const Vec3 q =
                                w[0] + (w[1] - w[0]) * (f32(u) / kSteps) +
                                (w[2] - w[0]) * (f32(v) / kSteps);
                            const f32 air =
                                q.y - render::terrain::height(tp, x0 + q.x,
                                                              z0 + q.z);
                            ++all;
                            if (air <= 0.3f) {
                                continue;
                            }
                            // Another block close under it holds it.
                            const auto held = [&] {
                                for (size_t j = 0;
                                     j + 2 < built.mesh.indices.size();
                                     j += 3) {
                                    Vec3 r[3];
                                    for (u32 k = 0; k < 3; ++k) {
                                        r[k] = place(
                                            built.mesh
                                                .vertices[built.mesh
                                                              .indices[j + k]]
                                                .position);
                                    }
                                    const f32 d =
                                        (r[1].x - r[0].x) * (r[2].z - r[0].z) -
                                        (r[1].z - r[0].z) * (r[2].x - r[0].x);
                                    if (d > -1e-4f) {
                                        continue; // turned down
                                    }
                                    const f32 b1 =
                                        ((q.x - r[0].x) * (r[2].z - r[0].z) -
                                         (q.z - r[0].z) * (r[2].x - r[0].x)) /
                                        d;
                                    const f32 b2 =
                                        ((r[1].x - r[0].x) * (q.z - r[0].z) -
                                         (r[1].z - r[0].z) * (q.x - r[0].x)) /
                                        d;
                                    if (b1 < 0.0f || b2 < 0.0f ||
                                        b1 + b2 > 1.0f) {
                                        continue;
                                    }
                                    const f32 y = r[0].y +
                                                  b1 * (r[1].y - r[0].y) +
                                                  b2 * (r[2].y - r[0].y);
                                    // Its own top is far over it; one
                                    // near under, or just over, holds.
                                    if (y > q.y - 0.5f && y < q.y + 1.5f) {
                                        return true;
                                    }
                                }
                                return false;
                            }();
                            clear += held ? 0 : 1;
                        }
                    }
                    hangingArea += 0.5f * length * f32(clear) / f32(all);
                    hangingBlocks += clear * 10 > all ? 1 : 0;
                    if (std::getenv("HANGS") != nullptr && clear * 3 > all &&
                        0.5f * length > 12.0f) {
                        std::string line;
                        for (const Vec3& q : w) {
                            line += std::format(
                                " ({:.0f} {:.0f} {:.0f} air {:.1f})",
                                x0 + q.x, q.y, z0 + q.z,
                                q.y - render::terrain::height(tp, x0 + q.x,
                                                              z0 + q.z));
                        }
                        LOG_INFO("cliffs: hangs {:.0f} m2, normal.y {:.2f}:{}",
                                 0.5f * length, cross.y / length, line);
                    }
                }
                plainTriangles += built.scales.indices.size() / 3;
            }
        }
        {
            // What the dressing of the blocks adds to a chunk's scatter.
            f64 scatterMs = 0.0;
            f64 topsMs = 0.0;
            f64 dressMs = 0.0;
            f64 worst = 0.0;
            u32 stones = 0;
            u32 pebbles = 0;
            u32 grown = 0;
            u32 taken = 0;
            u32 rocky = 0;
            const auto count = [](const Veg::VariantBuckets& buckets,
                                  Veg::PropFamily family) {
                u32 all = 0;
                const auto& of = Veg::familyTraits(family);
                for (u32 v = of.first; v < of.end(); ++v) {
                    all += static_cast<u32>(buckets[v].size());
                }
                return all;
            };
            for (i32 cz = 0; cz < chunks; ++cz) {
                for (i32 cx = 0; cx < chunks; ++cx) {
                    const i32 x = tx * chunks + cx;
                    const i32 z = tz * chunks + cz;
                    const auto t0 = Clock::now();
                    auto buckets = render::scatterProps(tp, x, z);
                    scatterMs += msSince(t0);
                    const auto t1 = Clock::now();
                    const auto tops =
                        render::CliffTops::build(tp, look.blocks, x, z);
                    const f64 ms = msSince(t1);
                    topsMs += ms;
                    worst = std::max(worst, ms);
                    if (!tops) {
                        continue;
                    }
                    ++rocky;
                    const auto before = buckets;
                    const auto t2 = Clock::now();
                    render::dressCliffs(tp, *tops, x, z, 880.0f, buckets);
                    dressMs += msSince(t2);
                    using F = Veg::PropFamily;
                    stones += count(buckets, F::Rock);
                    pebbles += count(buckets, F::Pebble);
                    grown += count(buckets, F::Tree) + count(buckets, F::Bush);
                    taken += count(before, F::Tree) + count(before, F::Bush);
                }
            }
            LOG_INFO("cliffs: dressing, a chunk: scatter {:.1f} ms, tops "
                     "{:.1f} (worst {:.0f}), dressing {:.1f}; {} rocky chunks "
                     "of {}; in them {} stones, {} pebbles, {} trees and "
                     "shrubs (scattered {})",
                     scatterMs / (chunks * chunks), topsMs / (chunks * chunks),
                     worst, dressMs / std::max(rocky, 1u), rocky,
                     chunks * chunks, stones, pebbles, grown, taken);
        }
        // What is drawn far must be there near: chunk by chunk, the far
        // tile's blocks against the scales and the stones of the ring.
        {
            const auto far = Veg::buildFarCliffTile(tp, look.blocks, 1.0f, tx, tz);
            const auto areaOf = [](const render::MeshData& mesh, size_t from,
                                   size_t count) {
                f64 sum = 0.0;
                for (size_t i = from; i + 2 < from + count; i += 3) {
                    const Vec3 a = mesh.vertices[mesh.indices[i]].position;
                    const Vec3 b = mesh.vertices[mesh.indices[i + 1]].position;
                    const Vec3 c = mesh.vertices[mesh.indices[i + 2]].position;
                    sum += 0.5 * glm::length(glm::cross(b - a, c - a));
                }
                return sum;
            };
            u32 withRock = 0;
            vector<f32> overhang;
            u32 lost = 0;
            for (i32 cz = 0; cz < chunks; ++cz) {
                for (i32 cx = 0; cx < chunks; ++cx) {
                    const auto& part =
                        far.parts[static_cast<size_t>(cz * chunks + cx)];
                    if (part.count == 0) {
                        continue;
                    }
                    ++withRock;
                    f32 outside = 0.0f;
                    for (u32 k = part.first; k < part.first + part.count; ++k) {
                        const Vec3& p = far.mesh.vertices[far.mesh.indices[k]]
                                            .position;
                        const Vec2 lo { f32(cx) * 64.0f, f32(cz) * 64.0f };
                        outside = std::max(
                            { outside, lo.x - p.x, lo.y - p.z,
                              p.x - lo.x - 64.0f, p.z - lo.y - 64.0f });
                    }
                    overhang.push_back(outside);
                    vector<render::MeshData> made;
                    const auto near = Veg::buildChunkCliff(
                        tp, look, tx * chunks + cx, tz * chunks + cz);
                    Veg::buildChunkCliff(tp, look, tx * chunks + cx,
                                         tz * chunks + cz,
                                         { { .fractured = true } }, &made);
                    const f64 a = areaOf(far.mesh, part.first, part.count);
                    const f64 b = areaOf(near.scales, 0,
                                         near.scales.indices.size());
                    const f64 c = made.empty()
                                      ? 0.0
                                      : areaOf(made.front(), 0,
                                               made.front().indices.size());
                    if (b < 0.6 * a || c < 0.6 * a) {
                        ++lost;
                        LOG_INFO("cliffs: chunk {} {}: far {:.0f} m2, scales "
                                 "{:.0f}, stones {:.0f}",
                                 tx * chunks + cx, tz * chunks + cz, a, b, c);
                    }
                }
            }
            LOG_INFO("cliffs: far against near: {} chunks with rock, {} that "
                     "lose some of it",
                     withRock, lost);
            std::sort(overhang.begin(), overhang.end());
            if (!overhang.empty()) {
                LOG_INFO("cliffs: the blocks overhang their chunk by {:.0f} m, "
                         "half of them, {:.0f} a tenth, {:.0f} the worst",
                         overhang[overhang.size() / 2],
                         overhang[overhang.size() * 9 / 10], overhang.back());
            }
        }
        // The ground's own profile, down the steepest line of the tile's
        // highest steep spot: what the blocks are asked to follow.
        {
            Vec3 at { 0.0f };
            f32 best = -1.0e30f;
            for (f32 z = 40.0f; z < Veg::kFarCliffTile - 40.0f; z += 8.0f) {
                for (f32 x = 40.0f; x < Veg::kFarCliffTile - 40.0f; x += 8.0f) {
                    const f32 h = render::terrain::height(tp, x0 + x, z0 + z);
                    const f32 s =
                        1.0f - render::terrain::normal(tp, x0 + x, z0 + z).y;
                    if (s > look.blocks.slopeMin && h > best) {
                        best = h;
                        at = { x0 + x, h, z0 + z };
                    }
                }
            }
            std::string line;
            for (i32 k = 0; k < 60; ++k) {
                const Vec3 n = render::terrain::normal(tp, at.x, at.z);
                line += std::format(
                    " {:.0f}:{:.0f}", at.y,
                    glm::degrees(std::acos(glm::clamp(n.y, 0.0f, 1.0f))));
                const Vec2 way { n.x, n.z };
                if (glm::length(way) < 1e-3f) {
                    break;
                }
                const Vec2 step = glm::normalize(way) * 4.0f;
                at.x += step.x;
                at.z += step.y;
                at.y = render::terrain::height(tp, at.x, at.z);
            }
            LOG_INFO("cliffs: profile, height:degrees every 4 m in plan:{}",
                     line);
            array<u32, 10> byDegrees {};
            for (f32 z = 1.0f; z < Veg::kFarCliffTile; z += 4.0f) {
                for (f32 x = 1.0f; x < Veg::kFarCliffTile; x += 4.0f) {
                    const f32 deg = glm::degrees(std::acos(glm::clamp(
                        render::terrain::normal(tp, x0 + x, z0 + z).y, 0.0f,
                        1.0f)));
                    ++byDegrees[std::min(static_cast<u32>(deg / 10.0f), 9u)];
                }
            }
            line.clear();
            for (u32 k = 0; k < 9; ++k) {
                line += std::format(" {}0:{:.0f}%", k,
                                    100.0f * f32(byDegrees[k]) / 16384.0f);
            }
            LOG_INFO("cliffs: slopes of the tile, by ten degrees:{}", line);
        }
        // How much of the steep ground the blocks cover, by how steep it is
        // at large: calm hillsides, closed walls.
        {
            array<u32, 6> all {};
            array<u32, 6> covered {};
            for (i32 r = 0; r < n; ++r) {
                for (i32 c = 0; c < n; ++c) {
                    const f32 x = x0 + (static_cast<f32>(c) + 0.5f) * kCell;
                    const f32 z = z0 + (static_cast<f32>(r) + 0.5f) * kCell;
                    if (1.0f - render::terrain::normal(tp, x, z).y <
                        look.blocks.cragFloor) {
                        continue;
                    }
                    const auto h = [&](f32 dx, f32 dz) {
                        return render::terrain::height(tp, x + dx, z + dz);
                    };
                    const Vec2 rise { h(12, 0) - h(-12, 0),
                                      h(0, 12) - h(0, -12) };
                    const f32 deg =
                        glm::degrees(std::atan(glm::length(rise) / 24.0f));
                    const u32 k = std::min(
                        static_cast<u32>(std::max(deg - 25.0f, 0.0f) / 7.0f),
                        5u);
                    ++all[k];
                    covered[k] += full[static_cast<size_t>(r * n + c)] >
                                          h(0, 0) + 0.5f
                                      ? 1
                                      : 0;
                }
            }
            std::string line;
            for (u32 k = 0; k < 6; ++k) {
                line += std::format(" {:.0f}deg+ {:.0f}% of {:.1f} ha;",
                                    25.0f + 7.0f * f32(k),
                                    100.0f * f32(covered[k]) /
                                        f32(std::max(all[k], 1u)),
                                    f32(all[k]) * kCell * kCell / 1.0e4f);
            }
            LOG_INFO("cliffs: covered, by the slope over 24 m:{}", line);
        }
        // The blocks by the slope they stand on: how large, how unlike one
        // another (standard deviation over mean: masonry is near 0), and
        // what share of the slope's face is in blocks 30 m tall or more.
        for (const auto& [name, from, to] :
             { std::tuple { "middling slope (50-60 deg)", 0.0f, 0.5f },
               std::tuple { "wall (over 60 deg)", 0.5f, 2.0f } }) {
            vector<f32> tall;
            vector<f32> wide;
            f64 area = 0.0;
            f64 inTall = 0.0;
            for (const Vec3& size : sizes) {
                if (size.z < from || size.z >= to) {
                    continue;
                }
                wide.push_back(size.x);
                tall.push_back(size.y);
                area += size.x * size.y;
                inTall += size.y >= 30.0f ? size.x * size.y : 0.0f;
            }
            if (tall.empty()) {
                continue;
            }
            const auto spread = [](const vector<f32>& of) {
                f64 mean = 0.0;
                f64 square = 0.0;
                for (const f32 v : of) {
                    mean += v;
                    square += f64(v) * v;
                }
                mean /= f64(of.size());
                return std::sqrt(std::max(square / f64(of.size()) - mean * mean,
                                          0.0)) /
                       mean;
            };
            const f64 tallSpread = spread(tall);
            const f64 wideSpread = spread(wide);
            std::sort(tall.begin(), tall.end());
            std::sort(wide.begin(), wide.end());
            LOG_INFO("cliffs: {}: {} blocks, {:.0f} m wide, {:.0f} m tall (a "
                     "tenth over {:.0f}); unlike by {:.2f} and {:.2f}; {:.0f} "
                     "% of the face in tall blocks",
                     name, tall.size(), wide[wide.size() / 2],
                     tall[tall.size() / 2], tall[tall.size() * 9 / 10],
                     wideSpread, tallSpread, 100.0 * inTall / area);
        }
        {
            // Stone where none may stand (Veg::CliffFault).
            Veg::CliffLook audited;
            audited.audit = true;
            array<u32, 3> chunksAt {};
            array<u64, 3> points {};
            for (i32 cz = 0; cz < chunks; ++cz) {
                for (i32 cx = 0; cx < chunks; ++cx) {
                    for (const Veg::CliffFault& fault :
                         Veg::buildChunkCliff(tp, audited, tx * chunks + cx,
                                              tz * chunks + cz)
                             .faults) {
                        ++chunksAt[static_cast<size_t>(fault.kind)];
                        points[static_cast<size_t>(fault.kind)] += fault.points;
                    }
                }
            }
            LOG_INFO("cliffs: faults, chunks and points: path {} {}, river {} "
                     "{}, lake {} {}",
                     chunksAt[0], points[0], chunksAt[1], points[1],
                     chunksAt[2], points[2]);
        }
        {
            // The fractured form: what it weighs and what it costs to make.
            const rock::CliffForm stones { .fractured = true };
            u64 triangles = 0;
            u64 most = 0;
            f64 worst = 0.0;
            const auto t0 = Clock::now();
            for (i32 cz = 0; cz < chunks; ++cz) {
                for (i32 cx = 0; cx < chunks; ++cx) {
                    const auto t1 = Clock::now();
                    vector<render::MeshData> made;
                    Veg::buildChunkCliff(tp, look, tx * chunks + cx,
                                         tz * chunks + cz, { stones }, &made);
                    const u64 n =
                        made.empty() ? 0 : made.front().indices.size() / 3;
                    worst = std::max(worst, msSince(t1));
                    triangles += n;
                    most = std::max(most, n);
                }
            }
            LOG_INFO("cliffs: fractured, {} triangles, {} in the worst chunk; "
                     "{:.0f} ms, {:.0f} for the worst",
                     triangles, most, msSince(t0), worst);
        }
        for (const f32 leastCut : { 0.0f, 0.5f, 1.0f, 2.0f, 4.0f }) {
            const auto t0 = Clock::now();
            const auto far =
                Veg::buildFarCliffTile(tp, look.blocks, leastCut, tx, tz);
            const f64 ms = msSince(t0);
            std::fill(shell.begin(), shell.end(), kNone);
            draw(shell, far.mesh, [](const Vec3& p) { return p; });
            const auto apart = [&](const vector<f32>& other) {
                vector<f32> off;
                f64 mean = 0.0;
                u32 missing = 0;
                u32 standing = 0;
                for (i32 r = 0; r < n; ++r) {
                    for (i32 c = 0; c < n; ++c) {
                        const size_t i = static_cast<size_t>(r * n + c);
                        const f32 ground = render::terrain::height(
                            tp, x0 + (static_cast<f32>(c) + 0.5f) * kCell,
                            z0 + (static_cast<f32>(r) + 0.5f) * kCell);
                        const f32 a = glm::max(full[i], ground);
                        const f32 b = glm::max(other[i], ground);
                        if (a <= ground && b <= ground) {
                            continue;
                        }
                        ++standing;
                        missing += a > ground + 1.0f && b <= ground ? 1 : 0;
                        off.push_back(std::abs(b - a));
                        mean += b - a;
                    }
                }
                std::sort(off.begin(), off.end());
                return std::format(
                    "{:+.1f} m in the mean, half over {:.1f} m, a tenth over "
                    "{:.1f} m, {:.0f} % of the rock missing",
                    mean / std::max<f64>(standing, 1.0),
                    off.empty() ? 0.0f : off[off.size() / 2],
                    off.empty() ? 0.0f : off[off.size() * 9 / 10],
                    100.0 * missing / std::max<f64>(standing, 1.0));
            };
            if (leastCut == 0.0f) {
                LOG_INFO("cliffs: tile {} {}: blocks {} triangles, scales {} — "
                         "scales against blocks: {}",
                         tx, tz, fullTriangles, plainTriangles, apart(plain));
                LOG_INFO("cliffs: undersides clear of the ground: {:.0f} m2 "
                         "in {} faces",
                         hangingArea, hangingBlocks);
            }
            LOG_INFO("cliffs: far, cuts from {:.1f} m, {} triangles ({:.0f} "
                     "ms) against blocks: {}",
                     leastCut,
                     far.mesh.indices.size() / 3, ms, apart(shell));
        }
        return 0;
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
