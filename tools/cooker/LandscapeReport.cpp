#include "LandscapeReport.hpp"

#include <tuple>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <unordered_map>

#include <stb_image_write.h>

#include "data/forms/LandscapeForms.hpp"
#include "engine/building/Building.hpp"
#include "world/building/VillagePlan.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/core/Log.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "engine/terrain/TerrainNoise.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"
#include "engine/terrain/generation/MapExport.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "engine/terrain/generation/PoiPlan.hpp"
#include "engine/terrain/generation/Settlements.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"
#include "engine/terrain/generation/WorldLayer.hpp"
#include "engine/terrain/generation/ZonePlan.hpp"
#include "game/AllForms.hpp"
#include "game/MapBaker.hpp"
#include "game/MapView.hpp"
#include "game/TerrainBakeStreamer.hpp"
#include "world/terrain/BiomeMapBuilder.hpp"
#include "game/TerrainGenTuning.hpp"

namespace cooker {

namespace {

// The report's columns of path crossings: brooks stepped over, fords
// (a rivière's or a fleuve's), bridge sites.
u32 crossingSlot(render::terraingen::CrossingKind kind) {
    using render::terraingen::CrossingKind;
    return kind == CrossingKind::Step ? 0u : kind == CrossingKind::Bridge ? 2u : 1u;
}

using render::terraingen::TileBakeParams;

struct Census {
    // Around the spawn (8 transects x 3 km, 4 m steps).
    f64 steep30 { 0.0 }; // % of steps > 30 deg
    f64 steep45 { 0.0 };
    f64 wallsPerKm { 0.0 }; // runs > 45 deg rising >= 5 m
    f32 wallMedian { 0.0f };
    f32 wallTallest { 0.0f };
    f32 relief250Spawn { 0.0f }; // median relief per 250 m window
    f32 rise100p95 { 0.0f };
    f64 meanSlopeSpawn { 0.0 }; // %
    // Map-wide (4 transects x 6 km, 10 m).
    f32 relief250Map { 0.0f };
    f64 highGroundSpawn { 0.0 }; // % of ground > 100 m above its 2 km min
    f64 highGroundMap { 0.0 };
    u32 lakes { 0 };
    u32 rivers { 0 };
    // POI visibility (% of the walkable ground, reportPoiVisibility).
    f64 seeGrand { 0.0 };
    f64 seeMoyen { 0.0 };
    f64 seeBoth { 0.0 };
};

f32 median(vector<f32>& v) {
    if (v.empty()) {
        return 0.0f;
    }
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

f32 percentile(vector<f32>& v, u32 pct) {
    if (v.empty()) {
        return 0.0f;
    }
    std::sort(v.begin(), v.end());
    return v[glm::min<size_t>(v.size() - 1, v.size() * pct / 100)];
}

// % of samples on a 100 m lattice (within `half` of the centre) that
// stand more than 100 m above the lowest overview point within 2 km.
f64 highGroundShare(const game::MapView& w, f32 cx, f32 cz, f32 half) {
    u32 samples = 0, high = 0;
    for (f32 z = cz - half; z <= cz + half; z += 100.0f) {
        for (f32 x = cx - half; x <= cx + half; x += 100.0f) {
            if (!w.inside(x, z, 400.0f)) {
                continue;
            }
            const f32 h = w.overviewHeight(x, z);
            if (h <= w.seaLevel() + 1.0f) {
                continue;
            }
            f32 lo = h;
            for (f32 dz = -2000.0f; dz <= 2000.0f; dz += 100.0f) {
                for (f32 dx = -2000.0f; dx <= 2000.0f; dx += 100.0f) {
                    if (dx * dx + dz * dz > 4.0e6f ||
                        !w.inside(x + dx, z + dz)) {
                        continue;
                    }
                    lo = glm::min(lo, w.overviewHeight(x + dx, z + dz));
                }
            }
            ++samples;
            high += (h - lo) > 100.0f;
        }
    }
    return samples ? 100.0 * high / samples : 0.0;
}

Census census(const game::MapView& w, const Vec3& spawn) {
    Census c;
    {
        constexpr f32 kStep = 4.0f;
        constexpr f32 kLen = 3000.0f;
        u64 steps = 0, s30 = 0, s45 = 0;
        f64 slopeSum = 0.0;
        f64 km = 0.0;
        vector<f32> walls, rises, reliefs;
        for (u32 t = 0; t < 8; ++t) {
            const f32 ang = static_cast<f32>(t) * 0.3926991f;
            const f32 dx = std::cos(ang);
            const f32 dz = std::sin(ang);
            const f32 x0 = spawn.x - dx * kLen * 0.5f;
            const f32 z0 = spawn.z - dz * kLen * 0.5f;
            if (!w.inside(x0, z0) ||
                !w.inside(x0 + dx * kLen, z0 + dz * kLen)) {
                continue;
            }
            f32 prev = w.height(x0, z0);
            f32 wallRise = 0.0f;
            vector<f32> last;
            f32 wLo = prev, wHi = prev;
            u32 inWindow = 0;
            for (f32 d = kStep; d <= kLen; d += kStep) {
                const f32 h = w.height(x0 + dx * d, z0 + dz * d);
                const f32 slope = std::abs(h - prev) / kStep;
                ++steps;
                km += kStep * 0.001;
                slopeSum += slope;
                s30 += slope > 0.5774f;
                s45 += slope > 1.0f;
                if (slope > 1.0f) {
                    wallRise += std::abs(h - prev);
                } else {
                    if (wallRise >= 5.0f) {
                        walls.push_back(wallRise);
                    }
                    wallRise = 0.0f;
                }
                last.push_back(h);
                if (last.size() > 25) {
                    rises.push_back(std::abs(h - last[last.size() - 26]));
                }
                wLo = glm::min(wLo, h);
                wHi = glm::max(wHi, h);
                if (++inWindow * kStep >= 250.0f) {
                    reliefs.push_back(wHi - wLo);
                    inWindow = 0;
                    wLo = wHi = h;
                }
                prev = h;
            }
            if (wallRise >= 5.0f) {
                walls.push_back(wallRise);
            }
        }
        const f64 n = static_cast<f64>(glm::max<u64>(steps, 1));
        c.steep30 = 100.0 * s30 / n;
        c.steep45 = 100.0 * s45 / n;
        c.meanSlopeSpawn = 100.0 * slopeSum / n;
        c.wallsPerKm = walls.size() / glm::max(km, 1e-3);
        c.wallMedian = median(walls);
        c.wallTallest = walls.empty() ? 0.0f : *std::max_element(walls.begin(), walls.end());
        c.rise100p95 = percentile(rises, 95);
        c.relief250Spawn = median(reliefs);
    }
    {
        constexpr f32 kStep = 10.0f;
        constexpr f32 kLen = 6000.0f;
        vector<f32> reliefs;
        for (u32 t = 0; t < 4; ++t) {
            const f32 ang = static_cast<f32>(t) * 0.7853982f + 0.3f;
            const f32 dx = std::cos(ang);
            const f32 dz = std::sin(ang);
            const f32 x0 = w.centreX() - dx * kLen * 0.5f;
            const f32 z0 = w.centreZ() - dz * kLen * 0.5f;
            f32 wLo = 1.0e9f, wHi = -1.0e9f;
            u32 inWindow = 0;
            for (f32 d = 0.0f; d <= kLen; d += kStep) {
                const f32 x = x0 + dx * d;
                const f32 z = z0 + dz * d;
                if (!w.inside(x, z, 400.0f)) {
                    continue;
                }
                const f32 h = w.height(x, z);
                if (h <= w.seaLevel() + 0.5f) {
                    continue;
                }
                wLo = glm::min(wLo, h);
                wHi = glm::max(wHi, h);
                if (++inWindow >= 25) {
                    reliefs.push_back(wHi - wLo);
                    inWindow = 0;
                    wLo = 1.0e9f;
                    wHi = -1.0e9f;
                }
            }
        }
        c.relief250Map = median(reliefs);
    }
    c.highGroundSpawn = highGroundShare(w, spawn.x, spawn.z, 1500.0f);
    c.highGroundMap =
        highGroundShare(w, w.centreX(), w.centreZ(), 0.5f * w.mapSize);
    c.lakes = static_cast<u32>(w.lakes.size());
    c.rivers = static_cast<u32>(w.rivers.size());
    return c;
}

// The game's controls under the world seed: the analytic every
// instrument samples. `cp.world.seed` keeps the controls' own value —
// only ProceduralControls rewrites it, and the plan/zone lookups that
// take `cp.world` directly must see the same field the game hands them.
render::terraingen::ProceduralControlParams controlParams(
    const TileBakeParams& params) {
    render::terraingen::ProceduralControlParams cp = params.controls;
    cp.seed = params.worldSeed;
    return cp;
}

render::terraingen::MasterNetworkParams networkParams(
    const TileBakeParams& params) {
    render::terraingen::MasterNetworkParams net = params.network;
    net.seaLevel = params.macro.seaLevel;
    net.mapGrid = params.mapGrid;
    return net;
}

// A walk of the POI plan routed on the published ground (reportPaths):
// the line from a's foot to b's foot, resampled every 25 m.
struct RoutedPath {
    render::terraingen::PoiSite a;
    render::terraingen::PoiSite b;
    vector<Vec2> points;
    f32 length { 0.0f };
};

// What the instruments share: the game's bake params and the analytic
// built once from them, then the slots the steps fill in order — the
// baked map after the bake, the census the history line repeats, the
// worst river run along a map line (where the transect is cut).
struct ReportContext {
    ReportContext(const TileBakeParams& bakeParams, i32 mx, i32 mz,
                  u32 seed, std::filesystem::path cache)
        : mapX { mx }, mapZ { mz }, terrainSeed { seed },
          cacheDir { std::move(cache) }, params { bakeParams },
          cp { controlParams(bakeParams) }, controls { cp },
          net { networkParams(bakeParams) } {}

    i32 mapX;
    i32 mapZ;
    u32 terrainSeed;
    const data::FormDatabase* forms { nullptr }; // the building types
    std::filesystem::path cacheDir;
    const TileBakeParams& params;
    render::terraingen::ProceduralControlParams cp;
    render::terraingen::ProceduralControls controls;
    render::terraingen::MasterNetworkParams net;

    f64 bakeSeconds { 0.0 };
    std::optional<game::MapView> view;
    Vec3 spawn { 0.0f };
    Census census;
    u64 key { 0 };
    f32 longestX { 0.0f };
    f32 longestZ { 0.0f };
    std::optional<Vec2> zoomAt; // --at x z: the local dump
    vector<RoutedPath> paths;   // reportPaths, read by reportPoiVisibility
    // Where the routes cross a riviere (z = 2) or a fleuve (z = 3):
    // reportPaths, read by reportSettlements (the bridge heads).
    vector<Vec3> pathCrossings;
    // The game's cover wiring (the scene's applyTuning): the biome
    // table and the snow/tree lines the scatter and the shader read.
    decltype(render::TerrainParams::biomes) biomes;
    f32 snowLine { 0.0f };
    f32 treeLineFactor { 1.0f };

    // Loaded on first use, after the bake, and shared by the
    // instruments: the continent ground under the map (none when the
    // continent is off or its file is missing) and the master courses
    // within 1 km of the map, their nodes flattened.
    const std::optional<render::terraingen::ContinentGround>& continent() const;
    const vector<render::terraingen::MasterRiver>& masterNear() const;
    const vector<Vec2>& masterNodes() const;

private:
    mutable bool continentLoaded { false };
    mutable std::optional<render::terraingen::ContinentGround> continentGround;
    mutable std::optional<vector<render::terraingen::MasterRiver>> master;
    mutable std::optional<vector<Vec2>> nodes;
};

const std::optional<render::terraingen::ContinentGround>&
ReportContext::continent() const {
    if (!continentLoaded) {
        continentLoaded = true;
        if (params.continent.enabled && view) {
            const auto& network = params.network;
            continentGround = render::terraingen::loadContinentGround(
                cacheDir, params, view->mapSize,
                render::terraingen::continentSuperIndex(network, view->centreX()),
                render::terraingen::continentSuperIndex(network, view->centreZ()));
        }
    }
    return continentGround;
}

const vector<render::terraingen::MasterRiver>& ReportContext::masterNear() const {
    if (!master) {
        master = render::terraingen::masterRiversNear(
            controls, params.macro, net, view->minX - 1024.0f,
            view->minZ - 1024.0f, view->maxX + 1024.0f, view->maxZ + 1024.0f);
    }
    return *master;
}

const vector<Vec2>& ReportContext::masterNodes() const {
    if (!nodes) {
        nodes.emplace();
        for (const auto& m : masterNear()) {
            for (const auto& node : m.nodes) {
                nodes->push_back({ node.x, node.z });
            }
        }
    }
    return *nodes;
}

// Distance from (x, z) to the nearest master node (huge with none).
f32 masterNodeDistance(const ReportContext& ctx, f32 x, f32 z) {
    f32 best = 1.0e30f;
    for (const Vec2& n : ctx.masterNodes()) {
        best = glm::min(best, (n.x - x) * (n.x - x) + (n.y - z) * (n.y - z));
    }
    return std::sqrt(best);
}

// The zones the POI plan types its moyens with.
const render::terraingen::ZoneParams* zonesOf(
    const render::terraingen::ProceduralControlParams& cp) {
    return &cp.zones;
}

// Distance from (x, z) to the nearest of the map's four border lines.
f32 mapLineDistance(const game::MapView& view, f32 x, f32 z) {
    return glm::min(
        glm::min(std::abs(x - view.minX), std::abs(x - view.maxX)),
        glm::min(std::abs(z - view.minZ), std::abs(z - view.maxZ)));
}

// Cold costs of the stage-0 network and the plan's typing (what a
// load pays in the spawn probe, what a bake pays in the imprint):
// measured BEFORE the bake warms the process-wide memos.
void reportColdCosts(const ReportContext& ctx) {
    const TileBakeParams& params = ctx.params;
    const auto& cp = ctx.cp;
    const f32 mapSize =
        params.tileSize * static_cast<f32>(game::kMapTilesPerSide);
    const f32 cx = (static_cast<f32>(ctx.mapX) + 0.5f) * mapSize;
    const f32 cz = (static_cast<f32>(ctx.mapZ) + 0.5f) * mapSize;
    auto t0 = std::chrono::steady_clock::now();
    const auto lapMs = [&] {
        const auto now = std::chrono::steady_clock::now();
        const f64 ms =
            std::chrono::duration<f64, std::milli>(now - t0).count();
        t0 = now;
        return ms;
    };
    const auto sites = render::terraingen::poiSitesNear(
        cp.world, cp.poi, cx - 2500.0f, cz - 2500.0f, cx + 2500.0f,
        cz + 2500.0f, zonesOf(cp));
    LOG_INFO("  cold: poiSitesNear (5 km rect, typing incl. the plan-free "
             "network) {:.0f} ms, {} sites",
             lapMs(), sites.size());
    const auto rivers = render::terraingen::masterRiversNear(
        ctx.controls, params.macro, ctx.net, cx - 0.5f * mapSize,
        cz - 0.5f * mapSize, cx + 0.5f * mapSize, cz + 0.5f * mapSize);
    LOG_INFO("  cold: masterRiversNear (plan on, the map rect) {:.0f} ms, "
             "{} courses",
             lapMs(), rivers.size());
    render::terraingen::masterRiversNear(
        ctx.controls, params.macro, ctx.net, cx - 0.5f * mapSize,
        cz - 0.5f * mapSize, cx + 0.5f * mapSize, cz + 0.5f * mapSize);
    LOG_INFO("  warm: masterRiversNear {:.1f} ms", lapMs());
}

// Bakes the map when its cache is stale for the game's params — or
// whatever the cache, when a witness is on: its lines come from the
// bake, which rewrites the same slices (the witness is in no key).
bool bakeIfStale(ReportContext& ctx) {
    const auto start = std::chrono::steady_clock::now();
    if (!ctx.params.witness.on &&
        game::mapBakedAndValid(ctx.cacheDir, ctx.mapX, ctx.mapZ,
                               game::kMapTilesPerSide, &ctx.params)) {
        return true;
    }
    const i32 mapX = ctx.mapX;
    const i32 mapZ = ctx.mapZ;
    core::JobSystem jobs;
    const game::MapBakeStats stats = game::bakeMap(
        ctx.params, mapX, mapZ, ctx.cacheDir, &jobs, game::kMapTilesPerSide,
        [&](u32 landed, u32 total) {
            LOG_INFO("landscape-report: map ({}, {}) [{}/{}] slice",
                     mapX, mapZ, landed, total);
        });
    ctx.bakeSeconds = std::chrono::duration<f64>(
                          std::chrono::steady_clock::now() - start)
                          .count();
    if (stats.slicesWritten == 0) {
        LOG_ERROR("landscape-report: bake failed");
        return false;
    }
    return true;
}

bool loadBakedMap(ReportContext& ctx) {
    ctx.view = game::loadMapView(ctx.params, ctx.mapX, ctx.mapZ,
                                 game::kMapTilesPerSide, ctx.cacheDir);
    if (!ctx.view || ctx.view->slicesLoaded == 0) {
        LOG_ERROR("landscape-report: cannot read the baked map");
        return false;
    }
    return true;
}

// The plan render: controls + POI overlay, the map rect + a rim.
void renderPlan(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    render::terraingen::TerrainMapParams mp;
    mp.centerX = view.centreX();
    mp.centerZ = view.centreZ();
    mp.span = view.mapSize + 1000.0f;
    mp.size = 1024;
    mp.drawPoi = true;
    mp.drawGates = true;
    const vector<u8> pixels = render::terraingen::renderTerrainMap(
        ctx.controls, ctx.params.macro, mp);
    const auto png = view.mapDir / "plan.png";
    stbi_write_png(png.string().c_str(), 1024, 1024, 3, pixels.data(),
                   1024 * 3);
    LOG_INFO("landscape-report: plan -> {}", png.string());
}

// The relief render: a hillshade of the PUBLISHED ground — the plan
// draws the analytic, which never shows what the erosion actually
// carved (grid-aligned valleys were invisible on every plan).
void renderRelief(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    constexpr u32 kN = 1024;
    const f32 step = view.mapSize / static_cast<f32>(kN);
    vector<u8> pixels(static_cast<size_t>(kN) * kN * 3);
    for (u32 row = 0; row < kN; ++row) {
        for (u32 col = 0; col < kN; ++col) {
            const f32 x = view.minX + (static_cast<f32>(col) + 0.5f) * step;
            const f32 z = view.minZ + (static_cast<f32>(row) + 0.5f) * step;
            const f32 h = view.height(x, z);
            const f32 hx = view.height(x + step, z) -
                           view.height(x - step, z);
            const f32 hz = view.height(x, z + step) -
                           view.height(x, z - step);
            // Lambert on a fixed NW light, gamma-ish lift.
            const f32 nx = -hx / (2.0f * step);
            const f32 nz = -hz / (2.0f * step);
            const f32 len = std::sqrt(nx * nx + nz * nz + 1.0f);
            const f32 lambert = glm::clamp(
                (nx * -0.55f + nz * -0.55f + 0.63f) / len, 0.0f,
                1.0f);
            u8 r, g, b;
            if (h < view.seaLevel()) {
                r = 30;
                g = 60;
                b = static_cast<u8>(140 + 60 * lambert);
            } else {
                const u8 v = static_cast<u8>(40 + 215 * lambert);
                r = v;
                g = v;
                b = v;
            }
            u8* px = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
            px[0] = r;
            px[1] = g;
            px[2] = b;
        }
    }
    const auto png = view.mapDir / "relief.png";
    stbi_write_png(png.string().c_str(), static_cast<int>(kN),
                   static_cast<int>(kN), 3, pixels.data(),
                   static_cast<int>(kN) * 3);
    LOG_INFO("landscape-report: relief -> {}", png.string());
}

// The analytic's cost per call (the far terrain, the far water, the
// spawn probe and the control lattice all pay it).
void reportAnalyticCosts(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const TileBakeParams& params = ctx.params;
    const auto& cp = ctx.cp;
    const auto& controls = ctx.controls;
    constexpr u32 kCalls = 20000;
    f32 sink = 0.0f;
    const auto timed = [&](const char* name, auto&& fn) {
        const auto t0 = std::chrono::steady_clock::now();
        for (u32 i = 0; i < kCalls; ++i) {
            const f32 x = view.minX + 400.0f +
                          static_cast<f32>((i * 7919u) % 7000u);
            const f32 z = view.minZ + 400.0f +
                          static_cast<f32>((i * 104729u) % 7000u);
            sink += fn(x, z);
        }
        const f64 us = std::chrono::duration<f64, std::micro>(
                           std::chrono::steady_clock::now() - t0)
                           .count() /
                       kCalls;
        LOG_INFO("  cost: {} {:.1f} us/call", name, us);
    };
    timed("worldSampleAt", [&](f32 x, f32 z) {
        return render::terraingen::worldSampleAt(cp.world, x, z).base;
    });
    timed("planSampleAt", [&](f32 x, f32 z) {
        return render::terraingen::planSampleAt(cp.world, cp.poi, x, z,
                                                zonesOf(cp))
            .lift;
    });
    timed("controls.at", [&](f32 x, f32 z) {
        return controls.at(x, z).base;
    });
    timed("biomeIdAt", [&](f32 x, f32 z) {
        return static_cast<f32>(controls.biomeIdAt(x, z, 0.0f));
    });
    timed("macroHeightAnalytic", [&](f32 x, f32 z) {
        return render::terraingen::macroHeightAnalytic(controls,
                                                       params.macro, x, z);
    });
    // The SWEEP: 40 km at 200 m, every sample in fresh country (the
    // headless tests' pattern: memo misses dominate).
    const auto sweep = [&](const char* name, auto&& fn) {
        const auto t0 = std::chrono::steady_clock::now();
        u32 calls = 0;
        for (f32 z = -40000.0f; z <= 40000.0f; z += 200.0f) {
            for (f32 x = -40000.0f; x <= 40000.0f; x += 200.0f) {
                sink += fn(x, z);
                ++calls;
            }
        }
        const f64 us = std::chrono::duration<f64, std::micro>(
                           std::chrono::steady_clock::now() - t0)
                           .count() /
                       glm::max(calls, 1u);
        LOG_INFO("  sweep 80 km @200 m: {} {:.1f} us/call", name, us);
    };
    sweep("worldSampleAt", [&](f32 x, f32 z) {
        return render::terraingen::worldSampleAt(cp.world, x, z).base;
    });
    sweep("zoneSampleAt", [&](f32 x, f32 z) {
        return render::terraingen::zoneSampleAt(cp.world, cp.zones, x, z)
            .storeyHeight;
    });
    sweep("planSampleAt", [&](f32 x, f32 z) {
        return render::terraingen::planSampleAt(cp.world, cp.poi, x, z,
                                                zonesOf(cp))
            .lift;
    });
    sweep("controls.at", [&](f32 x, f32 z) {
        return controls.at(x, z).base;
    });
    // The headless tests' params: the C++ defaults, no archetype
    // records (the default table), no network cache dir.
    render::terraingen::ProceduralControlParams defaults;
    defaults.seed = 1337;
    const render::terraingen::ProceduralControls defControls { defaults };
    sweep("controls.at (C++ defaults)", [&](f32 x, f32 z) {
        return defControls.at(x, z).base;
    });
    if (sink == 12345.678f) {
        LOG_INFO("  (sink {})", sink);
    }
}

// The headline: the map's identity and the transect census around the
// spawn (the map-wide half of the census closes the lakes report).
void reportCensus(ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    ctx.spawn = view.spawn();
    ctx.census = census(view, ctx.spawn);
    ctx.key = game::mapBakeKey(ctx.params, game::kMapTilesPerSide);
    const Census& c = ctx.census;
    const Vec3& spawn = ctx.spawn;
    LOG_INFO("landscape-report: map ({}, {}) seed {} key {:016x} bake {:.0f} s",
             ctx.mapX, ctx.mapZ, ctx.terrainSeed, ctx.key, ctx.bakeSeconds);
    // The continent file this map reads (continent_<super>_<key>.bin):
    // the map key does not cover the continent's format version, so
    // the two are named side by side.
    LOG_INFO("  continent key {:016x} (format {}), bake version {}",
             render::terraingen::continentGroundKey(
                 ctx.params, ctx.params.tileSize *
                                 static_cast<f32>(game::kMapTilesPerSide)),
             render::terraingen::kContinentFormatVersion,
             render::terraingen::kTileBakeVersion);
    LOG_INFO("  spawn ({:.0f}, {:.0f}, {:.0f})", spawn.x, spawn.y, spawn.z);
    LOG_INFO("  around the spawn: slope {:.1f} %, steps > 30 deg {:.1f} %, "
             "> 45 deg {:.1f} %, walls {:.1f}/km (median {:.0f} m, tallest "
             "{:.0f} m), relief {:.0f} m / 250 m, rise 100 m p95 {:.0f} m, "
             "ground > 100 m above its 2 km min {:.0f} %",
             c.meanSlopeSpawn, c.steep30, c.steep45, c.wallsPerKm,
             c.wallMedian, c.wallTallest, c.relief250Spawn, c.rise100p95,
             c.highGroundSpawn);
}

// The cover census: what the land wears, by altitude — the snow line
// and the tree line against the REAL ground (the scatter's own gates:
// materialWeightsAt's snow, treeLine, the tree rule's slope, forestAt).
// Reads "is the snow too low for this world?" off the map instead of
// off a screenshot.
void reportCover(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    render::TerrainParams tp = view.tp;
    tp.biomes = ctx.biomes;
    tp.snowLine = ctx.snowLine;
    tp.treeLineFactor = ctx.treeLineFactor;
    constexpr f32 kStep = 48.0f;
    constexpr f32 kTreeSlopeMax = 0.3f; // the tree rule's slope gate
    constexpr u32 kBandM = 100;
    constexpr u32 kBands = 30;
    const f32 treeLine = render::terrain::treeLine(tp);
    struct Band {
        u64 land { 0 }, snow { 0 }, forest { 0 };
    };
    std::array<Band, kBands> bands {};
    std::array<u64, 10> byBiome {};
    static const char* kBiomeNames[10] = {
        "temperate", "arid",   "alpine",   "tundra",  "subalpine",
        "steppe",    "forest", "bocage",   "clearing", "9"
    };
    const render::BiomeParams* table0 =
        tp.biomes && !tp.biomes->table.empty() ? tp.biomes->table.data()
                                                : nullptr;
    const size_t tableN = table0 ? tp.biomes->table.size() : 0;
    u64 land = 0, snow = 0, aboveTrees = 0, canTree = 0, forest = 0;
    vector<f32> heights, bases, temperatures, moistures, etages;
    // The zone archetype at the point: the palette (and the storey)
    // the biome id reads before the climate table.
    const auto& archetypes = ctx.cp.zones.archetypes.empty()
                                 ? render::terraingen::defaultZoneArchetypes()
                                 : ctx.cp.zones.archetypes;
    vector<u64> byArchetype(archetypes.size() + 1, 0);
    for (f32 z = view.minZ + kStep * 0.5f; z < view.maxZ; z += kStep) {
        for (f32 x = view.minX + kStep * 0.5f; x < view.maxX; x += kStep) {
            const f32 h = view.height(x, z);
            if (h <= view.seaLevel() + 0.5f || view.wet(x, z)) {
                continue;
            }
            ++land;
            heights.push_back(h);
            bases.push_back(ctx.controls.at(x, z).base);
            const auto ws = render::terraingen::worldSampleAt(ctx.cp.world, x, z);
            temperatures.push_back(ws.temperature);
            moistures.push_back(ws.moisture);
            etages.push_back(ws.etage);
            const u32 arch =
                render::terraingen::zoneSampleAt(ctx.cp.world, ctx.cp.zones, x, z)
                    .archetype;
            ++byArchetype[arch < archetypes.size() ? arch : archetypes.size()];
            const Vec3 n = render::terrain::normal(tp, x, z);
            const auto w = render::terrain::materialWeightsAt(tp, x, z, h, n);
            const bool snowy = w.snow >= 0.5f;
            const bool above = h >= treeLine;
            const bool treeOk = !above && !snowy && (1.0f - n.y) <= kTreeSlopeMax;
            const bool wooded = treeOk && render::forestAt(tp, x, z) >= 0.5f;
            snow += snowy;
            aboveTrees += above;
            canTree += treeOk;
            forest += wooded;
            const u32 band = glm::min(
                static_cast<u32>(glm::max(h - view.seaLevel(), 0.0f) / kBandM),
                kBands - 1);
            ++bands[band].land;
            bands[band].snow += snowy;
            bands[band].forest += wooded;
            if (table0) {
                const auto id = static_cast<size_t>(
                    &render::terrain::biomeAt(tp, x, z) - table0);
                ++byBiome[id < tableN && id < 10 ? id : 9];
            }
        }
    }
    if (land == 0) {
        LOG_INFO("  cover: no land");
        return;
    }
    std::sort(heights.begin(), heights.end());
    std::sort(bases.begin(), bases.end());
    std::sort(temperatures.begin(), temperatures.end());
    std::sort(moistures.begin(), moistures.end());
    std::sort(etages.begin(), etages.end());
    const auto pct = [&](u64 n) {
        return 100.0 * static_cast<f64>(n) / static_cast<f64>(land);
    };
    std::string offsets;
    for (size_t i = 1; i < tableN && i < 10; ++i) {
        offsets += fmt::format(" {} {:+.0f}", kBiomeNames[i],
                               table0[i].snowLineOffset);
    }
    LOG_INFO("  cover: snow line {:.0f} m (biome offsets:{}), tree line "
             "{:.0f} m; land altitude above the sea p10 {:.0f} / p50 {:.0f} "
             "/ p90 {:.0f} / p99 {:.0f} m",
             tp.snowLine, offsets, treeLine,
             percentile(heights, 10) - view.seaLevel(),
             percentile(heights, 50) - view.seaLevel(),
             percentile(heights, 90) - view.seaLevel(),
             percentile(heights, 99) - view.seaLevel());
    LOG_INFO("  cover: the biome storeys read the controls' base (subalpine "
             ">= {:.0f}, alpine >= {:.0f} m): base p10 {:.0f} / p50 {:.0f} / "
             "p90 {:.0f} m; climate temperature (tundra < 0.34, lapse {:.2f}/km) "
             "p10 {:.2f} / p50 {:.2f} / p90 {:.2f}",
             ctx.cp.world.subalpineBase, ctx.cp.world.alpineBase,
             percentile(bases, 10), percentile(bases, 50), percentile(bases, 90),
             ctx.cp.world.lapsePerKm,
             percentile(temperatures, 10), percentile(temperatures, 50),
             percentile(temperatures, 90));
    LOG_INFO("  cover: climate moisture (arid < 0.38, steppe < 0.46) p10 {:.2f} / "
             "p50 {:.2f} / p90 {:.2f}; world etage (the archetype windows) p10 "
             "{:.2f} / p50 {:.2f} / p90 {:.2f}",
             percentile(moistures, 10), percentile(moistures, 50),
             percentile(moistures, 90), percentile(etages, 10),
             percentile(etages, 50), percentile(etages, 90));
    std::string archs;
    for (size_t i = 0; i < byArchetype.size(); ++i) {
        if (byArchetype[i] > 0) {
            archs += fmt::format(
                " {} {:.1f} % (palette {})",
                i < archetypes.size() ? archetypes[i].name.c_str() : "?",
                pct(byArchetype[i]),
                i < archetypes.size() ? archetypes[i].palette : 0u);
        }
    }
    LOG_INFO("  cover: by zone archetype{}", archs);
    LOG_INFO("  cover: snow {:.1f} % of the land, above the tree line {:.1f} "
             "%, tree-capable (below it, no snow, slope <= {:.2f}) {:.1f} %, "
             "wooded (forestAt >= 0.5) {:.1f} %",
             pct(snow), pct(aboveTrees), kTreeSlopeMax, pct(canTree),
             pct(forest));
    std::string biomes;
    for (size_t i = 0; i < 10; ++i) {
        if (byBiome[i] > 0) {
            biomes += fmt::format(" {} {:.1f} %", kBiomeNames[i], pct(byBiome[i]));
        }
    }
    LOG_INFO("  cover: by biome{}", biomes);
    std::string table;
    for (u32 b = 0; b < kBands; ++b) {
        if (bands[b].land * 200 < land) {
            continue; // under 0.5 % of the land
        }
        const f64 share = pct(bands[b].land);
        const f64 bl = static_cast<f64>(bands[b].land);
        table += fmt::format(" | {}-{} m: {:.0f} % land, snow {:.0f} %, "
                             "wooded {:.0f} %",
                             b * kBandM, (b + 1) * kBandM, share,
                             100.0 * static_cast<f64>(bands[b].snow) / bl,
                             100.0 * static_cast<f64>(bands[b].forest) / bl);
    }
    LOG_INFO("  cover by altitude band above the sea{}", table);
}

void reportLakes(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const Census& c = ctx.census;
    u32 natural = 0, ponds = 0;
    for (const auto& lake : view.lakes) {
        (lake.dug ? ponds : natural) += 1;
    }
    // The biggest lakes, measured against the FINAL ground:
    // level vs the deepest floor under the mask, and how much of
    // the mask the published terrain has since OUTGROWN (stale) or
    // fallen far below (the sheet overhangs a gorge).
    struct Big {
        const render::terraingen::Lake* lake;
        u32 cells;
    };
    vector<Big> big;
    for (const auto& lake : view.lakes) {
        u32 cells = 0;
        for (const u8 m : lake.mask) {
            cells += m;
        }
        big.push_back(Big { &lake, cells });
    }
    std::sort(big.begin(), big.end(),
              [](const Big& a, const Big& b) {
                  return a.cells > b.cells;
              });
    for (size_t i = 0; i < glm::min<size_t>(big.size(), 4); ++i) {
        const auto& lake = *big[i].lake;
        f32 floor = 1.0e9f;
        u32 total = 0, above = 0, deepUnder = 0;
        for (u32 mz = 0; mz < lake.maskHeight; ++mz) {
            for (u32 mx = 0; mx < lake.maskWidth; ++mx) {
                if (!lake.mask[static_cast<size_t>(mz) *
                                   lake.maskWidth +
                               mx]) {
                    continue;
                }
                // Masks are point lattices (min + m*texel).
                const f32 x = lake.minX +
                              static_cast<f32>(mx) *
                                  lake.maskTexel;
                const f32 z = lake.minZ +
                              static_cast<f32>(mz) *
                                  lake.maskTexel;
                const f32 g = view.height(x, z);
                floor = glm::min(floor, g);
                ++total;
                above += g > lake.level + 0.5f ? 1 : 0;
                deepUnder += g < lake.level - 15.0f ? 1 : 0;
            }
        }
        LOG_INFO("  lake #{}: level {:.1f}, cells {}, depth max "
                 "{:.1f} m, mask {}x{} at ({:.0f}, {:.0f}); final "
                 "ground ABOVE level {} % of mask, 15 m+ under "
                 "{} %",
                 i, lake.level, big[i].cells, lake.level - floor,
                 lake.maskWidth, lake.maskHeight, lake.minX,
                 lake.minZ,
                 total ? 100 * above / total : 0,
                 total ? 100 * deepUnder / total : 0);
    }
    LOG_INFO("  map: relief {:.0f} m / 250 m, ground > 100 m {:.0f} %, "
             "lakes {} ({} natural + {} placed ponds), rivers {}",
             c.relief250Map, c.highGroundMap, c.lakes, natural,
             ponds, c.rivers);
}

// Ribbon-continuity gauge: every run's TAIL must hand its water to
// something — the sea, a nappe, another ribbon (junction/resumption),
// or the map window's edge. A tail with none of those is an ORPHAN
// (water vanishing mid-valley); a tail in a nappe with no ribbon
// nearby is a dead-end to watch (the nappe may be terminal by design).
void reportOrphanTails(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& lakes = view.lakes;
    const auto inNappe = [&](f32 x, f32 z) {
        for (const auto& lake : lakes) {
            if (lake.mask.empty() || x < lake.minX - 24.0f ||
                x > lake.maxX + 24.0f || z < lake.minZ - 24.0f ||
                z > lake.maxZ + 24.0f) {
                continue;
            }
            const u32 mx = glm::min(
                static_cast<u32>(glm::max(
                    (x - lake.minX) / lake.maskTexel, 0.0f)),
                lake.maskWidth - 1);
            const u32 mz = glm::min(
                static_cast<u32>(glm::max(
                    (z - lake.minZ) / lake.maskTexel, 0.0f)),
                lake.maskHeight - 1);
            if (lake.mask[static_cast<size_t>(mz) * lake.maskWidth +
                          mx]) {
                return true;
            }
        }
        return false;
    };
    const f32 mapMinX = view.minX;
    const f32 mapMinZ = view.minZ;
    const f32 mapMaxX = view.maxX;
    const f32 mapMaxZ = view.maxZ;
    u32 orphans = 0, deadEnds = 0, logged = 0;
    for (size_t ri = 0; ri < view.rivers.size(); ++ri) {
        const auto& river = view.rivers[ri];
        if (river.points.size() < 2) {
            continue;
        }
        const auto& tail = river.points.back();
        if (tail.surface <= view.params.macro.seaLevel + 1.0f) {
            continue; // reaches the sea
        }
        if (tail.x < mapMinX + 80.0f || tail.x > mapMaxX - 80.0f ||
            tail.z < mapMinZ + 80.0f || tail.z > mapMaxZ - 80.0f) {
            continue; // the window edge: the neighbour continues it
        }
        const bool nappe = inNappe(tail.x, tail.z);
        bool continued = false;
        for (size_t rj = 0;
             rj < view.rivers.size() && !continued; ++rj) {
            if (rj == ri) {
                continue;
            }
            for (const auto& pt : view.rivers[rj].points) {
                const f32 dx = pt.x - tail.x;
                const f32 dz = pt.z - tail.z;
                if (dx * dx + dz * dz <
                    (pt.halfWidth + 64.0f) *
                        (pt.halfWidth + 64.0f)) {
                    continued = true;
                    break;
                }
            }
        }
        if (continued) {
            continue;
        }
        if (nappe) {
            ++deadEnds;
            continue;
        }
        ++orphans;
        if (logged < 4) {
            ++logged;
            LOG_INFO("    orphan tail: run {} tier {} at "
                     "({:.0f}, {:.0f}) surf {:.1f} hw {:.1f}",
                     ri, river.tier, tail.x, tail.z, tail.surface,
                     tail.halfWidth);
        }
    }
    LOG_INFO("  water audit: {} orphan tails, {} nappe dead-ends "
             "({} runs)",
             orphans, deadEnds, view.rivers.size());
}

// The CONTINENT summary: the host super-region's master courses —
// does the water of this country reach its sea? A course counts
// transitively: it reaches the sea itself or joins one that does
// (confluences end a trace by design).
void reportContinent(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const TileBakeParams& params = ctx.params;
    const auto& net = ctx.net;
    const f32 superSize = net.superRegionSize;
    const i32 sx = static_cast<i32>(
        std::floor((view.minX + 1.0f) / superSize));
    const i32 sz = static_cast<i32>(
        std::floor((view.minZ + 1.0f) / superSize));
    const auto courses = render::terraingen::masterRiversNear(
        ctx.controls, params.macro,
        net, static_cast<f32>(sx) * superSize,
        static_cast<f32>(sz) * superSize,
        static_cast<f32>(sx + 1) * superSize,
        static_cast<f32>(sz + 1) * superSize);
    // Only the courses BORN in this continent's core: the rect
    // also catches the neighbours' tails, truncated by the
    // selection — counting them as "lost" is the instrument's
    // bias, not the world's.
    const f32 coreMinX = static_cast<f32>(sx) * superSize +
                         net.superOrigin;
    const f32 coreMinZ = static_cast<f32>(sz) * superSize +
                         net.superOrigin;
    vector<u8> mine(courses.size(), 0);
    for (size_t i = 0; i < courses.size(); ++i) {
        if (courses[i].nodes.empty()) {
            continue;
        }
        const auto& head = courses[i].nodes.front();
        mine[i] = head.x >= coreMinX &&
                  head.x < coreMinX + superSize &&
                  head.z >= coreMinZ &&
                  head.z < coreMinZ + superSize;
    }
    vector<u8> toSea(courses.size(), 0);
    for (size_t i = 0; i < courses.size(); ++i) {
        toSea[i] = courses[i].reachesSea ? 1 : 0;
    }
    // The box-smooth moves a parent course's nodes by up to
    // ~130 m: the tributary's EXACT junction node needs the wider
    // radius to find it again.
    const f32 join2 = 320.0f * 320.0f;
    for (bool grew = true; grew;) {
        grew = false;
        for (size_t i = 0; i < courses.size(); ++i) {
            if (toSea[i] || courses[i].nodes.empty()) {
                continue;
            }
            const auto& tail = courses[i].nodes.back();
            for (size_t j = 0; j < courses.size() && !toSea[i];
                 ++j) {
                if (j == i || !toSea[j]) {
                    continue;
                }
                for (const auto& node : courses[j].nodes) {
                    const f32 dx = node.x - tail.x;
                    const f32 dz = node.z - tail.z;
                    if (dx * dx + dz * dz <= join2) {
                        toSea[i] = 1;
                        grew = true;
                        break;
                    }
                }
            }
        }
    }
    u32 sea = 0, counted = 0, heads[4] = {}, ruisseau = 0,
        riviere = 0, fleuve = 0;
    f32 longest = 0.0f;
    for (size_t i = 0; i < courses.size(); ++i) {
        if (!mine[i]) {
            continue;
        }
        ++counted;
        sea += toSea[i];
        f32 length = 0.0f;
        for (size_t k = 1; k < courses[i].nodes.size(); ++k) {
            length += std::hypot(courses[i].nodes[k].x -
                                     courses[i].nodes[k - 1].x,
                                 courses[i].nodes[k].z -
                                     courses[i].nodes[k - 1].z);
        }
        longest = glm::max(longest, length);
        if (!courses[i].nodes.empty()) {
            ++heads[glm::min(courses[i].nodes.front().headType, 3u)];
        }
        for (const auto& node : courses[i].nodes) {
            if (node.qArea >= params.hydrology.fleuveArea) {
                ++fleuve;
            } else if (node.qArea >= params.hydrology.riviereArea) {
                ++riviere;
            } else {
                ++ruisseau;
            }
        }
    }
    LOG_INFO("  continent (super {}, {}): {} master courses, {} to "
             "the sea ({:.0f} %), longest {:.1f} km; nodes by tier "
             "r/R/F {}/{}/{}; heads spring/neve/glacier/lake "
             "{}/{}/{}/{}",
             sx, sz, counted, sea,
             counted == 0 ? 0.0f
                          : 100.0f * static_cast<f32>(sea) /
                                static_cast<f32>(counted),
             longest / 1000.0f, ruisseau, riviere, fleuve, heads[0],
             heads[1], heads[2], heads[3]);
}

// Where the lakes sit against the zones: on a wall's foot or rim (a
// hollow the storey step traps), on a piece pond, or elsewhere (the
// hydrology's own).
void reportLakesVsZones(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& cp = ctx.cp;
    u32 nearWall = 0, onPond = 0, other = 0;
    for (const auto& lake : view.lakes) {
        const f32 lx = 0.5f * (lake.minX + lake.maxX);
        const f32 lz = 0.5f * (lake.minZ + lake.maxZ);
        const render::terraingen::ZoneSample zs =
            render::terraingen::zoneSampleAt(cp.world, cp.zones, lx, lz);
        if (zs.wallSteps > 0.0f && std::abs(zs.borderDist) < 200.0f) {
            ++nearWall;
        } else if (zs.pieceBasin > 0.5f) {
            ++onPond;
        } else {
            ++other;
        }
    }
    LOG_INFO("  lakes vs zones: within 200 m of a wall {}, on a piece pond "
             "{}, elsewhere {}",
             nearWall, onPond, other);
}

// Walls and gates: a 16 m raster of the map; gate blobs and wall
// stretches between them (4-connected components), the longest
// stretch without a passage (the rule: none over 400 m).
void reportWallsAndGates(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& cp = ctx.cp;
    const f32 step = 16.0f;
    const u32 n = static_cast<u32>(view.mapSize / step) + 1;
    vector<u8> kind(static_cast<size_t>(n) * n, 0); // 1 wall, 2 gate, 3 ridge
    vector<u8> gateKind(kind.size(), 0);
    u32 notch = 0, breach = 0, col = 0;
    for (u32 row = 0; row < n; ++row) {
        for (u32 c = 0; c < n; ++c) {
            const render::terraingen::ZoneSample zs =
                render::terraingen::zoneSampleAt(
                    cp.world, cp.zones, view.minX + c * step,
                    view.minZ + row * step);
            u8 k = 0;
            if (zs.gate > 0.5f) {
                k = 2;
                gateKind[static_cast<size_t>(row) * n + c] = zs.gateKind;
            } else if (zs.wall > 0.5f) {
                k = 1;
            } else if (zs.ridge > 0.5f * cp.zones.ridgeHeight) {
                k = 3;
            }
            kind[static_cast<size_t>(row) * n + c] = k;
        }
    }
    // Distance from every wall texel to the nearest gate (a 3-4
    // chamfer transform): how far one walks along a wall before
    // a passage. The honest form of "no wall over 400 m".
    vector<u32> dt(kind.size(), 1u << 20);
    for (u32 i = 0; i < kind.size(); ++i) {
        if (kind[i] == 2) {
            dt[i] = 0;
        }
    }
    const auto relax = [&](u32 i, i32 dr, i32 dc, u32 cost) {
        const i32 r = static_cast<i32>(i / n) + dr;
        const i32 c = static_cast<i32>(i % n) + dc;
        if (r < 0 || c < 0 || r >= static_cast<i32>(n) || c >= static_cast<i32>(n)) {
            return;
        }
        const u32 j = static_cast<u32>(r) * n + static_cast<u32>(c);
        dt[i] = glm::min(dt[i], dt[j] + cost);
    };
    for (u32 i = 0; i < kind.size(); ++i) {
        relax(i, -1, -1, 4); relax(i, -1, 0, 3); relax(i, -1, 1, 4); relax(i, 0, -1, 3);
    }
    for (u32 i = static_cast<u32>(kind.size()); i-- > 0;) {
        relax(i, 1, 1, 4); relax(i, 1, 0, 3); relax(i, 1, -1, 4); relax(i, 0, 1, 3);
    }
    vector<f32> wallToGate;
    for (u32 i = 0; i < kind.size(); ++i) {
        if (kind[i] == 1 && dt[i] < (1u << 20)) {
            wallToGate.push_back(static_cast<f32>(dt[i]) / 3.0f * step);
        }
    }
    std::sort(wallToGate.begin(), wallToGate.end());
    const f32 farthest = wallToGate.empty() ? 0.0f : wallToGate.back();
    const f32 far95 = wallToGate.empty() ? 0.0f : wallToGate[wallToGate.size() * 95 / 100];
    vector<u32> label(kind.size(), 0);
    u32 gates = 0, stretches = 0;
    vector<f32> extents;
    vector<u32> stack;
    for (u32 i = 0; i < kind.size(); ++i) {
        if (kind[i] == 0 || kind[i] == 3 || label[i]) {
            continue;
        }
        const u8 k = kind[i];
        u32 minC = n, maxC = 0, minR = n, maxR = 0;
        stack.assign(1, i);
        label[i] = 1;
        while (!stack.empty()) {
            const u32 j = stack.back();
            stack.pop_back();
            const u32 r = j / n, c = j % n;
            minC = glm::min(minC, c); maxC = glm::max(maxC, c);
            minR = glm::min(minR, r); maxR = glm::max(maxR, r);
            const i32 dr[4] = { 0, 0, -1, 1 };
            const i32 dc[4] = { -1, 1, 0, 0 };
            for (u32 d = 0; d < 4; ++d) {
                const i32 rr = static_cast<i32>(r) + dr[d];
                const i32 cc = static_cast<i32>(c) + dc[d];
                if (rr < 0 || cc < 0 || rr >= static_cast<i32>(n) ||
                    cc >= static_cast<i32>(n)) {
                    continue;
                }
                const u32 jj = static_cast<u32>(rr) * n + static_cast<u32>(cc);
                if (kind[jj] == k && !label[jj]) {
                    label[jj] = 1;
                    stack.push_back(jj);
                }
            }
        }
        if (k == 2) {
            ++gates;
            notch += gateKind[i] == 1;
            breach += gateKind[i] == 2;
            col += gateKind[i] == 3;
        } else {
            ++stretches;
            extents.push_back(static_cast<f32>(glm::max(maxC - minC, maxR - minR)) * step);
        }
    }
    std::sort(extents.begin(), extents.end());
    const f32 longest = extents.empty() ? 0.0f : extents.back();
    const f32 p95 = extents.empty() ? 0.0f : extents[extents.size() * 95 / 100];
    u32 over400 = 0;
    for (const f32 e : extents) {
        over400 += e > 400.0f;
    }
    LOG_INFO("  walls and gates: {} gates ({} notches, {} breaches, {} cols), "
             "{} wall stretches, longest {:.0f} m, p95 {:.0f} m, {} over 400 m; "
             "wall point to its nearest gate p95 {:.0f} m, farthest {:.0f} m",
             gates, notch, breach, col, stretches, longest, p95, over400,
             far95, farthest);
}

// The POI VISIBILITY (docs/POI-CATALOGUE.md §G, docs/PAYSAGE.md §4 bis
// principle 6): from how much of the walkable ground does one see the
// map's grand and a moyen; what each moyen summit sees; does a walk hide
// its destination before revealing it (the triangle). Lines of sight on
// the PUBLISHED ground at 16 m (what the player sees, erosion included),
// eye 1.7 m, targets = the summits of the sites as baked (the highest
// published point inside the kernel's core). Sites outside the map rect
// are not targets: the far terrain of a neighbour map is measured on
// that map. Writes visibility.png next to plan.png.
namespace vis {

struct Raster {
    f32 minX { 0.0f };
    f32 minZ { 0.0f };
    f32 step { 16.0f };
    u32 n { 0 };
    vector<f32> h;

    f32 at(u32 r, u32 c) const { return h[static_cast<size_t>(r) * n + c]; }
    // Bilinear height; outside the raster = the nearest texel.
    f32 sample(f32 x, f32 z) const {
        const f32 fx = glm::clamp((x - minX) / step, 0.0f,
                                  static_cast<f32>(n - 1) - 1.0e-3f);
        const f32 fz = glm::clamp((z - minZ) / step, 0.0f,
                                  static_cast<f32>(n - 1) - 1.0e-3f);
        const u32 c = static_cast<u32>(fx);
        const u32 r = static_cast<u32>(fz);
        const f32 tx = fx - static_cast<f32>(c);
        const f32 tz = fz - static_cast<f32>(r);
        const f32 a = glm::mix(at(r, c), at(r, c + 1), tx);
        const f32 b = glm::mix(at(r + 1, c), at(r + 1, c + 1), tx);
        return glm::mix(a, b, tz);
    }
    // Slope (rise / run) from central differences.
    f32 slope(f32 x, f32 z) const {
        const f32 hx = sample(x + step, z) - sample(x - step, z);
        const f32 hz = sample(x, z + step) - sample(x, z - step);
        return std::sqrt(hx * hx + hz * hz) / (2.0f * step);
    }
};

Raster rasterOf(const game::MapView& view, f32 step) {
    Raster r;
    r.minX = view.minX;
    r.minZ = view.minZ;
    r.step = step;
    r.n = static_cast<u32>(view.mapSize / step) + 1;
    r.h.resize(static_cast<size_t>(r.n) * r.n);
    for (u32 row = 0; row < r.n; ++row) {
        for (u32 c = 0; c < r.n; ++c) {
            r.h[static_cast<size_t>(row) * r.n + c] =
                view.height(r.minX + c * step, r.minZ + row * step);
        }
    }
    return r;
}

// Eye (ex, ez, ey) sees the target (tx, tz, ty): the ray stays above
// the ground, marched at 8 m. The first and last 16 m are skipped —
// the eye stands on the ground, the target IS the ground.
bool sees(const Raster& r, f32 ex, f32 ez, f32 ey, f32 tx, f32 tz, f32 ty) {
    const f32 dx = tx - ex;
    const f32 dz = tz - ez;
    const f32 len = std::sqrt(dx * dx + dz * dz);
    if (len < 32.0f) {
        return true;
    }
    constexpr f32 kStep = 8.0f;
    for (f32 d = 16.0f; d < len - 16.0f; d += kStep) {
        const f32 t = d / len;
        const f32 ground = r.sample(ex + dx * t, ez + dz * t);
        if (ground > glm::mix(ey, ty, t) + 0.5f) {
            return false;
        }
    }
    return true;
}

// A site that stands up: its SILHOUETTE as baked. Seen = any of: the
// summit (the highest published point within 30 % of its footprint
// radius of the centre); eight shoulders (the highest point of each
// azimuth ray between 0.3 and 1 radius); a crater's rim point facing
// the eye (`rim` = the rim radius, 0 = none); or the BODY along the
// eye's own ray — the nearest point inside the radius that stands at
// least 30 % of the prominence over the foot (`foot` = the ring at
// 1.2 radius) with a clear line of sight. A ridge, a mesa, a butte or
// a cliff-flanked summit shows its near wall long before — or instead
// of — its topmost texel, which the wall's own lip hides from the foot
// (measured: at the foot of a 433 m wall the summit target read
// "hidden").
struct Target {
    render::terraingen::PoiSite site;
    f32 x { 0.0f };
    f32 z { 0.0f };
    f32 h { 0.0f }; // summit height
    f32 foot { 0.0f };
    f32 rim { 0.0f };
    static constexpr u32 kShoulders = 8;
    f32 sx[kShoulders] {};
    f32 sz[kShoulders] {};
    f32 sh[kShoulders] {};
};

bool seesTarget(const Raster& r, f32 ex, f32 ez, f32 ey, const Target& t) {
    if (t.rim > 0.0f) {
        const f32 dx = ex - t.site.x;
        const f32 dz = ez - t.site.z;
        const f32 len = std::sqrt(dx * dx + dz * dz);
        if (len <= t.rim) {
            return true; // on the rim or in the bowl: the rim is all around
        }
        const f32 tx = t.site.x + dx / len * t.rim;
        const f32 tz = t.site.z + dz / len * t.rim;
        if (sees(r, ex, ez, ey, tx, tz, r.sample(tx, tz))) {
            return true;
        }
    }
    if (sees(r, ex, ez, ey, t.x, t.z, t.h)) {
        return true;
    }
    for (u32 k = 0; k < Target::kShoulders; ++k) {
        if (sees(r, ex, ez, ey, t.sx[k], t.sz[k], t.sh[k])) {
            return true;
        }
    }
    // The body along the eye's own ray, in one march: the horizon
    // angle runs, a point of the body at or over it is in view.
    const f32 dx = t.site.x - ex;
    const f32 dz = t.site.z - ez;
    const f32 len = std::sqrt(dx * dx + dz * dz);
    if (len < 16.0f) {
        return true;
    }
    const f32 body = t.foot + 0.3f * (t.h - t.foot);
    const f32 end = len + t.site.radius;
    f32 horizon = -1.0e9f;
    for (f32 d = 16.0f; d <= end; d += 8.0f) {
        const f32 g = r.sample(ex + dx / len * d, ez + dz / len * d);
        const f32 tangent = (g - ey) / d;
        if (d >= len - t.site.radius && g >= body && tangent >= horizon) {
            return true;
        }
        horizon = glm::max(horizon, tangent);
    }
    return false;
}

std::optional<Target> targetOf(const Raster& r,
                               const render::terraingen::PoiSite& s,
                               f32 seaLevel) {
    using render::terraingen::KernelShape;
    using render::terraingen::poiTraits;
    // Basins, pads, springs and mounds have no silhouette: not targets.
    const KernelShape shape = poiTraits(s.type).shape;
    if (s.height < 30.0f || shape == KernelShape::Basin ||
        shape == KernelShape::Pad || shape == KernelShape::Mound ||
        shape == KernelShape::Trench) {
        return std::nullopt;
    }
    Target t;
    t.site = s;
    t.x = s.x;
    t.z = s.z;
    t.h = -1.0e9f;
    // The summit: the highest point of the core — for a crater, of
    // the whole footprint (its rim stands around a bowl).
    const f32 core = shape == KernelShape::Crater
                         ? s.radius
                         : glm::min(0.3f * s.radius, 400.0f);
    for (f32 z = s.z - core; z <= s.z + core; z += r.step) {
        for (f32 x = s.x - core; x <= s.x + core; x += r.step) {
            if ((x - s.x) * (x - s.x) + (z - s.z) * (z - s.z) > core * core) {
                continue;
            }
            const f32 h = r.sample(x, z);
            if (h > t.h) {
                t.h = h;
                t.x = x;
                t.z = z;
            }
        }
    }
    if (t.h < seaLevel + 1.0f) {
        return std::nullopt;
    }
    for (u32 k = 0; k < 8; ++k) {
        const f32 ang = static_cast<f32>(k) * 0.7853982f;
        t.foot += r.sample(s.x + 1.2f * s.radius * std::cos(ang),
                           s.z + 1.2f * s.radius * std::sin(ang)) /
                  8.0f;
    }
    for (u32 k = 0; k < Target::kShoulders; ++k) {
        const f32 ang = static_cast<f32>(k) * 0.7853982f;
        t.sh[k] = -1.0e9f;
        for (f32 d = 0.3f * s.radius; d <= s.radius; d += r.step) {
            const f32 x = s.x + d * std::cos(ang);
            const f32 z = s.z + d * std::sin(ang);
            const f32 h = r.sample(x, z);
            if (h > t.sh[k]) {
                t.sh[k] = h;
                t.sx[k] = x;
                t.sz[k] = z;
            }
        }
    }
    if (shape == KernelShape::Crater) {
        // The rim: the ring (8 azimuths) whose mean height is highest.
        f32 best = -1.0e9f;
        for (f32 k = 0.2f; k <= 1.0f; k += 0.05f) {
            f32 mean = 0.0f;
            for (u32 a = 0; a < 8; ++a) {
                const f32 ang = static_cast<f32>(a) * 0.7853982f;
                mean += r.sample(s.x + k * s.radius * std::cos(ang),
                                 s.z + k * s.radius * std::sin(ang));
            }
            if (mean > best) {
                best = mean;
                t.rim = k * s.radius;
            }
        }
    }
    return t;
}

// Shaded ground with the visibility class painted over the walkable
// lattice, the targets as discs.
void writePng(const game::MapView& view, const Raster& r,
              const vector<u8>& cls, u32 latticeN, f32 latticeStep,
              const vector<Target>& grands, const vector<Target>& moyens) {
    constexpr u32 kN = 1024;
    const f32 px = view.mapSize / static_cast<f32>(kN);
    vector<u8> pixels(static_cast<size_t>(kN) * kN * 3);
    for (u32 row = 0; row < kN; ++row) {
        for (u32 col = 0; col < kN; ++col) {
            const f32 x = view.minX + (static_cast<f32>(col) + 0.5f) * px;
            const f32 z = view.minZ + (static_cast<f32>(row) + 0.5f) * px;
            const f32 h = r.sample(x, z);
            const f32 hx = r.sample(x + r.step, z) - r.sample(x - r.step, z);
            const f32 hz = r.sample(x, z + r.step) - r.sample(x, z - r.step);
            const f32 nx = -hx / (2.0f * r.step);
            const f32 nz = -hz / (2.0f * r.step);
            const f32 len = std::sqrt(nx * nx + nz * nz + 1.0f);
            const f32 lambert = glm::clamp(
                (nx * -0.55f + nz * -0.55f + 0.63f) / len, 0.0f, 1.0f);
            const f32 shade = 0.45f + 0.55f * lambert;
            glm::vec3 tint { 0.55f, 0.55f, 0.55f }; // not walkable
            if (h < view.seaLevel()) {
                tint = { 0.12f, 0.25f, 0.6f };
            } else {
                const u32 lc = glm::min(latticeN - 1,
                                        static_cast<u32>((x - view.minX) /
                                                         latticeStep));
                const u32 lr = glm::min(latticeN - 1,
                                        static_cast<u32>((z - view.minZ) /
                                                         latticeStep));
                switch (cls[static_cast<size_t>(lr) * latticeN + lc]) {
                case 1: tint = { 0.75f, 0.15f, 0.15f }; break; // sees none
                case 2: tint = { 0.95f, 0.8f, 0.2f }; break;   // moyen only
                case 3: tint = { 0.25f, 0.55f, 0.95f }; break; // grand only
                case 4: tint = { 0.3f, 0.75f, 0.3f }; break;   // both
                default: break;
                }
            }
            u8* p = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
            p[0] = static_cast<u8>(255.0f * glm::clamp(tint.x * shade, 0.0f, 1.0f));
            p[1] = static_cast<u8>(255.0f * glm::clamp(tint.y * shade, 0.0f, 1.0f));
            p[2] = static_cast<u8>(255.0f * glm::clamp(tint.z * shade, 0.0f, 1.0f));
        }
    }
    const auto disc = [&](f32 x, f32 z, i32 radius, u8 rr, u8 gg, u8 bb) {
        const i32 cc = static_cast<i32>((x - view.minX) / px);
        const i32 cr = static_cast<i32>((z - view.minZ) / px);
        for (i32 dr = -radius; dr <= radius; ++dr) {
            for (i32 dc = -radius; dc <= radius; ++dc) {
                const i32 d2 = dr * dr + dc * dc;
                if (d2 > radius * radius) {
                    continue;
                }
                const i32 row = cr + dr, col = cc + dc;
                if (row < 0 || col < 0 || row >= static_cast<i32>(kN) ||
                    col >= static_cast<i32>(kN)) {
                    continue;
                }
                u8* p = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
                const bool rim = d2 > (radius - 2) * (radius - 2);
                p[0] = rim ? 0 : rr;
                p[1] = rim ? 0 : gg;
                p[2] = rim ? 0 : bb;
            }
        }
    };
    for (const Target& t : moyens) {
        disc(t.x, t.z, 6, 255, 255, 255);
    }
    for (const Target& t : grands) {
        disc(t.x, t.z, 11, 255, 255, 255);
    }
    const auto png = view.mapDir / "visibility.png";
    stbi_write_png(png.string().c_str(), static_cast<int>(kN),
                   static_cast<int>(kN), 3, pixels.data(),
                   static_cast<int>(kN) * 3);
    LOG_INFO("landscape-report: visibility -> {}", png.string());
}

} // namespace vis

// The PATHS (docs/PAYSAGE.md §4 §5, §4 bis principle 4): a walk of the
// POI plan is a straight line of the plan; the path is where a walker
// goes on the PUBLISHED ground — the least-cost route between the two
// sites on the 16 m raster. The cost is a walker's: length weighted by
// the grade along the move, a cliff to bench across, water by its tier
// (a brook is stepped over, a rivière wants its ford, a fleuve a
// bridge, a lake or the sea is swum). The zone walls weigh nothing of
// their own: a gate is a door only if the real ground makes the route
// take it. Measures the routes against the plan (detour, grade, how
// much of the route runs in the plan's corridor, the water crossings)
// and leaves them in the context for the triangle (reportPoiVisibility
// walks them like the plan's lines). Writes paths.png.
namespace paths {

enum Water : u8 { Dry = 0, Brook = 1, River = 2, Fleuve = 3, Still = 4 };

// The walker's costs, hand-tuned: meters of flat walk.
struct Costs {
    f32 gradeRef { 0.12f };      // a move at this grade costs twice its length
    f32 cliffSlope { 0.5774f };  // ground over 30 deg: a bench to cut
    f32 cliffMul { 4.0f };
    // Walking IN a course, by tier: a brook's bed is a poor path, a
    // rivière's a wade, a fleuve's a swim.
    f32 wadeMul[4] { 1.0f, 2.0f, 8.0f, 40.0f };
    f32 swimMul { 40.0f };       // still water
    f32 enter[4] { 0.0f, 20.0f, 400.0f, 3000.0f }; // dry, brook, rivière, fleuve
    f32 fordEnter { 30.0f };
};

struct Field {
    const vis::Raster* r { nullptr };
    vector<u8> water; // Water per cell
    vector<u8> ford;  // 1 within reach of a ford spot
    vector<u8> used;  // routes through the cell (the shared trunks)

    u32 n() const { return r->n; }
    f32 x(u32 c) const { return r->minX + static_cast<f32>(c) * r->step; }
    f32 z(u32 row) const { return r->minZ + static_cast<f32>(row) * r->step; }
};

Field buildField(const game::MapView& view, const vis::Raster& r) {
    Field f;
    f.r = &r;
    const u32 n = r.n;
    f.water.assign(static_cast<size_t>(n) * n, Dry);
    f.ford.assign(f.water.size(), 0);
    f.used.assign(f.water.size(), 0);
    const auto stamp = [&](vector<u8>& grid, f32 x, f32 z, f32 radius, u8 v) {
        const i32 c0 = static_cast<i32>(std::floor((x - radius - r.minX) / r.step));
        const i32 c1 = static_cast<i32>(std::ceil((x + radius - r.minX) / r.step));
        const i32 r0 = static_cast<i32>(std::floor((z - radius - r.minZ) / r.step));
        const i32 r1 = static_cast<i32>(std::ceil((z + radius - r.minZ) / r.step));
        for (i32 row = glm::max(r0, 0); row <= glm::min(r1, static_cast<i32>(n) - 1); ++row) {
            for (i32 c = glm::max(c0, 0); c <= glm::min(c1, static_cast<i32>(n) - 1); ++c) {
                const f32 dx = f.x(static_cast<u32>(c)) - x;
                const f32 dz = f.z(static_cast<u32>(row)) - z;
                if (dx * dx + dz * dz <= radius * radius) {
                    u8& cell = grid[static_cast<size_t>(row) * n + c];
                    cell = glm::max(cell, v);
                }
            }
        }
    };
    // The courses: a band at least 12 m of half-width (no diagonal move
    // slips through a brook), by the tier OF THE POINT; a point with no
    // ribbon (the hang gate) is no water.
    for (const auto& river : view.rivers) {
        for (size_t k = 0; k + 1 < river.points.size(); ++k) {
            const auto& p = river.points[k];
            const auto& q = river.points[k + 1];
            if (p.halfWidth < 0.5f || q.halfWidth < 0.5f) {
                continue;
            }
            const f32 len = std::hypot(q.x - p.x, q.z - p.z);
            if (len > 200.0f) {
                continue;
            }
            const u32 steps = glm::max(1u, static_cast<u32>(len / 8.0f));
            for (u32 s = 0; s <= steps; ++s) {
                const f32 t = static_cast<f32>(s) / static_cast<f32>(steps);
                stamp(f.water, glm::mix(p.x, q.x, t), glm::mix(p.z, q.z, t),
                      glm::max(glm::mix(p.halfWidth, q.halfWidth, t), 12.0f),
                      static_cast<u8>(1 + glm::min<u32>(p.tier, 2)));
            }
        }
        for (const Vec2& spot : river.fords) {
            stamp(f.ford, spot.x, spot.y,
                  glm::max(2.0f * view.params.finalize.fordRadius, 24.0f), 1);
        }
    }
    // Still water: the sea and the lakes (the bodies without the courses).
    render::WaterBodies still = view.bodies;
    still.rivers.clear();
    for (u32 row = 0; row < n; ++row) {
        for (u32 c = 0; c < n; ++c) {
            const f32 h = r.at(row, c);
            if (h < view.seaLevel() + 0.5f ||
                render::terrain::waterSurfaceAt(still, f.x(c), f.z(row), h + 1.0f)) {
                f.water[static_cast<size_t>(row) * n + c] = Still;
            }
        }
    }
    return f;
}

// The cost of the move from cell `from` to its neighbour `to` (`run`
// meters apart).
f32 moveCost(const Field& f, const Costs& k, u32 from, u32 to, f32 run) {
    const vis::Raster& r = *f.r;
    const f32 grade = std::abs(r.h[to] - r.h[from]) / run;
    f32 mul = 1.0f + (grade / k.gradeRef) * (grade / k.gradeRef);
    const u32 row = to / r.n;
    const u32 c = to % r.n;
    if (row > 0 && c > 0 && row + 1 < r.n && c + 1 < r.n) {
        const f32 hx = r.at(row, c + 1) - r.at(row, c - 1);
        const f32 hz = r.at(row + 1, c) - r.at(row - 1, c);
        if (std::sqrt(hx * hx + hz * hz) / (2.0f * r.step) > k.cliffSlope) {
            mul *= k.cliffMul;
        }
    }
    const u8 w = f.water[to];
    f32 cost = 0.0f;
    if (w == Still) {
        mul *= k.swimMul;
    } else if (w != Dry) {
        mul *= k.wadeMul[w];
        if (f.water[from] == Dry) {
            cost += (w == River && f.ford[to]) ? k.fordEnter : k.enter[w];
        }
    }
    return cost + run * mul;
}

// A* from (ax, az) to the first cell within `goalRadius` of (bx, bz),
// inside the window of the two ends grown by `margin`. The cells of
// the route, start first; empty when the goal is out of reach.
vector<u32> route(const Field& f, const Costs& k, f32 ax, f32 az, f32 bx,
                  f32 bz, f32 goalRadius, f32 margin) {
    const vis::Raster& r = *f.r;
    const i32 n = static_cast<i32>(r.n);
    const auto cellOf = [&](f32 v, f32 lo) {
        return glm::clamp(static_cast<i32>(std::lround((v - lo) / r.step)), 0, n - 1);
    };
    const i32 c0 = cellOf(glm::min(ax, bx) - margin, r.minX);
    const i32 c1 = cellOf(glm::max(ax, bx) + margin, r.minX);
    const i32 r0 = cellOf(glm::min(az, bz) - margin, r.minZ);
    const i32 r1 = cellOf(glm::max(az, bz) + margin, r.minZ);
    const i32 w = c1 - c0 + 1;
    const i32 hgt = r1 - r0 + 1;
    vector<f32> best(static_cast<size_t>(w) * hgt, 1.0e30f);
    vector<u32> parent(best.size(), 0xffffffffu);
    using Entry = std::pair<f32, u32>; // f-score, window index
    std::priority_queue<Entry, vector<Entry>, std::greater<Entry>> open;
    const auto heuristic = [&](i32 row, i32 c) {
        return glm::max(std::hypot(f.x(static_cast<u32>(c)) - bx,
                                   f.z(static_cast<u32>(row)) - bz) -
                            goalRadius,
                        0.0f);
    };
    const i32 sc = cellOf(ax, r.minX);
    const i32 sr = cellOf(az, r.minZ);
    const u32 start = static_cast<u32>((sr - r0) * w + (sc - c0));
    best[start] = 0.0f;
    open.push({ heuristic(sr, sc), start });
    u32 goal = 0xffffffffu;
    while (!open.empty()) {
        const auto [score, at] = open.top();
        open.pop();
        const i32 row = r0 + static_cast<i32>(at) / w;
        const i32 c = c0 + static_cast<i32>(at) % w;
        const f32 h = heuristic(row, c);
        if (score > best[at] + h + 1.0e-3f) {
            continue; // a stale entry
        }
        if (h <= 0.0f) {
            goal = at;
            break;
        }
        const u32 from = static_cast<u32>(row * n + c);
        for (i32 dr = -1; dr <= 1; ++dr) {
            for (i32 dc = -1; dc <= 1; ++dc) {
                const i32 nr = row + dr, nc = c + dc;
                if ((dr == 0 && dc == 0) || nr < r0 || nr > r1 || nc < c0 ||
                    nc > c1) {
                    continue;
                }
                const f32 run = r.step * (dr != 0 && dc != 0 ? 1.41421356f : 1.0f);
                const u32 next = static_cast<u32>((nr - r0) * w + (nc - c0));
                const f32 g = best[at] +
                              moveCost(f, k, from, static_cast<u32>(nr * n + nc), run);
                if (g < best[next]) {
                    best[next] = g;
                    parent[next] = at;
                    open.push({ g + heuristic(nr, nc), next });
                }
            }
        }
    }
    vector<u32> cells;
    for (u32 at = goal; at != 0xffffffffu; at = parent[at]) {
        cells.push_back(static_cast<u32>((r0 + static_cast<i32>(at) / w) * n +
                                         (c0 + static_cast<i32>(at) % w)));
    }
    std::reverse(cells.begin(), cells.end());
    return cells;
}

// Distance from (x, z) to the segment p -> q.
f32 segmentDistance(f32 x, f32 z, Vec2 p, Vec2 q) {
    const Vec2 d = q - p;
    const f32 len2 = glm::dot(d, d);
    const f32 t = len2 > 0.0f
                      ? glm::clamp(((x - p.x) * d.x + (z - p.y) * d.y) / len2, 0.0f, 1.0f)
                      : 0.0f;
    return std::hypot(x - (p.x + d.x * t), z - (p.y + d.y * t));
}

} // namespace paths

void reportPaths(ReportContext& ctx, const vis::Raster& r) {
    using render::terraingen::PoiSite;
    const game::MapView& view = *ctx.view;
    const auto& cp = ctx.cp;
    const auto t0 = std::chrono::steady_clock::now();
    paths::Field field = paths::buildField(view, r);
    const paths::Costs costs;
    const auto edges = render::terraingen::poiEdgesNear(
        cp.world, cp.poi, view.minX, view.minZ, view.maxX, view.maxZ,
        zonesOf(cp));

    const u32 n = r.n;
    vector<f32> detours, crowDetours, lengths, offPlan, inCorridor, steepest,
        over10, over20, over35, climbs;
    f64 totalKm = 0.0, swumM = 0.0, wadedM = 0.0, cliffM = 0.0;
    u32 unreached = 0;
    u32 crossings[4] = {}, atFord = 0;
    vector<f32> fordMiss; // a rivière crossed off a ford: meters to the nearest ford
    vector<str> bridges, perPath;
    for (const auto& e : edges) {
        const PoiSite& a = e.a;
        const PoiSite& b = e.b;
        if (!view.inside(a.x, a.z) || !view.inside(b.x, b.z)) {
            continue;
        }
        // Foot to foot, like the walk of the plan.
        const f32 l1 = std::hypot(e.wx - a.x, e.wz - a.z);
        const f32 l2 = std::hypot(b.x - e.wx, b.z - e.wz);
        const f32 footA = glm::min(a.radius, 0.4f * (l1 + l2));
        const f32 footB = glm::min(b.radius, 0.4f * (l1 + l2));
        const f32 planLen = l1 + l2 - footA - footB;
        if (planLen < 200.0f) {
            continue;
        }
        const vector<u32> cells =
            paths::route(field, costs, a.x, a.z, b.x, b.z, footB, 1500.0f);
        if (cells.size() < 2) {
            ++unreached;
            continue;
        }
        // The route past a's foot; its cells feed the water and the
        // grade census, its smoothed line the length and the triangle.
        size_t first = 0;
        while (first + 2 < cells.size() &&
               std::hypot(field.x(cells[first] % n) - a.x,
                          field.z(cells[first] / n) - a.z) < footA) {
            ++first;
        }
        vector<Vec2> line;
        for (size_t i = first; i < cells.size(); ++i) {
            line.push_back({ field.x(cells[i] % n), field.z(cells[i] / n) });
            field.used[cells[i]] = static_cast<u8>(
                glm::min<u32>(field.used[cells[i]] + 1u, 255u));
        }
        for (u32 pass = 0; pass < 3; ++pass) { // the 8-neighbour staircase
            vector<Vec2> smooth = line;
            for (size_t i = 1; i + 1 < line.size(); ++i) {
                smooth[i] = 0.25f * line[i - 1] + 0.5f * line[i] + 0.25f * line[i + 1];
            }
            line.swap(smooth);
        }
        f32 length = 0.0f;
        for (size_t i = 1; i < line.size(); ++i) {
            length += glm::distance(line[i - 1], line[i]);
        }
        if (length < 100.0f) {
            continue;
        }
        // Resampled every 25 m (a gate is 80 m wide).
        RoutedPath path;
        path.a = a;
        path.b = b;
        path.length = length;
        {
            f32 walked = 0.0f, next = 0.0f;
            path.points.push_back(line.front());
            for (size_t i = 1; i < line.size(); ++i) {
                const f32 seg = glm::distance(line[i - 1], line[i]);
                while (seg > 0.0f && next + 25.0f <= walked + seg) {
                    next += 25.0f;
                    path.points.push_back(
                        glm::mix(line[i - 1], line[i], (next - walked) / seg));
                }
                walked += seg;
            }
            path.points.push_back(line.back());
        }

        // Against the plan: detour, distance off the plan's line, share
        // of the route inside the plan's corridor tube.
        const Vec2 pa { a.x, a.z }, pw { e.wx, e.wz }, pb { b.x, b.z };
        f32 off = 0.0f;
        u32 corridor = 0;
        for (const Vec2 p : path.points) {
            off += glm::min(paths::segmentDistance(p.x, p.y, pa, pw),
                            paths::segmentDistance(p.x, p.y, pw, pb));
            corridor += ctx.controls.at(p.x, p.y).corridor > 0.5f;
        }
        // The grade, on the route's own moves (the smoothed line cuts
        // the switchbacks straight up the slope): per move, and the
        // steepest net rise over 100 m of route.
        f32 climb = 0.0f, worst = 0.0f, moved = 0.0f;
        f32 m10 = 0.0f, m20 = 0.0f, m35 = 0.0f;
        Vec2 worstAt { 0.0f };
        {
            vector<f32> along { 0.0f };
            size_t tail = first;
            for (size_t i = first + 1; i < cells.size(); ++i) {
                const f32 run = std::hypot(
                    field.x(cells[i] % n) - field.x(cells[i - 1] % n),
                    field.z(cells[i] / n) - field.z(cells[i - 1] / n));
                const f32 rise = r.h[cells[i]] - r.h[cells[i - 1]];
                const f32 grade = std::abs(rise) / run;
                moved += run;
                climb += glm::max(rise, 0.0f);
                m10 += grade > 0.10f ? run : 0.0f;
                m20 += grade > 0.20f ? run : 0.0f;
                m35 += grade > 0.35f ? run : 0.0f;
                along.push_back(moved);
                while (moved - along[tail + 1 - first] >= 100.0f) {
                    ++tail;
                }
                const f32 span = moved - along[tail - first];
                if (span >= 100.0f) {
                    const f32 net =
                        std::abs(r.h[cells[i]] - r.h[cells[tail]]) / span;
                    if (net > worst) {
                        worst = net;
                        worstAt = { field.x(cells[i] % n), field.z(cells[i] / n) };
                    }
                }
            }
        }
        const f32 g10 = m10, g20 = m20, g35 = m35;
        const f32 samples = glm::max(moved, 1.0f);
        const f32 lineSamples = static_cast<f32>(path.points.size());
        perPath.push_back(fmt::format(
            "{} ({:.0f}, {:.0f}) -> {} ({:.0f}, {:.0f}): {:.2f} km, x{:.2f} "
            "the plan line, {:.0f} % in its corridor, steepest 100 m {:.0f} % "
            "at ({:.0f}, {:.0f}), over 20 % on {:.0f} % of it",
            render::terraingen::poiTypeName(a.type), a.x, a.z,
            render::terraingen::poiTypeName(b.type), b.x, b.z, length * 0.001f,
            length / planLen, 100.0f * static_cast<f32>(corridor) / lineSamples,
            100.0f * worst, worstAt.x, worstAt.y, 100.0f * m20 / samples));
        detours.push_back(length / planLen);
        crowDetours.push_back(
            length / glm::max(std::hypot(b.x - a.x, b.z - a.z) - footA - footB, 100.0f));
        lengths.push_back(length);
        offPlan.push_back(off / lineSamples);
        inCorridor.push_back(100.0f * static_cast<f32>(corridor) / lineSamples);
        steepest.push_back(100.0f * worst);
        over10.push_back(100.0f * g10 / samples);
        over20.push_back(100.0f * g20 / samples);
        over35.push_back(100.0f * g35 / samples);
        climbs.push_back(climb / (length * 0.001f));
        totalKm += length * 0.001;

        // The water and the cliffs along the cells.
        u8 inWater = paths::Dry;
        bool forded = false;
        u32 enteredAt = 0;
        const auto closeCrossing = [&]() {
            if (inWater == paths::Dry || inWater == paths::Still) {
                return;
            }
            ++crossings[inWater];
            const f32 x = field.x(enteredAt % n);
            const f32 z = field.z(enteredAt / n);
            if (inWater >= paths::River) {
                ctx.pathCrossings.push_back({ x, z, static_cast<f32>(inWater) });
            }
            if (inWater == paths::River) {
                atFord += forded;
                if (!forded) {
                    f32 nearest = 1.0e9f;
                    for (const auto& river : view.rivers) {
                        for (const Vec2& spot : river.fords) {
                            nearest = glm::min(nearest,
                                               std::hypot(spot.x - x, spot.y - z));
                        }
                    }
                    fordMiss.push_back(nearest);
                }
            } else if (inWater == paths::Fleuve) {
                bridges.push_back(fmt::format(
                    "{} ({:.0f}, {:.0f}) -> {} ({:.0f}, {:.0f}) crosses a fleuve "
                    "at ({:.0f}, {:.0f})",
                    render::terraingen::poiTypeName(a.type), a.x, a.z,
                    render::terraingen::poiTypeName(b.type), b.x, b.z, x, z));
            }
        };
        for (size_t i = first + 1; i < cells.size(); ++i) {
            const u32 cell = cells[i];
            const f32 run = std::hypot(
                field.x(cell % n) - field.x(cells[i - 1] % n),
                field.z(cell / n) - field.z(cells[i - 1] / n));
            const u8 w = field.water[cell];
            if (w == paths::Still) {
                swumM += run;
            } else if (w != paths::Dry) {
                wadedM += run;
            }
            if (r.slope(field.x(cell % n), field.z(cell / n)) > costs.cliffSlope) {
                cliffM += run;
            }
            const bool course = w != paths::Dry && w != paths::Still;
            if (course) {
                if (inWater == paths::Dry || inWater == paths::Still) {
                    enteredAt = cell;
                    forded = false;
                    inWater = w;
                }
                inWater = glm::max(inWater, w);
                forded = forded || field.ford[cell];
            } else {
                closeCrossing();
                inWater = paths::Dry;
            }
        }
        closeCrossing();
        ctx.paths.push_back(std::move(path));
    }

    // The shared trunks: route length on cells two routes or more use.
    u64 usedCells = 0, sharedCells = 0;
    for (const u8 u : field.used) {
        usedCells += u > 0;
        sharedCells += u > 1;
    }
    const f64 seconds = std::chrono::duration<f64>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    const f64 km = glm::max(totalKm, 1.0e-3);
    LOG_INFO("  paths: {} routed foot to foot on the published ground at 16 m "
             "({} out of reach), {:.1f} km, median {:.1f} km ({:.1f} s)",
             ctx.paths.size(), unreached, totalKm,
             median(lengths) * 0.001f, seconds);
    LOG_INFO("  paths: against the plan — route / plan line median x{:.2f}, "
             "p90 x{:.2f} (route / crow line median x{:.2f}); off the plan line "
             "median {:.0f} m, p90 {:.0f} m; in the plan's corridor median "
             "{:.0f} % of the route; cells shared by two routes or more {:.0f} %",
             median(detours), percentile(detours, 90), median(crowDetours),
             median(offPlan), percentile(offPlan, 90), median(inCorridor),
             100.0 * sharedCells / glm::max<u64>(usedCells, 1));
    LOG_INFO("  paths: the grade — steepest 100 m median {:.0f} %, p90 {:.0f} %; "
             "share of a route over 10 % median {:.0f} %, over 20 % {:.0f} %, "
             "over 35 % {:.0f} %; climb median {:.0f} m per km; on ground over "
             "30 deg {:.0f} m per km",
             median(steepest), percentile(steepest, 90), median(over10),
             median(over20), median(over35), median(climbs), cliffM / km);
    LOG_INFO("  paths: the water — brooks crossed {} ({:.1f} per km), rivieres "
             "{} of which at a ford {} (off a ford: nearest ford median {:.0f} "
             "m), fleuves {} (bridge sites); waded {:.0f} m per km, swum {:.0f} "
             "m per km",
             crossings[paths::Brook], crossings[paths::Brook] / km,
             crossings[paths::River], atFord,
             fordMiss.empty() ? 0.0f : median(fordMiss),
             crossings[paths::Fleuve], wadedM / km, swumM / km);
    for (const str& line : bridges) {
        LOG_INFO("    {}", line);
    }
    for (const str& line : perPath) {
        LOG_INFO("    {}", line);
    }

    // paths.png: the shaded ground, the water, the walls and their
    // gates, the plan's lines (grey) under the routes (orange; red
    // where two share the cell).
    constexpr u32 kN = 1024;
    const f32 px = view.mapSize / static_cast<f32>(kN);
    vector<u8> pixels(static_cast<size_t>(kN) * kN * 3);
    for (u32 row = 0; row < kN; ++row) {
        for (u32 col = 0; col < kN; ++col) {
            const f32 x = view.minX + (static_cast<f32>(col) + 0.5f) * px;
            const f32 z = view.minZ + (static_cast<f32>(row) + 0.5f) * px;
            const f32 hx = r.sample(x + r.step, z) - r.sample(x - r.step, z);
            const f32 hz = r.sample(x, z + r.step) - r.sample(x, z - r.step);
            const f32 nx = -hx / (2.0f * r.step);
            const f32 nz = -hz / (2.0f * r.step);
            const f32 len = std::sqrt(nx * nx + nz * nz + 1.0f);
            const f32 shade =
                0.45f + 0.55f * glm::clamp((nx * -0.55f + nz * -0.55f + 0.63f) / len,
                                           0.0f, 1.0f);
            const u32 c = glm::min(n - 1, static_cast<u32>((x - r.minX) / r.step + 0.5f));
            const u32 rr = glm::min(n - 1, static_cast<u32>((z - r.minZ) / r.step + 0.5f));
            const u8 w = field.water[static_cast<size_t>(rr) * n + c];
            glm::vec3 tint { 0.62f, 0.66f, 0.55f };
            if (w == paths::Still) {
                tint = { 0.12f, 0.25f, 0.6f };
            } else if (w != paths::Dry) {
                tint = { 0.3f, 0.55f, 0.9f };
            } else {
                const auto zs =
                    render::terraingen::zoneSampleAt(cp.world, cp.zones, x, z);
                if (zs.gate > 0.5f) {
                    tint = { 0.3f, 0.8f, 0.3f };
                } else if (zs.wall > 0.5f) {
                    tint = { 0.45f, 0.3f, 0.3f };
                }
            }
            u8* p = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
            p[0] = static_cast<u8>(255.0f * glm::clamp(tint.x * shade, 0.0f, 1.0f));
            p[1] = static_cast<u8>(255.0f * glm::clamp(tint.y * shade, 0.0f, 1.0f));
            p[2] = static_cast<u8>(255.0f * glm::clamp(tint.z * shade, 0.0f, 1.0f));
        }
    }
    const auto dot = [&](f32 x, f32 z, i32 radius, u8 rr, u8 gg, u8 bb) {
        const i32 cc = static_cast<i32>((x - view.minX) / px);
        const i32 cr = static_cast<i32>((z - view.minZ) / px);
        for (i32 dr = -radius; dr <= radius; ++dr) {
            for (i32 dc = -radius; dc <= radius; ++dc) {
                const i32 row = cr + dr, col = cc + dc;
                if (dr * dr + dc * dc > radius * radius || row < 0 || col < 0 ||
                    row >= static_cast<i32>(kN) || col >= static_cast<i32>(kN)) {
                    continue;
                }
                u8* p = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
                p[0] = rr;
                p[1] = gg;
                p[2] = bb;
            }
        }
    };
    const auto stroke = [&](Vec2 p, Vec2 q, i32 radius, u8 rr, u8 gg, u8 bb) {
        const u32 steps = glm::max(1u, static_cast<u32>(glm::distance(p, q) / (0.5f * px)));
        for (u32 s = 0; s <= steps; ++s) {
            const Vec2 at = glm::mix(p, q, static_cast<f32>(s) / static_cast<f32>(steps));
            dot(at.x, at.y, radius, rr, gg, bb);
        }
    };
    for (const auto& e : edges) {
        if (view.inside(e.a.x, e.a.z) && view.inside(e.b.x, e.b.z)) {
            stroke({ e.a.x, e.a.z }, { e.wx, e.wz }, 0, 90, 90, 90);
            stroke({ e.wx, e.wz }, { e.b.x, e.b.z }, 0, 90, 90, 90);
        }
    }
    for (const RoutedPath& path : ctx.paths) {
        for (size_t i = 1; i < path.points.size(); ++i) {
            const Vec2 p = path.points[i];
            const u32 c = glm::min(n - 1, static_cast<u32>((p.x - r.minX) / r.step + 0.5f));
            const u32 rr = glm::min(n - 1, static_cast<u32>((p.y - r.minZ) / r.step + 0.5f));
            const bool shared = field.used[static_cast<size_t>(rr) * n + c] > 1;
            stroke(path.points[i - 1], p, 1, 255, shared ? 40 : 150, shared ? 40 : 0);
        }
    }
    for (const RoutedPath& path : ctx.paths) {
        dot(path.a.x, path.a.z, 5, 255, 255, 255);
        dot(path.b.x, path.b.z, 5, 255, 255, 255);
    }
    const auto png = view.mapDir / "paths.png";
    stbi_write_png(png.string().c_str(), static_cast<int>(kN),
                   static_cast<int>(kN), 3, pixels.data(),
                   static_cast<int>(kN) * 3);
    LOG_INFO("landscape-report: paths -> {}", png.string());
}

// The SETTLEMENT SITES the ground offers (docs/PAYSAGE.md §4 §5): no
// site exists in the generator yet; this reads the published ground for
// where a hamlet, a village, a town COULD stand — a dry pad of its size
// under 5 degrees (60 / 150 / 300 m), for the reason its tier asks
// (water within reach; a confluence, a bridge head, a lake shore; a
// great confluence, an estuary, a fleuve bank) — then picks greedily by
// score at the tier's spacing. The supply (how much land is buildable
// as it stands, how much more with a pad cut into ground under 10
// degrees) and the picked network against the §4 §5 spacings: the
// numbers the placement rule is designed from. Writes settlements.png.
namespace sites {

enum Tier : u32 { Hamlet = 0, Village, Town, kTiers };
const char* const kTierName[kTiers] = { "hamlet", "village", "town" };
constexpr u32 kPadCells[kTiers] = { 4, 9, 19 }; // 64 / 144 / 304 m at 16 m
constexpr f32 kSpacing[kTiers] = { 800.0f, 2500.0f, 8000.0f };
constexpr f32 kClearOfHigher[kTiers] = { 600.0f, 1500.0f, 0.0f };

// Summed-area table over an n x n grid.
struct Sat {
    u32 n { 0 };
    vector<f64> s;
    Sat(u32 size, const vector<f32>& v)
        : n { size }, s((size + 1) * static_cast<size_t>(size + 1), 0.0) {
        for (u32 r = 0; r < n; ++r) {
            f64 row = 0.0;
            for (u32 c = 0; c < n; ++c) {
                row += v[static_cast<size_t>(r) * n + c];
                s[static_cast<size_t>(r + 1) * (n + 1) + c + 1] =
                    s[static_cast<size_t>(r) * (n + 1) + c + 1] + row;
            }
        }
    }
    // Sum over rows [r0, r1), columns [c0, c1).
    f64 sum(u32 r0, u32 c0, u32 r1, u32 c1) const {
        const auto at = [&](u32 r, u32 c) {
            return s[static_cast<size_t>(r) * (n + 1) + c];
        };
        return at(r1, c1) - at(r0, c1) - at(r1, c0) + at(r0, c0);
    }
};

// Meters from every cell to the nearest set cell of `mask` (3-4 chamfer).
vector<f32> distanceTo(const vector<u8>& mask, u32 n, f32 step) {
    constexpr u32 kFar = 1u << 28;
    vector<u32> d(mask.size(), kFar);
    for (size_t i = 0; i < mask.size(); ++i) {
        if (mask[i]) {
            d[i] = 0;
        }
    }
    const auto relax = [&](u32 r, u32 c, i32 dr, i32 dc, u32 w) {
        const i32 rr = static_cast<i32>(r) + dr, cc = static_cast<i32>(c) + dc;
        if (rr < 0 || cc < 0 || rr >= static_cast<i32>(n) ||
            cc >= static_cast<i32>(n)) {
            return;
        }
        u32& here = d[static_cast<size_t>(r) * n + c];
        here = glm::min(here, d[static_cast<size_t>(rr) * n + cc] + w);
    };
    for (u32 r = 0; r < n; ++r) {
        for (u32 c = 0; c < n; ++c) {
            relax(r, c, 0, -1, 3);
            relax(r, c, -1, 0, 3);
            relax(r, c, -1, -1, 4);
            relax(r, c, -1, 1, 4);
        }
    }
    for (u32 r = n; r-- > 0;) {
        for (u32 c = n; c-- > 0;) {
            relax(r, c, 0, 1, 3);
            relax(r, c, 1, 0, 3);
            relax(r, c, 1, 1, 4);
            relax(r, c, 1, -1, 4);
        }
    }
    vector<f32> out(d.size());
    for (size_t i = 0; i < d.size(); ++i) {
        out[i] = d[i] >= kFar ? 1.0e9f : static_cast<f32>(d[i]) / 3.0f * step;
    }
    return out;
}

struct Site {
    f32 x { 0.0f }, z { 0.0f };
    f32 score { 0.0f };
    const char* why { "" };
};

} // namespace sites

void reportSettlements(const ReportContext& ctx, const vis::Raster& r) {
    using namespace sites;
    vector<render::terraingen::Village> ctxVillages; // the bake's, for the png
    vector<render::terraingen::Village> ctxHamlets; // after the villages
    vector<render::terraingen::MapPath> ctxPaths;
    const game::MapView& view = *ctx.view;
    const paths::Field field = paths::buildField(view, r);
    const u32 n = r.n;
    const size_t cells = static_cast<size_t>(n) * n;

    // Per cell: slope (degrees), the water masks.
    vector<f32> slopeDeg(cells, 0.0f), wetCell(cells, 0.0f), steep(cells, 0.0f);
    vector<u8> course(cells, 0), riviere(cells, 0), fleuve(cells, 0),
        lake(cells, 0);
    u32 land = 0;
    for (u32 row = 0; row < n; ++row) {
        for (u32 c = 0; c < n; ++c) {
            const size_t i = static_cast<size_t>(row) * n + c;
            slopeDeg[i] = std::atan(r.slope(field.x(c), field.z(row))) * 57.29578f;
            steep[i] = slopeDeg[i] > 15.0f ? 1.0f : 0.0f;
            const u8 w = field.water[i];
            wetCell[i] = w != paths::Dry ? 1.0f : 0.0f;
            course[i] = w >= paths::Brook && w <= paths::Fleuve;
            riviere[i] = w == paths::River || w == paths::Fleuve;
            fleuve[i] = w == paths::Fleuve;
            lake[i] = w == paths::Still && r.h[i] >= view.seaLevel() + 0.5f;
            land += w == paths::Dry;
        }
    }
    const Sat slopeSat { n, slopeDeg }, wetSat { n, wetCell }, steepSat { n, steep };
    const vector<f32> dCourse = distanceTo(course, n, r.step);
    const vector<f32> dRiviere = distanceTo(riviere, n, r.step);
    const vector<f32> dFleuve = distanceTo(fleuve, n, r.step);
    const vector<f32> dLake = distanceTo(lake, n, r.step);

    // The confluences (a course's mouth on another course), the
    // estuaries (a fleuve's mouth at the sea), the bridge heads (where
    // a route crosses a riviere or a fleuve), as masks.
    vector<u8> confluence(cells, 0), grandConfluence(cells, 0), estuary(cells, 0),
        bridge(cells, 0);
    u32 confluences = 0, grandConfluences = 0, estuaries = 0;
    const auto mark = [&](vector<u8>& mask, f32 x, f32 z) {
        const u32 c = static_cast<u32>(
            glm::clamp((x - r.minX) / r.step, 0.0f, static_cast<f32>(n - 1)));
        const u32 row = static_cast<u32>(
            glm::clamp((z - r.minZ) / r.step, 0.0f, static_cast<f32>(n - 1)));
        mask[static_cast<size_t>(row) * n + c] = 1;
    };
    for (size_t a = 0; a < view.rivers.size(); ++a) {
        const auto& river = view.rivers[a];
        if (river.points.size() < 2) {
            continue;
        }
        const auto& mouth = river.points.back();
        if (!view.inside(mouth.x, mouth.z)) {
            continue;
        }
        u32 receiver = 0;
        bool joins = false;
        for (size_t b = 0; b < view.rivers.size() && !joins; ++b) {
            if (b == a) {
                continue;
            }
            const auto& other = view.rivers[b];
            for (size_t k = 0; k + 1 < other.points.size(); ++k) {
                const auto& q = other.points[k];
                if (std::hypot(q.x - mouth.x, q.z - mouth.z) <
                    glm::max(60.0f, 1.5f * q.halfWidth)) {
                    joins = true;
                    receiver = q.tier;
                    break;
                }
            }
        }
        if (joins && (receiver >= 1 || mouth.tier >= 1)) {
            mark(confluence, mouth.x, mouth.z);
            ++confluences;
            if (receiver >= 2 && mouth.tier >= 1) {
                mark(grandConfluence, mouth.x, mouth.z);
                ++grandConfluences;
            }
        } else if (!joins && mouth.tier >= 2 &&
                   r.sample(mouth.x, mouth.z) < view.seaLevel() + 3.0f) {
            mark(estuary, mouth.x, mouth.z);
            ++estuaries;
        }
    }
    for (const Vec3& crossing : ctx.pathCrossings) {
        mark(bridge, crossing.x, crossing.y);
    }
    const vector<f32> dConfluence = distanceTo(confluence, n, r.step);
    const vector<f32> dGrand = distanceTo(grandConfluence, n, r.step);
    const vector<f32> dEstuary = distanceTo(estuary, n, r.step);
    const vector<f32> dBridge = distanceTo(bridge, n, r.step);

    // The pads, the reasons, the pick — once on the ground as it
    // stands (mean slope under 5 degrees), once with a pad cut (under 10).
    const auto near = [](f32 d, f32 reach) {
        return glm::max(0.0f, 1.0f - d / reach);
    };
    struct Result {
        u64 buildable[kTiers] = {};
        u64 candidates[kTiers] = {};
        vector<Site> picked[kTiers];
    };
    const auto survey = [&](f32 slopeMax) {
        Result out;
        vector<Site> pool[kTiers];
        for (u32 tier = 0; tier < kTiers; ++tier) {
            const u32 size = kPadCells[tier];
            const f64 area = static_cast<f64>(size) * size;
            for (u32 row = 0; row + size <= n; row += 2) {
                for (u32 c = 0; c + size <= n; c += 2) {
                    if (wetSat.sum(row, c, row + size, c + size) > 0.0 ||
                        steepSat.sum(row, c, row + size, c + size) > 0.05 * area) {
                        continue;
                    }
                    const f32 mean = static_cast<f32>(
                        slopeSat.sum(row, c, row + size, c + size) / area);
                    if (mean > slopeMax) {
                        continue;
                    }
                    ++out.buildable[tier];
                    const size_t i =
                        static_cast<size_t>(row + size / 2) * n + c + size / 2;
                    Site s;
                    s.x = field.x(c + size / 2);
                    s.z = field.z(row + size / 2);
                    const auto offer = [&](f32 score, const char* why) {
                        if (score > s.score) {
                            s.score = score;
                            s.why = why;
                        }
                    };
                    if (tier == Hamlet) {
                        offer(0.6f * near(dCourse[i], 200.0f), "a course within 200 m");
                        offer(0.6f * near(dLake[i], 200.0f), "a lake within 200 m");
                    } else if (tier == Village) {
                        offer(1.0f * near(dConfluence[i], 300.0f), "a confluence");
                        offer(0.9f * near(dBridge[i], 250.0f), "a bridge head");
                        offer(0.7f * near(dLake[i], 150.0f), "a lake shore");
                        offer(0.5f * near(dRiviere[i], 150.0f), "a riviere bank");
                    } else {
                        offer(1.0f * near(dGrand[i], 400.0f), "a great confluence");
                        offer(1.0f * near(dEstuary[i], 600.0f), "an estuary");
                        offer(0.6f * near(dFleuve[i], 250.0f), "a fleuve bank");
                    }
                    if (s.score <= 0.0f) {
                        continue;
                    }
                    s.score += 0.2f * (1.0f - mean / slopeMax);
                    ++out.candidates[tier];
                    pool[tier].push_back(s);
                }
            }
        }
        // Towns first; a lower tier keeps clear of the higher ones.
        for (u32 t = kTiers; t-- > 0;) {
            std::stable_sort(pool[t].begin(), pool[t].end(),
                             [](const Site& a, const Site& b) {
                                 return a.score > b.score;
                             });
            for (const Site& s : pool[t]) {
                bool free = true;
                for (u32 o = t; o < kTiers && free; ++o) {
                    const f32 gap = o == t ? kSpacing[t] : kClearOfHigher[t];
                    for (const Site& other : out.picked[o]) {
                        if (std::hypot(other.x - s.x, other.z - s.z) < gap) {
                            free = false;
                            break;
                        }
                    }
                }
                if (free) {
                    out.picked[t].push_back(s);
                }
            }
        }
        return out;
    };
    const Result natural = survey(5.0f);
    const Result padded = survey(10.0f);

    // The villages the bake cut (the map's settlements sidecar): each
    // terrace's level and flatness on the published ground at 4 m, the
    // tallest bank around the footprint (the cut against the natural
    // ground just past the skirt), the water on the pad and the nearest
    // published course.
    {
        using render::terraingen::Village;
        vector<Village> villages;
        vector<render::terraingen::MapPath> villagePaths;
        game::readMapSettlements(view.mapDir, villages, villagePaths);
        // The hamlets come after the villages in the sidecar: read
        // apart, on the published ground.
        vector<Village> hamlets;
        while (!villages.empty() && villages.back().hamlet) {
            hamlets.insert(hamlets.begin(), villages.back());
            villages.pop_back();
        }
        {
            vector<f32> slopes, toCourse, toHamlet, toVillage;
            u32 wetSites = 0, twoLevels = 0;
            for (const Village& site : hamlets) {
                f64 slope = 0.0;
                u32 cells = 0, wet = 0;
                for (f32 z = site.z - site.radius; z <= site.z + site.radius; z += 4.0f) {
                    for (f32 x = site.x - site.radius; x <= site.x + site.radius; x += 4.0f) {
                        if (render::terraingen::villageTerraceAt(site, x, z) < 0) {
                            continue;
                        }
                        const f32 hx = view.height(x + 4.0f, z) - view.height(x - 4.0f, z);
                        const f32 hz = view.height(x, z + 4.0f) - view.height(x, z - 4.0f);
                        slope += std::atan(std::sqrt(hx * hx + hz * hz) / 8.0f) * 57.29578;
                        ++cells;
                        wet += view.wet(x, z);
                    }
                }
                f32 course = 1.0e9f;
                for (const auto& river : view.rivers) {
                    for (const auto& p : river.points) {
                        if (p.halfWidth >= 0.5f) {
                            course = glm::min(course,
                                              std::hypot(p.x - site.x, p.z - site.z) -
                                                  p.halfWidth);
                        }
                    }
                }
                f32 hamlet = 1.0e9f, village = 1.0e9f;
                for (const Village& o : hamlets) {
                    if (&o != &site) {
                        hamlet = glm::min(hamlet, std::hypot(o.x - site.x, o.z - site.z));
                    }
                }
                for (const Village& o : villages) {
                    village = glm::min(village, std::hypot(o.x - site.x, o.z - site.z));
                }
                slopes.push_back(static_cast<f32>(slope / glm::max(cells, 1u)));
                toCourse.push_back(course - site.radius);
                toHamlet.push_back(hamlet);
                toVillage.push_back(village);
                wetSites += wet > 0;
                twoLevels += site.levels > 1;
                LOG_INFO("    hamlet at ({:.0f}, {:.0f}): half-depth {:.0f} m, {} "
                         "level(s) at {:.0f} m, the ground {:.1f} deg, the nearest "
                         "course {:.0f} m from its edge, the nearest village "
                         "{:.1f} km{}",
                         site.x, site.z, site.radius, site.levels, site.level[0],
                         slopes.back(), course - site.radius, village * 0.001f,
                         wet ? fmt::format(" ({} wet cells)", wet) : str {});
            }
            LOG_INFO("  settlements, the hamlets: {} on the map (nearest hamlet "
                     "median {:.1f} km, nearest village median {:.1f} km); the "
                     "ground under one median {:.1f} deg, worst {:.1f}; {} on two "
                     "levels; the nearest course from the edge median {:.0f} m; "
                     "{} with water on the footprint",
                     hamlets.size(), median(toHamlet) * 0.001f,
                     median(toVillage) * 0.001f, median(slopes),
                     slopes.empty() ? 0.0f
                                    : *std::max_element(slopes.begin(), slopes.end()),
                     twoLevels, median(toCourse), wetSites);
        }
        u32 flatTerraces = 0, terraces = 0;
        vector<f32> gaps, banks;
        for (const Village& site : villages) {
            struct Level {
                f64 height { 0.0 }, slope { 0.0 };
                u32 cells { 0 }, wet { 0 };
            };
            Level level[3];
            const f32 reach = 1.2f * site.radius;
            for (f32 z = site.z - reach; z <= site.z + reach; z += 4.0f) {
                for (f32 x = site.x - reach; x <= site.x + reach; x += 4.0f) {
                    // The terrace proper: its index, away from the banks.
                    const i32 t = render::terraingen::villageTerraceAt(site, x, z);
                    if (t < 0 ||
                        render::terraingen::villageTerraceAt(site, x + 8.0f, z) != t ||
                        render::terraingen::villageTerraceAt(site, x - 8.0f, z) != t ||
                        render::terraingen::villageTerraceAt(site, x, z + 8.0f) != t ||
                        render::terraingen::villageTerraceAt(site, x, z - 8.0f) != t) {
                        continue;
                    }
                    const f32 hx = view.height(x + 4.0f, z) - view.height(x - 4.0f, z);
                    const f32 hz = view.height(x, z + 4.0f) - view.height(x, z - 4.0f);
                    Level& l = level[t];
                    l.height += view.height(x, z);
                    l.slope += std::atan(std::sqrt(hx * hx + hz * hz) / 8.0f) * 57.29578;
                    ++l.cells;
                    l.wet += view.wet(x, z);
                }
            }
            // The tallest step between the footprint's edge and the
            // ground 40 m past it, around the village.
            f32 bank = 0.0f;
            for (u32 k = 0; k < 32; ++k) {
                const f32 a = static_cast<f32>(k) * 0.19634954f;
                const f32 ux = std::cos(site.theta + a), uz = std::sin(site.theta + a);
                // Elliptic edge along this bearing.
                const f32 ca = std::cos(a), sa = std::sin(a);
                const f32 edge = site.radius /
                                 std::sqrt(ca * ca + sa * sa / (1.2f * 1.2f));
                bank = glm::max(
                    bank, std::abs(view.height(site.x + ux * edge * 0.97f,
                                               site.z + uz * edge * 0.97f) -
                                   view.height(site.x + ux * (edge * 1.3f + 8.0f),
                                               site.z + uz * (edge * 1.3f + 8.0f))));
            }
            banks.push_back(bank);
            f32 course = 1.0e9f;
            for (const auto& river : view.rivers) {
                for (const auto& p : river.points) {
                    if (p.halfWidth >= 0.5f) {
                        course = glm::min(course,
                                          std::hypot(p.x - site.x, p.z - site.z) -
                                              p.halfWidth);
                    }
                }
            }
            gaps.push_back(course - site.radius);
            str line;
            for (u32 t = 0; t < site.levels; ++t) {
                const Level& l = level[t];
                const f64 cellsN = glm::max(l.cells, 1u);
                const f64 slope = l.slope / cellsN;
                ++terraces;
                flatTerraces += slope < 3.0;
                line += fmt::format("{}{:.0f} m at {:.1f} deg{}", t ? " | " : "",
                                    l.height / cellsN, slope,
                                    l.wet ? fmt::format(" ({} wet)", l.wet) : str {});
            }
            LOG_INFO("    village at ({:.0f}, {:.0f}): {} of {} levels, half-depth "
                     "{:.0f} m, the tallest bank around it {:.0f} m, the nearest "
                     "course {:.0f} m from its edge — {}",
                     site.x, site.z, site.mound ? "a mound" : "a stair",
                     site.levels, site.radius, bank, course - site.radius, line);
        }
        // One close-up per village (village_<i>.png): 2 m per pixel,
        // shaded, with a contour every 2 m.
        for (size_t i = 0; i < villages.size(); ++i) {
            constexpr u32 kN = 256;
            constexpr f32 kPx = 2.0f;
            const Village& site = villages[i];
            vector<u8> pixels(static_cast<size_t>(kN) * kN * 3);
            for (u32 row = 0; row < kN; ++row) {
                for (u32 col = 0; col < kN; ++col) {
                    const f32 x = site.x + (static_cast<f32>(col) - 0.5f * kN) * kPx;
                    const f32 z = site.z + (static_cast<f32>(row) - 0.5f * kN) * kPx;
                    const f32 h = view.height(x, z);
                    const f32 hx = view.height(x + kPx, z) - view.height(x - kPx, z);
                    const f32 hz = view.height(x, z + kPx) - view.height(x, z - kPx);
                    const f32 nx = -hx / (2.0f * kPx), nz = -hz / (2.0f * kPx);
                    const f32 shade =
                        0.35f + 0.65f * glm::clamp((nx * -0.55f + nz * -0.55f + 0.63f) /
                                                       std::sqrt(nx * nx + nz * nz + 1.0f),
                                                   0.0f, 1.0f);
                    const bool contour =
                        std::floor(h / 2.0f) !=
                        std::floor(view.height(x + kPx, z + kPx) / 2.0f);
                    glm::vec3 tint = view.wet(x, z) ? glm::vec3 { 0.25f, 0.5f, 0.9f }
                                                    : glm::vec3 { 0.75f, 0.78f, 0.65f };
                    if (contour) {
                        tint *= 0.6f;
                    }
                    u8* p = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
                    p[0] = static_cast<u8>(255.0f * tint.x * shade);
                    p[1] = static_cast<u8>(255.0f * tint.y * shade);
                    p[2] = static_cast<u8>(255.0f * tint.z * shade);
                }
            }
            const auto png = view.mapDir / fmt::format("village_{}.png", i);
            stbi_write_png(png.string().c_str(), static_cast<int>(kN),
                           static_cast<int>(kN), 3, pixels.data(),
                           static_cast<int>(kN) * 3);
        }
        vector<f32> spacing;
        for (const Village& a : villages) {
            f32 nearest = 1.0e9f;
            for (const Village& o : villages) {
                if (&o != &a) {
                    nearest = glm::min(nearest, std::hypot(o.x - a.x, o.z - a.z));
                }
            }
            if (nearest < 1.0e8f) {
                spacing.push_back(nearest);
            }
        }
        LOG_INFO("  settlements, the villages the bake cut: {} on the map "
                 "(nearest neighbour median {:.1f} km); terraces under 3 deg "
                 "{} / {}; the tallest bank around a village median {:.0f} m, "
                 "worst {:.0f} m; the nearest course from the edge median "
                 "{:.0f} m",
                 villages.size(), median(spacing) * 0.001f, flatTerraces,
                 terraces, median(banks),
                 banks.empty() ? 0.0f : *std::max_element(banks.begin(), banks.end()),
                 median(gaps));
        ctxVillages = villages;
        ctxHamlets = hamlets;
        ctxPaths = villagePaths;
        // The walls across the paths, on the PUBLISHED ground: a stretch
        // a walker cannot climb (over 100 % read every 4 m along the
        // line, dry points only), one per 40 m of path, placed.
        {
            // By cause: the path's own level is that steep there (the
            // profile gave up its grade), or the ground left the level
            // (cut again after the bench: over 1.5 m off).
            u32 walls[2] = {};
            u32 ownLevel[2] = {}, offLevel[2] = {};
            str spots[2];
            // A stretch several paths walk (the same points) is read once.
            std::set<std::array<f32, 4>> walked;
            f32 sharedKm = 0.0f;
            for (const auto& path : villagePaths) {
                const u32 kind = path.tier == render::terraingen::PathTier::Sentier ? 1u : 0u;
                f32 since = 1.0e9f;
                for (size_t p = 1; p < path.points.size(); ++p) {
                    const Vec3& from = path.points[p - 1];
                    const Vec3& to = path.points[p];
                    const f32 run = std::hypot(to.x - from.x, to.z - from.z);
                    since += run;
                    const bool forward = std::tie(from.x, from.z) < std::tie(to.x, to.z);
                    const Vec3& lo = forward ? from : to;
                    const Vec3& hi = forward ? to : from;
                    if (!walked.insert({ lo.x, lo.z, hi.x, hi.z }).second) {
                        sharedKm += run * 0.001f;
                        continue;
                    }
                    if (!benched(path.footing[p]) || !benched(path.footing[p - 1]) || run < 0.5f) {
                        continue;
                    }
                    const u32 steps =
                        glm::max(1u, static_cast<u32>(std::lround(run / 4.0f)));
                    f32 steepest = 0.0f;
                    f32 before = view.height(from.x, from.z);
                    for (u32 s = 1; s <= steps; ++s) {
                        const f32 t = static_cast<f32>(s) / static_cast<f32>(steps);
                        const f32 here = view.height(glm::mix(from.x, to.x, t),
                                                     glm::mix(from.z, to.z, t));
                        steepest = glm::max(
                            steepest, std::abs(here - before) /
                                          (run / static_cast<f32>(steps)));
                        before = here;
                    }
                    if (steepest > 1.0f && since > 40.0f) {
                        since = 0.0f;
                        ++walls[kind];
                        const f32 off =
                            glm::max(std::abs(view.height(to.x, to.z) - to.y),
                                     std::abs(view.height(from.x, from.z) - from.y));
                        const bool own = std::abs(to.y - from.y) / run > 0.6f;
                        ownLevel[kind] += own && off <= 1.5f;
                        offLevel[kind] += off > 1.5f;
                        // The nearest other leg: a point of any path
                        // that is not this stretch of this one.
                        f32 legAway = 1.0e9f, legLevel = 0.0f;
                        for (const auto& other : villagePaths) {
                            for (size_t q = 0; q < other.points.size(); ++q) {
                                if (&other == &path &&
                                    q + 6 >= p && q <= p + 6) {
                                    continue;
                                }
                                const f32 away = std::hypot(other.points[q].x - to.x,
                                                            other.points[q].z - to.z);
                                if (away < 0.01f &&
                                    std::abs(other.points[q].y - to.y) < 0.01f) {
                                    continue; // the same point, walked by both
                                }
                                if (away < legAway) {
                                    legAway = away;
                                    legLevel = other.points[q].y - to.y;
                                }
                            }
                        }
                        spots[kind] += fmt::format(
                            "{}({:.0f}, {:.0f}) {:.0f} % [level {:+.1f} m, ground off "
                            "{:.1f} m{}]",
                            spots[kind].empty() ? "" : ", ", to.x, to.z,
                            100.0f * steepest, to.y - from.y, off,
                            legAway < 20.0f
                                ? fmt::format(", a leg {:.0f} m away {:+.1f} m", legAway,
                                              legLevel)
                                : str {});
                    }
                }
            }
            LOG_INFO("  settlements, the walls across the paths (over 100 % on "
                     "the published ground): {} on chemins ({} in the path's own "
                     "level, {} where the ground left the level){}{}; {} on "
                     "sentiers ({}, {}){}{}; {:.1f} km walked by more than one "
                     "path, read once",
                     walls[0], ownLevel[0], offLevel[0],
                     spots[0].empty() ? "" : ": ", spots[0], walls[1], ownLevel[1],
                     offLevel[1], spots[1].empty() ? "" : ": ", spots[1], sharedKm);
        }
        // The grass along the paths: the bench is flat on any slope, and
        // the ground's rule reads a flat as a meadow. A point every 8 m
        // of dry path: the grass weight on the bench's two sides against
        // the ground 12 m off each side.
        {
            render::TerrainParams tp = view.tp;
            tp.biomes = ctx.biomes;
            tp.snowLine = ctx.snowLine;
            tp.paths = render::PathField::build(
                render::terraingen::pathRunsOf(villagePaths));
            // `ruled`: with the slope the rule reads on a bench.
            const auto grassAt = [&](f32 x, f32 z, bool ruled) {
                Vec3 n = render::terrain::normal(tp, x, z);
                if (ruled) {
                    n.y = glm::min(
                        n.y, 1.0f - render::terrain::pathBenchSlope(tp, x, z));
                }
                return render::terrain::materialWeightsAt(tp, x, z,
                                                          view.height(x, z), n)
                    .grass;
            };
            constexpr f32 kGrows = 0.72f; // GrassScatterTuning::materialCutoff
            constexpr f32 kBare = 0.35f;  // no blade under it
            u32 read = 0, bareCountry = 0, grownSides = 0, ruledSides = 0;
            str spots;
            u32 placed = 0;
            for (const auto& path : villagePaths) {
                const f32 half =
                    render::terraingen::benchOf(path.tier, ctx.params.finalize).halfWidth;
                f32 since = 8.0f;
                for (size_t p = 1; p + 1 < path.points.size(); ++p) {
                    const Vec3& at = path.points[p];
                    since += std::hypot(at.x - path.points[p - 1].x,
                                        at.z - path.points[p - 1].z);
                    if (since < 8.0f || !benched(path.footing[p])) {
                        continue;
                    }
                    since = 0.0f;
                    Vec2 along { path.points[p + 1].x - path.points[p - 1].x,
                                 path.points[p + 1].z - path.points[p - 1].z };
                    const f32 len = glm::length(along);
                    if (len < 0.1f) {
                        continue;
                    }
                    const Vec2 across { -along.y / len, along.x / len };
                    const auto off = [&](f32 d, bool ruled = false) {
                        return grassAt(at.x + across.x * d, at.z + across.y * d,
                                       ruled);
                    };
                    ++read;
                    const f32 country = glm::max(off(half + 12.0f), off(-half - 12.0f));
                    if (country >= kBare) {
                        continue;
                    }
                    ++bareCountry;
                    const f32 sides = glm::max(off(half * 0.8f), off(-half * 0.8f));
                    ruledSides += glm::max(off(half * 0.8f, true),
                                           off(-half * 0.8f, true)) >= kGrows;
                    if (sides >= kGrows) {
                        ++grownSides;
                        if (placed++ < 6) {
                            spots += fmt::format("{}({:.0f}, {:.0f}) sides {:.2f}, "
                                                 "country {:.2f}",
                                                 spots.empty() ? "" : "; ", at.x, at.z,
                                                 sides, country);
                        }
                    }
                }
            }
            LOG_INFO("  settlements, the grass along the paths: {} points read, {} "
                     "in a country that grows no blade (grass weight under {:.2f} "
                     "12 m off both sides), {} of them with a bench that grows "
                     "them (over {:.2f}) by its own slope, {} by the slope the "
                     "rule reads on a bench{}{}",
                     read, bareCountry, kBare, grownSides, kGrows, ruledSides,
                     spots.empty() ? "" : ": ", spots);
        }
        // --at: the profile of every path passing within 150 m — the
        // published ground under each point against the path's own
        // level, the grade walked from the point before.
        if (ctx.zoomAt) {
            for (size_t i = 0; i < villagePaths.size(); ++i) {
                const auto& path = villagePaths[i];
                bool near = false;
                for (const Vec3& p : path.points) {
                    near = near || std::hypot(p.x - ctx.zoomAt->x,
                                              p.z - ctx.zoomAt->y) < 150.0f;
                }
                if (!near) {
                    continue;
                }
                LOG_INFO("  profile of path {} ({}, {} points) near ({:.0f}, "
                         "{:.0f}):",
                         i, nameOf(path.tier), path.points.size(), ctx.zoomAt->x,
                         ctx.zoomAt->y);
                for (size_t p = 1; p < path.points.size(); ++p) {
                    const Vec3& to = path.points[p];
                    const Vec3& from = path.points[p - 1];
                    if (std::hypot(to.x - ctx.zoomAt->x, to.z - ctx.zoomAt->y) >
                        250.0f) {
                        continue;
                    }
                    const f32 run =
                        glm::max(std::hypot(to.x - from.x, to.z - from.z), 0.1f);
                    const f32 ground = view.height(to.x, to.z);
                    const f32 nx = -(to.z - from.z) / run, nz = (to.x - from.x) / run;
                    LOG_INFO("    #{} ({:.0f}, {:.0f}) run {:.1f} ground {:.1f} level "
                             "{:.1f} grade {:+.0f} % sides {:+.1f} {:+.1f}{}",
                             p, to.x, to.z, run, ground, to.y,
                             100.0f * (ground - view.height(from.x, from.z)) / run,
                             view.height(to.x + nx * 3.0f, to.z + nz * 3.0f) - ground,
                             view.height(to.x - nx * 3.0f, to.z - nz * 3.0f) - ground,
                             !benched(path.footing[p]) ? " wet" : "");
                }
            }
        }
        // The paths between the villages (routeVillagePaths, carvePaths)
        // on the PUBLISHED ground: the grade walked over 16 m of path,
        // the bench across the line (the ground 2 m to each side
        // against the axis), and the course crossings by tier.
        vector<f32> lengths, detours, over15, over20, across, drift;
        f32 totalKm = 0.0f;
        u32 crossed[3] = {};
        vector<str> bridgeSites;
        str leaving;
        u32 left = 0;
        for (const auto& path : villagePaths) {
            if (path.tier == render::terraingen::PathTier::Sentier || path.points.size() < 4 ||
                path.from >= villages.size() || path.to >= villages.size()) {
                continue;
            }
            const Village& a = villages[path.from];
            const Village& b = villages[path.to];
            f32 steep15 = 0.0f, steep20 = 0.0f, dry = 0.0f;
            for (size_t p = 2; p < path.points.size(); ++p) {
                if (!benched(path.footing[p]) || !benched(path.footing[p - 2])) {
                    continue;
                }
                const Vec3& from = path.points[p - 2];
                const Vec3& to = path.points[p];
                const f32 run = glm::max(std::hypot(to.x - from.x, to.z - from.z), 0.1f);
                const f32 grade =
                    std::abs(view.height(to.x, to.z) - view.height(from.x, from.z)) / run;
                dry += 1.0f;
                steep15 += grade > 0.165f;
                steep20 += grade > 0.20f;
                const Vec3& mid = path.points[p - 1];
                const f32 nx = -(to.z - from.z) / run, nz = (to.x - from.x) / run;
                const f32 axis = view.height(mid.x, mid.z);
                across.push_back(glm::max(
                    std::abs(view.height(mid.x + nx * 2.0f, mid.z + nz * 2.0f) - axis),
                    std::abs(view.height(mid.x - nx * 2.0f, mid.z - nz * 2.0f) - axis)));
                drift.push_back(std::abs(axis - mid.y));
            }
            lengths.push_back(path.length);
            // A path that leaves the map ends on its line: its crow line
            // runs to its last point.
            const Vec3& last = path.points.back();
            const bool leaves = path.end == render::terraingen::PathEnd::MapLine;
            if (leaves) {
                leaving += fmt::format("{}({:.0f}, {:.0f}) {:.1f} km",
                                       leaving.empty() ? "" : ", ", last.x,
                                       last.z, path.length * 0.001f);
                ++left;
            }
            detours.push_back(
                path.length /
                glm::max(leaves ? std::hypot(last.x - a.x, last.z - a.z)
                                : std::hypot(b.x - a.x, b.z - a.z),
                         1.0f));
            over15.push_back(100.0f * steep15 / glm::max(dry, 1.0f));
            over20.push_back(100.0f * steep20 / glm::max(dry, 1.0f));
            totalKm += path.length * 0.001f;
            for (const auto& crossing : path.crossings) {
                ++crossed[crossingSlot(crossing.kind)];
                if (crossing.kind == render::terraingen::CrossingKind::Bridge) {
                    bridgeSites.push_back(fmt::format("({:.0f}, {:.0f})",
                                                      crossing.at.x, crossing.at.z));
                }
            }
        }
        LOG_INFO("  settlements, the paths between the villages: {} paths, "
                 "{:.1f} km, median {:.1f} km, path / crow line median x{:.2f} "
                 "(p90 x{:.2f}); on the published ground — share of a path over "
                 "the grade (16.5 %) median {:.0f} %, worst path {:.0f} %; over "
                 "20 % median {:.0f} %; the bench across the line median {:.1f} "
                 "m, p90 {:.1f} m; the ground off the path's level median {:.1f} m",
                 lengths.size(), totalKm, median(lengths) * 0.001f,
                 median(detours), percentile(detours, 90), median(over15),
                 over15.empty() ? 0.0f : *std::max_element(over15.begin(), over15.end()),
                 median(over20), median(across), percentile(across, 90),
                 median(drift));
        LOG_INFO("  settlements, the paths that leave the map: {} of them{}{}",
                 left, leaving.empty() ? "" : " — ", leaving);
        str sites;
        for (const str& site : bridgeSites) {
            sites += (sites.empty() ? "" : ", ") + site;
        }
        LOG_INFO("  settlements, the paths' crossings: {} brooks, {} rivieres "
                 "(a ford cut at each), {} fleuves (bridge sites{}{})",
                 crossed[0], crossed[1], crossed[2], sites.empty() ? "" : ": ",
                 sites);
        // The fords the paths and the sentiers walk (a crossing of tier
        // 1), on the PUBLISHED ground: the water's depth across the
        // course at the ford — the deepest texel of the section through
        // the course's nearest point, over its half-width. A fleuve's
        // ford is named: it is the one a walker has to trust.
        {
            vector<f32> riviereDepth;
            str fleuves;
            u32 fleuveCount = 0;
            for (const auto& path : villagePaths) {
                for (const auto& crossing : path.crossings) {
                    if (!render::terraingen::isFord(crossing.kind)) {
                        continue;
                    }
                    const render::terraingen::River* course = nullptr;
                    size_t at = 0;
                    f32 nearest = 80.0f;
                    for (const auto& river : view.rivers) {
                        for (size_t k = 1; k + 1 < river.points.size(); ++k) {
                            const auto& pt = river.points[k];
                            const f32 d = std::hypot(pt.x - crossing.at.x,
                                                     pt.z - crossing.at.z);
                            if (pt.tier >= 1 && d < nearest) {
                                nearest = d;
                                course = &river;
                                at = k;
                            }
                        }
                    }
                    if (course == nullptr) {
                        continue;
                    }
                    const auto& pt = course->points[at];
                    const auto& up = course->points[at - 1];
                    const auto& down = course->points[at + 1];
                    const f32 len =
                        glm::max(std::hypot(down.x - up.x, down.z - up.z), 0.1f);
                    const f32 nx = -(down.z - up.z) / len, nz = (down.x - up.x) / len;
                    f32 deepest = 0.0f, sum = 0.0f, count = 0.0f;
                    for (f32 across = -pt.halfWidth; across <= pt.halfWidth;
                         across += 2.0f) {
                        const f32 depth =
                            pt.surface -
                            view.height(pt.x + nx * across, pt.z + nz * across);
                        deepest = glm::max(deepest, depth);
                        sum += glm::max(depth, 0.0f);
                        count += 1.0f;
                    }
                    if (pt.tier >= 2) {
                        ++fleuveCount;
                        fleuves += fmt::format(
                            "{}({:.0f}, {:.0f}) {} {:.0f} m wide, deepest {:.1f} m, "
                            "mean {:.1f} m",
                            fleuves.empty() ? "" : "; ", pt.x, pt.z,
                            nameOf(path.tier),
                            2.0f * pt.halfWidth, deepest,
                            sum / glm::max(count, 1.0f));
                    } else {
                        riviereDepth.push_back(deepest);
                    }
                }
            }
            LOG_INFO("  settlements, the fords walked: {} on rivieres (deepest "
                     "water across the course median {:.1f} m, worst {:.1f} m), {} "
                     "on fleuves{}{}",
                     riviereDepth.size(), median(riviereDepth),
                     riviereDepth.empty() ? 0.0f
                                          : *std::max_element(riviereDepth.begin(),
                                                              riviereDepth.end()),
                     fleuveCount, fleuves.empty() ? "" : ": ", fleuves);
        }
        // The hamlets' sentiers (routeHamletPaths), read the same way:
        // what each one joins, and its narrower bench (1 m to each side).
        {
            vector<f32> sLengths, sDetours, sOver, sAcross, sDrift;
            f32 sKm = 0.0f;
            u32 toVillage = 0, toHamlet = 0, toPath = 0, sCrossed[3] = {};
            const size_t sites = villages.size() + hamlets.size();
            for (const auto& path : villagePaths) {
                if (path.tier != render::terraingen::PathTier::Sentier || path.points.size() < 4) {
                    continue;
                }
                f32 steep = 0.0f, dry = 0.0f;
                for (size_t p = 2; p < path.points.size(); ++p) {
                    if (!benched(path.footing[p]) || !benched(path.footing[p - 2])) {
                        continue;
                    }
                    const Vec3& from = path.points[p - 2];
                    const Vec3& to = path.points[p];
                    const f32 run =
                        glm::max(std::hypot(to.x - from.x, to.z - from.z), 0.1f);
                    dry += 1.0f;
                    steep += std::abs(view.height(to.x, to.z) -
                                      view.height(from.x, from.z)) /
                                 run >
                             0.22f;
                    const Vec3& mid = path.points[p - 1];
                    const f32 nx = -(to.z - from.z) / run, nz = (to.x - from.x) / run;
                    const f32 axis = view.height(mid.x, mid.z);
                    sAcross.push_back(glm::max(
                        std::abs(view.height(mid.x + nx, mid.z + nz) - axis),
                        std::abs(view.height(mid.x - nx, mid.z - nz) - axis)));
                    sDrift.push_back(std::abs(axis - mid.y));
                }
                const Vec3& first = path.points.front();
                const Vec3& last = path.points.back();
                sLengths.push_back(path.length);
                sDetours.push_back(
                    path.length /
                    glm::max(std::hypot(last.x - first.x, last.z - first.z), 1.0f));
                sOver.push_back(100.0f * steep / glm::max(dry, 1.0f));
                sKm += path.length * 0.001f;
                if (path.end == render::terraingen::PathEnd::Path || path.to >= sites) {
                    ++toPath;
                } else if (path.to < villages.size()) {
                    ++toVillage;
                } else {
                    ++toHamlet;
                }
                for (const auto& crossing : path.crossings) {
                    ++sCrossed[crossingSlot(crossing.kind)];
                }
            }
            LOG_INFO("  settlements, the hamlets' sentiers: {} for {} hamlets, "
                     "{:.1f} km, median {:.0f} m, longest {:.0f} m, sentier / crow "
                     "line median x{:.2f}; {} join a path, {} a village's heart, "
                     "{} a hamlet's; on the published ground — share over the "
                     "grade (22 %) median {:.0f} %, worst {:.0f} %; the bench "
                     "across the line median {:.1f} m, p90 {:.1f} m; the ground "
                     "off the sentier's level median {:.1f} m; crossings: {} "
                     "brooks, {} rivieres, {} fleuves or lakes",
                     sLengths.size(), hamlets.size(), sKm, median(sLengths),
                     sLengths.empty()
                         ? 0.0f
                         : *std::max_element(sLengths.begin(), sLengths.end()),
                     median(sDetours), toPath, toVillage, toHamlet, median(sOver),
                     sOver.empty() ? 0.0f
                                   : *std::max_element(sOver.begin(), sOver.end()),
                     median(sAcross), percentile(sAcross, 90), median(sDrift),
                     sCrossed[0], sCrossed[1], sCrossed[2]);
        }
    }

    // The villages' buildings (world::planVillageBuildings, the plan the
    // game shows): how many stand in each village and of which kinds,
    // what they cost, and how far the published ground under each one
    // lies from the terrace level it was set on.
    if (ctx.forms != nullptr && !ctxVillages.empty()) {
        vector<render::terraingen::Village> sites = ctxVillages;
        sites.insert(sites.end(), ctxHamlets.begin(), ctxHamlets.end());
        const world::VillageBuildingPlan plan = world::planVillageBuildings(
            *ctx.forms, sites, ctxPaths, ctx.params.finalize.pathHalfWidth);
        u32 lived = 0, total = 0, totalTriangles = 0, offGround = 0;
        u32 hamletLived = 0, hamletTotal = 0, hamletFewest = ~0u, hamletMost = 0;
        f32 worstGap = 0.0f;
        for (size_t i = 0; i < sites.size(); ++i) {
            const bool hamlet = sites[i].hamlet;
            u32 count = 0, triangles = 0, ruins = 0;
            f32 gap = 0.0f;
            std::map<str, u32> census;
            for (const auto& lot : plan.plan.lots) {
                if (lot.village != i) {
                    continue;
                }
                ++count;
                ruins += lot.ruin > 0.3f ? 1 : 0;
                ++census[plan.typeNames[lot.kind]];
                const building::BuildingBake bake = building::bakeBuilding(
                    world::lotBuildingParams(plan, lot));
                triangles += static_cast<u32>((bake.walls.indices.size() +
                                               bake.roof.indices.size() +
                                               bake.timber.indices.size()) /
                                              3);
                // The lot's four corners and its middle on the ground.
                const f32 c = std::cos(lot.yaw), sn = std::sin(lot.yaw);
                for (const f32 lx : { lot.box.minX, 0.0f, lot.box.maxX }) {
                    for (const f32 lz : { -lot.box.front, 0.0f, lot.box.back }) {
                        const f32 x = lot.position.x + lx * c + lz * sn;
                        const f32 z = lot.position.z - lx * sn + lz * c;
                        const f32 d =
                            std::abs(view.height(x, z) - lot.position.y);
                        gap = glm::max(gap, d);
                        offGround += d > 1.0f ? 1 : 0;
                    }
                }
            }
            str kinds;
            for (const auto& [name, number] : census) {
                kinds += (kinds.empty() ? "" : ", ") + name + " x" +
                         std::to_string(number);
            }
            if (hamlet) {
                hamletLived += plan.states[i].inhabited ? 1 : 0;
                hamletTotal += count;
                hamletFewest = glm::min(hamletFewest, count);
                hamletMost = glm::max(hamletMost, count);
            } else {
                lived += plan.states[i].inhabited ? 1 : 0;
            }
            total += count;
            totalTriangles += triangles;
            worstGap = glm::max(worstGap, gap);
            LOG_INFO("  buildings, {} {} at ({:.0f}, {:.0f}): {} ({} in "
                     "ruin), {} triangles, {} (decay {:.2f}), ground within "
                     "{:.2f} m of the lots — {}",
                     hamlet ? "hamlet" : "village", i, sites[i].x, sites[i].z,
                     count, ruins, triangles,
                     plan.states[i].inhabited ? "lived in" : "abandoned",
                     plan.states[i].decay, gap, kinds);
        }
        LOG_INFO("  buildings: {} in {} villages ({} lived in) and {} hamlets "
                 "({} lived in; {} buildings, {} to {} each), {} triangles "
                 "in all, {} streets; the ground under a lot at most {:.2f} m "
                 "from its level, {} lot points over 1 m off",
                 total, ctxVillages.size(), lived, ctxHamlets.size(),
                 hamletLived, hamletTotal,
                 ctxHamlets.empty() ? 0u : hamletFewest, hamletMost,
                 totalTriangles, plan.plan.streets.size(), worstGap, offGround);
    }

    const f64 landKm2 = static_cast<f64>(land) * r.step * r.step * 1.0e-6;
    LOG_INFO("  settlements: {:.0f} km2 of dry land; {} confluences ({} great), "
             "{} estuaries, {} route crossings of a riviere or a fleuve",
             landKm2, confluences, grandConfluences, estuaries,
             ctx.pathCrossings.size());
    const auto print = [&](const char* what, const Result& res) {
        for (u32 t = 0; t < kTiers; ++t) {
            const u32 size = kPadCells[t];
            const f64 positions =
                static_cast<f64>((n - size) / 2 + 1) * ((n - size) / 2 + 1);
            // Nearest neighbour of the same tier, and the land left far
            // from any site of the tier or above.
            vector<f32> gaps;
            for (const Site& s : res.picked[t]) {
                f32 nearest = 1.0e9f;
                for (const Site& o : res.picked[t]) {
                    if (&o != &s) {
                        nearest = glm::min(nearest,
                                           std::hypot(o.x - s.x, o.z - s.z));
                    }
                }
                if (nearest < 1.0e8f) {
                    gaps.push_back(nearest);
                }
            }
            u32 landPoints = 0, farPoints = 0;
            for (u32 row = 0; row < n; row += 8) {
                for (u32 c = 0; c < n; c += 8) {
                    if (field.water[static_cast<size_t>(row) * n + c] !=
                        paths::Dry) {
                        continue;
                    }
                    ++landPoints;
                    f32 nearest = 1.0e9f;
                    for (u32 o = t; o < kTiers; ++o) {
                        for (const Site& s : res.picked[o]) {
                            nearest = glm::min(
                                nearest, std::hypot(s.x - field.x(c),
                                                    s.z - field.z(row)));
                        }
                    }
                    farPoints += nearest > 1.5f * kSpacing[t];
                }
            }
            std::map<str, u32> whys;
            for (const Site& s : res.picked[t]) {
                ++whys[s.why];
            }
            str reasons;
            for (const auto& [why, count] : whys) {
                reasons += fmt::format("{}{} {}", reasons.empty() ? "" : ", ",
                                       count, why);
            }
            LOG_INFO("  settlements, {}: {} pad ({} m) — buildable {:.1f} % of "
                     "the positions, with a reason {:.1f} %; picked {} at {:.1f} "
                     "km apart or more (the land would hold ~{:.0f}), nearest "
                     "neighbour median {:.1f} km, land beyond {:.1f} km of one "
                     "{:.0f} %; {}",
                     what, kTierName[t], size * 16,
                     100.0 * res.buildable[t] / positions,
                     100.0 * res.candidates[t] / positions, res.picked[t].size(),
                     kSpacing[t] * 0.001f,
                     landKm2 / (kSpacing[t] * kSpacing[t] * 1.0e-6 * 0.866),
                     median(gaps) * 0.001f, 1.5f * kSpacing[t] * 0.001f,
                     100.0 * farPoints / glm::max(landPoints, 1u),
                     reasons.empty() ? "none" : reasons);
        }
        for (u32 t = Village; t < kTiers; ++t) {
            for (const Site& s : res.picked[t]) {
                LOG_INFO("    {} at ({:.0f}, {:.0f}): {} (score {:.2f})",
                         kTierName[t], s.x, s.z, s.why, s.score);
            }
        }
    };
    print("the ground as it stands (pad under 5 deg)", natural);
    print("with a pad cut (ground under 10 deg)", padded);

    // settlements.png: the ground by slope (under 5 deg green, under 10
    // pale, under 30 grey, steeper dark), the water, the routes, the
    // natural pick (town red, village orange, hamlet white) and the
    // pick with a pad cut (hollow rings).
    constexpr u32 kN = 1024;
    const f32 px = view.mapSize / static_cast<f32>(kN);
    vector<u8> pixels(static_cast<size_t>(kN) * kN * 3);
    for (u32 row = 0; row < kN; ++row) {
        for (u32 col = 0; col < kN; ++col) {
            const f32 x = view.minX + (static_cast<f32>(col) + 0.5f) * px;
            const f32 z = view.minZ + (static_cast<f32>(row) + 0.5f) * px;
            const u32 c = glm::min(
                n - 1, static_cast<u32>((x - r.minX) / r.step + 0.5f));
            const u32 rr = glm::min(
                n - 1, static_cast<u32>((z - r.minZ) / r.step + 0.5f));
            const size_t i = static_cast<size_t>(rr) * n + c;
            glm::vec3 tint { 0.35f, 0.33f, 0.3f };
            if (field.water[i] == paths::Still) {
                tint = { 0.12f, 0.25f, 0.6f };
            } else if (field.water[i] != paths::Dry) {
                tint = { 0.3f, 0.55f, 0.9f };
            } else if (slopeDeg[i] < 5.0f) {
                tint = { 0.6f, 0.78f, 0.5f };
            } else if (slopeDeg[i] < 10.0f) {
                tint = { 0.62f, 0.66f, 0.5f };
            } else if (slopeDeg[i] < 30.0f) {
                tint = { 0.5f, 0.48f, 0.42f };
            }
            u8* p = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
            p[0] = static_cast<u8>(255.0f * tint.x);
            p[1] = static_cast<u8>(255.0f * tint.y);
            p[2] = static_cast<u8>(255.0f * tint.z);
        }
    }
    const auto disc = [&](f32 x, f32 z, i32 radius, bool hollow, u8 red,
                          u8 green, u8 blue) {
        const i32 cc = static_cast<i32>((x - view.minX) / px);
        const i32 cr = static_cast<i32>((z - view.minZ) / px);
        for (i32 dr = -radius; dr <= radius; ++dr) {
            for (i32 dc = -radius; dc <= radius; ++dc) {
                const i32 d2 = dr * dr + dc * dc;
                const i32 row = cr + dr, col = cc + dc;
                if (d2 > radius * radius || row < 0 || col < 0 ||
                    row >= static_cast<i32>(kN) || col >= static_cast<i32>(kN) ||
                    (hollow && d2 < (radius - 1) * (radius - 1))) {
                    continue;
                }
                u8* p = &pixels[(static_cast<size_t>(row) * kN + col) * 3];
                const bool rim = !hollow && d2 > (radius - 1) * (radius - 1);
                p[0] = rim ? 0 : red;
                p[1] = rim ? 0 : green;
                p[2] = rim ? 0 : blue;
            }
        }
    };
    for (const RoutedPath& path : ctx.paths) {
        for (const Vec2 p : path.points) {
            disc(p.x, p.y, 1, false, 255, 150, 0);
        }
    }
    for (const auto& path : ctxPaths) {
        for (size_t k = 1; k < path.points.size(); ++k) {
            const Vec3 p = path.points[k - 1];
            const Vec3 q = path.points[k];
            for (u32 t = 0; t <= 4; ++t) {
                const Vec3 at = glm::mix(p, q, static_cast<f32>(t) * 0.25f);
                disc(at.x, at.z, 1, false, 250, 250, 250);
            }
        }
    }
    for (const auto& v : ctxVillages) {
        disc(v.x, v.z, 9, false, 60, 220, 255);
    }
    static const i32 kRadius[kTiers] = { 3, 6, 10 };
    static const u8 kColour[kTiers][3] = { { 255, 255, 255 },
                                           { 255, 160, 30 },
                                           { 230, 40, 40 } };
    for (u32 t = 0; t < kTiers; ++t) {
        for (const Site& s : padded.picked[t]) {
            disc(s.x, s.z, kRadius[t] + 2, true, kColour[t][0], kColour[t][1],
                 kColour[t][2]);
        }
        for (const Site& s : natural.picked[t]) {
            disc(s.x, s.z, kRadius[t], false, kColour[t][0], kColour[t][1],
                 kColour[t][2]);
        }
    }
    const auto png = view.mapDir / "settlements.png";
    stbi_write_png(png.string().c_str(), static_cast<int>(kN),
                   static_cast<int>(kN), 3, pixels.data(),
                   static_cast<int>(kN) * 3);
    LOG_INFO("landscape-report: settlements -> {}", png.string());
}

// Pinnacles: a texel standing above ALL eight of its 8 m neighbours by
// kPinnacleDrop or more — a thin spike, not a crest (a crest drops on
// two sides only, a knob is wider than a texel). Counted map-wide on
// the published ground and against the courses: a spike within reach
// of a course and above its water stands on a gorge rim.
void reportPinnacles(const ReportContext& ctx) {
    using render::terraingen::RiverPoint;
    const game::MapView& view = *ctx.view;
    constexpr f32 kStep = 8.0f;
    constexpr f32 kPinnacleDrop = 5.0f;
    constexpr f32 kCourseReach = 60.0f;
    constexpr f32 kBucket = 64.0f;
    const vis::Raster r = vis::rasterOf(view, kStep);
    // The course points in 64 m buckets (a margin of one bucket).
    const u32 bn = static_cast<u32>(view.mapSize / kBucket) + 3;
    vector<vector<const RiverPoint*>> buckets(static_cast<size_t>(bn) * bn);
    const auto bucketOf = [&](f32 x, f32 z) -> i32 {
        const i32 bx = static_cast<i32>(std::floor((x - view.minX) / kBucket)) + 1;
        const i32 bz = static_cast<i32>(std::floor((z - view.minZ) / kBucket)) + 1;
        if (bx < 0 || bz < 0 || bx >= static_cast<i32>(bn) ||
            bz >= static_cast<i32>(bn)) {
            return -1;
        }
        return bz * static_cast<i32>(bn) + bx;
    };
    for (const auto& river : view.rivers) {
        for (const RiverPoint& pt : river.points) {
            const i32 b = bucketOf(pt.x, pt.z);
            if (b >= 0) {
                buckets[static_cast<size_t>(b)].push_back(&pt);
            }
        }
    }
    struct Spike {
        f32 x, z, h, drop;
        f32 hang;        // over the nearest course's water
        f32 courseDist;  // to the nearest course point (1e9 = none near)
    };
    vector<Spike> spikes;
    u64 land = 0;
    for (u32 row = 1; row + 1 < r.n; ++row) {
        for (u32 c = 1; c + 1 < r.n; ++c) {
            const f32 h = r.at(row, c);
            if (h <= view.seaLevel() + 1.0f) {
                continue;
            }
            ++land;
            f32 hi = -1.0e9f;
            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    if (dx || dz) {
                        hi = glm::max(hi, r.at(row + dz, c + dx));
                    }
                }
            }
            if (h - hi < kPinnacleDrop) {
                continue;
            }
            Spike s { r.minX + static_cast<f32>(c) * kStep,
                      r.minZ + static_cast<f32>(row) * kStep, h, h - hi,
                      0.0f, 1.0e9f };
            const i32 b = bucketOf(s.x, s.z);
            for (i32 dz = -1; dz <= 1 && b >= 0; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    const i32 nb = b + dz * static_cast<i32>(bn) + dx;
                    if (nb < 0 || nb >= static_cast<i32>(buckets.size())) {
                        continue;
                    }
                    for (const RiverPoint* pt : buckets[static_cast<size_t>(nb)]) {
                        const f32 d = std::hypot(pt->x - s.x, pt->z - s.z);
                        if (d < s.courseDist) {
                            s.courseDist = d;
                            s.hang = h - pt->surface;
                        }
                    }
                }
            }
            spikes.push_back(s);
        }
    }
    vector<f32> drops, nearDrops;
    u32 nearCourse = 0, rim = 0;
    // The lattice a rim pinnacle sits on: the parity of its 8 m raster
    // indices (even, even) = the 16 m window texels from the map corner
    // (waterMargin is a multiple of 16 m), the other three classes = the
    // points between them. A uniform spread = no grid; a single class
    // = the artefact of one grid.
    u32 parity[4] = { 0, 0, 0, 0 };
    for (const Spike& s : spikes) {
        drops.push_back(s.drop);
        if (s.courseDist <= kCourseReach) {
            ++nearCourse;
            nearDrops.push_back(s.drop);
            if (s.hang > 5.0f) {
                ++rim;
                const u32 px = static_cast<u32>(std::lround((s.x - r.minX) / kStep)) & 1u;
                const u32 pz = static_cast<u32>(std::lround((s.z - r.minZ) / kStep)) & 1u;
                ++parity[px * 2 + pz];
            }
        }
    }
    const f64 km2 = static_cast<f64>(land) * kStep * kStep * 1.0e-6;
    LOG_INFO("  pinnacles (a texel {:.0f} m or more above all 8 neighbours at "
             "{:.0f} m): {} on the land ({:.1f} /km2), drop median {:.0f} / "
             "p95 {:.0f} / max {:.0f} m; within {:.0f} m of a course {} "
             "({:.0f} %), of which above its water {} — drop median {:.0f} m",
             kPinnacleDrop, kStep, spikes.size(), spikes.size() / glm::max(km2, 1e-3),
             median(drops), percentile(drops, 95),
             drops.empty() ? 0.0f : *std::max_element(drops.begin(), drops.end()),
             kCourseReach, nearCourse,
             100.0 * nearCourse / glm::max<size_t>(spikes.size(), 1), rim,
             median(nearDrops));
    LOG_INFO("  pinnacles on a rim by 8 m lattice parity (x, z): even-even "
             "{} (the 16 m window texels), even-odd {}, odd-even {}, odd-odd {}",
             parity[0], parity[1], parity[2], parity[3]);
    // The tallest on a rim, to go and look at.
    vector<const Spike*> rims;
    for (const Spike& s : spikes) {
        if (s.courseDist <= kCourseReach && s.hang > 5.0f) {
            rims.push_back(&s);
        }
    }
    std::sort(rims.begin(), rims.end(), [](const Spike* a, const Spike* b) {
        return a->drop > b->drop;
    });
    for (size_t i = 0; i < glm::min<size_t>(rims.size(), 6); ++i) {
        const Spike& s = *rims[i];
        LOG_INFO("    rim pinnacle at ({:.0f}, {:.0f}) h {:.0f} m: drop {:.0f} m, "
                 "{:.0f} m from the course, {:.0f} m above its water",
                 s.x, s.z, s.h, s.drop, s.courseDist, s.hang);
    }
    // --at: the published ground around the point at 4 m, +-48 m (rows
    // = z, columns = x), to read a rim's pattern.
    if (ctx.zoomAt) {
        LOG_INFO("  pinnacles: the ground at 4 m around ({:.0f}, {:.0f}), "
                 "-48..+48 m, rows = z",
                 ctx.zoomAt->x, ctx.zoomAt->y);
        for (f32 dz = -48.0f; dz <= 48.0f; dz += 4.0f) {
            str row;
            for (f32 dx = -48.0f; dx <= 48.0f; dx += 4.0f) {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "%5.0f",
                              view.height(ctx.zoomAt->x + dx, ctx.zoomAt->y + dz));
                row += buf;
            }
            LOG_INFO("    z {:+3.0f}:{}", dz, row);
        }
        // The same point in the continent ground (16 m, before the map
        // bake): is the spike inherited or made by the map?
        {
            const auto& continent = ctx.continent();
            if (continent) {
                LOG_INFO("  pinnacles: the continent ground at 16 m around "
                         "({:.0f}, {:.0f}), -64..+64 m, rows = z",
                         ctx.zoomAt->x, ctx.zoomAt->y);
                for (f32 dz = -64.0f; dz <= 64.0f; dz += 16.0f) {
                    str row;
                    for (f32 dx = -64.0f; dx <= 64.0f; dx += 16.0f) {
                        f32 h = 0.0f;
                        char buf[16];
                        if (continent->heightAt(ctx.zoomAt->x + dx,
                                                ctx.zoomAt->y + dz, h)) {
                            std::snprintf(buf, sizeof(buf), "%6.0f", h);
                        } else {
                            std::snprintf(buf, sizeof(buf), "%6s", "-");
                        }
                        row += buf;
                    }
                    LOG_INFO("    z {:+3.0f}:{}", dz, row);
                }
            }
        }
    }
}

// The crest, plan to ground, per moyen: ONE prominence (the highest
// point within 0.3 r over the mean of the ring at 1.2 r) measured on
// five surfaces — the plan's kernel lift alone, the controls' floor
// (world base + zone storeys), the analytic macro (floor + landform +
// relief texture), the continent's eroded ground and the published map
// — so the stage that absorbs a crest is named: the floor (a
// neighbouring zone standing higher than the site's), the relief, the
// continent erosion or the map bake (fine relief, carves, gorges). The
// five contributions sum to the baked prominence.
void reportPlanVsGround(const ReportContext& ctx) {
    using render::terraingen::KernelShape;
    using render::terraingen::PoiTier;
    using render::terraingen::poiTraits;
    const game::MapView& view = *ctx.view;
    const auto& cp = ctx.cp;
    const auto& ctl = ctx.controls;
    const vis::Raster r = vis::rasterOf(view, 16.0f);
    const auto& continent = ctx.continent();
    enum Level : u32 { kPlan, kLandform, kFloor, kAnalytic, kContinent, kBaked, kLevels };
    const auto sampleAt = [&](u32 level, f32 x, f32 z) -> f32 {
        switch (level) {
        case kPlan: {
            const auto ps = render::terraingen::planSampleAt(
                cp.world, cp.poi, x, z, zonesOf(cp));
            return ps.lift + ps.petitLift;
        }
        case kLandform:
            return ctl.at(x, z).plateau;
        case kFloor:
            return ctl.at(x, z).base;
        case kAnalytic:
            return render::terraingen::macroHeightAnalytic(
                ctl, ctx.params.macro, x, z);
        case kContinent: {
            f32 h = 0.0f;
            if (continent && continent->heightAt(x, z, h)) {
                return h;
            }
            return render::terraingen::macroHeightAnalytic(
                ctl, ctx.params.macro, x, z);
        }
        default:
            return r.sample(x, z);
        }
    };
    const auto sites = render::terraingen::poiSitesNear(
        cp.world, cp.poi, view.minX, view.minZ, view.maxX, view.maxZ,
        zonesOf(cp));
    // Per contribution: plan, texture (the controls' landform lift
    // beyond the kernel: the story mountains, the zone pieces), floor,
    // relief (analytic - landform - floor), continent erosion
    // (continent - analytic), bake (baked - continent).
    enum Part : u32 { pPlan, pTexture, pFloor, pRelief, pContinent, pBake, kParts };
    const char* partName[kParts] = { "plan", "texture", "floor", "relief",
                                     "continent", "bake" };
    vector<f32> parts[kParts], baked, planProm;
    u32 absorbedBy[kParts] = { 0, 0, 0, 0, 0, 0 };
    u32 moyens = 0;
    for (const auto& s : sites) {
        if (s.tier != PoiTier::Moyen || !view.inside(s.x, s.z)) {
            continue;
        }
        const KernelShape shape = poiTraits(s.type).shape;
        if (s.height < 30.0f || shape == KernelShape::Basin ||
            shape == KernelShape::Pad || shape == KernelShape::Mound ||
            shape == KernelShape::Trench) {
            continue;
        }
        f32 prom[kLevels];
        const f32 core = glm::min(0.3f * s.radius, 400.0f);
        for (u32 level = 0; level < kLevels; ++level) {
            f32 summit = -1.0e9f;
            for (f32 z = s.z - core; z <= s.z + core; z += 32.0f) {
                for (f32 x = s.x - core; x <= s.x + core; x += 32.0f) {
                    if ((x - s.x) * (x - s.x) + (z - s.z) * (z - s.z) >
                        core * core) {
                        continue;
                    }
                    summit = glm::max(summit, sampleAt(level, x, z));
                }
            }
            f32 ring = 0.0f;
            for (u32 k = 0; k < 8; ++k) {
                const f32 a = static_cast<f32>(k) * 0.7853982f;
                ring += sampleAt(level, s.x + 1.2f * s.radius * std::cos(a),
                                 s.z + 1.2f * s.radius * std::sin(a));
            }
            prom[level] = summit - ring * 0.125f;
        }
        f32 part[kParts];
        part[pPlan] = prom[kPlan];
        part[pTexture] = prom[kLandform] - prom[kPlan];
        part[pFloor] = prom[kFloor];
        part[pRelief] = prom[kAnalytic] - prom[kLandform] - prom[kFloor];
        part[pContinent] = prom[kContinent] - prom[kAnalytic];
        part[pBake] = prom[kBaked] - prom[kContinent];
        u32 worst = pTexture;
        for (u32 p = pTexture; p < kParts; ++p) {
            parts[p].push_back(part[p]);
            if (part[p] < part[worst]) {
                worst = p;
            }
        }
        parts[pPlan].push_back(part[pPlan]);
        baked.push_back(prom[kBaked]);
        ++absorbedBy[worst];
        ++moyens;
        LOG_INFO("    crest of the moyen {} at ({:.0f}, {:.0f}) r {:.0f}: plan "
                 "{:.0f} -> texture {:+.0f}, floor {:+.0f}, relief {:+.0f}, "
                 "continent {:+.0f}, bake {:+.0f} = baked {:.0f} m (absorbed "
                 "by the {})",
                 render::terraingen::poiTypeName(s.type), s.x, s.z, s.radius,
                 part[pPlan], part[pTexture], part[pFloor], part[pRelief],
                 part[pContinent], part[pBake], prom[kBaked], partName[worst]);
    }
    LOG_INFO("  crest plan -> ground over {} moyens: plan median {:.0f} m, "
             "baked median {:.0f} m; contributions (median) texture {:+.0f}, "
             "floor {:+.0f}, relief {:+.0f}, continent {:+.0f}, bake {:+.0f} "
             "m; the worst loss is the texture for {}, the floor for {}, the "
             "relief for {}, the continent for {}, the bake for {}{}",
             moyens, median(parts[pPlan]), median(baked),
             median(parts[pTexture]), median(parts[pFloor]),
             median(parts[pRelief]), median(parts[pContinent]),
             median(parts[pBake]), absorbedBy[pTexture], absorbedBy[pFloor],
             absorbedBy[pRelief], absorbedBy[pContinent], absorbedBy[pBake],
             continent ? "" : " (no continent ground: continent = analytic)");
}

// The base relief by SOURCE (docs/PAYSAGE.md §7.9): the analytic macro
// of the land split into the terms of landHeight (reliefSourcesAt) —
// world floor, zone storeys, the étage carrier (rolling), the designed
// landforms, the story-mode mountains beyond them, the crest chains,
// the beds — so a brick that moves one source is read on that source;
// the §4 families (socle / versant / drame) of the published ground;
// the same split on the crest of each moyen (the analytic summit over
// the ring at 1.2 r, the sources read at the same points, so they sum
// to the analytic prominence); the land under a landform footprint.
void reportReliefSources(const ReportContext& ctx) {
    using render::terraingen::KernelShape;
    using render::terraingen::PoiTier;
    using render::terraingen::ReliefSources;
    using render::terraingen::poiTraits;
    const game::MapView& view = *ctx.view;
    const auto& cp = ctx.cp;
    const auto& ctl = ctx.controls;
    const auto sourcesAt = [&](f32 x, f32 z) {
        return render::terraingen::reliefSourcesAt(ctl, ctx.params.macro, x,
                                                   z);
    };
    enum Src : u32 {
        sWorld, sStorey, sRolling, sDesigned, sChains, sBeds, sBasin,
        sTerrace, kSrc
    };
    const char* srcName[kSrc] = { "world", "storey", "rolling", "designed",
                                  "chains", "beds", "basin", "terrace" };
    const auto termsOf = [](const ReliefSources& r, f32 (&t)[kSrc]) {
        t[sWorld] = r.world;
        t[sStorey] = r.storey;
        t[sRolling] = r.rolling;
        t[sDesigned] = r.designed;
        t[sChains] = r.chains;
        t[sBeds] = r.beds;
        t[sBasin] = r.basin;
        t[sTerrace] = r.terrace;
    };
    // The silhouette landforms of the map (a grand or a moyen that
    // stands up): their footprint is 1.5 r.
    const auto sites = render::terraingen::poiSitesNear(
        cp.world, cp.poi, view.minX, view.minZ, view.maxX, view.maxZ,
        zonesOf(cp));
    const auto silhouette = [&](const render::terraingen::PoiSite& s) {
        const KernelShape shape = poiTraits(s.type).shape;
        return s.tier != PoiTier::Petit && view.inside(s.x, s.z) &&
               s.height >= 30.0f && shape != KernelShape::Basin &&
               shape != KernelShape::Pad && shape != KernelShape::Mound &&
               shape != KernelShape::Trench;
    };
    const auto underFootprint = [&](f32 x, f32 z) {
        for (const auto& s : sites) {
            if (silhouette(s) &&
                std::hypot(x - s.x, z - s.z) <= 1.5f * s.radius) {
                return true;
            }
        }
        return false;
    };

    // (a) The sources over the land, 64 m lattice.
    vector<f32> mag[kSrc];
    u32 land = 0, under = 0;
    u32 largest[kSrc] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    for (f32 z = view.minZ + 32.0f; z < view.maxZ; z += 64.0f) {
        for (f32 x = view.minX + 32.0f; x < view.maxX; x += 64.0f) {
            if (!view.inside(x, z)) {
                continue;
            }
            const ReliefSources r = sourcesAt(x, z);
            if (r.sea) {
                continue;
            }
            ++land;
            under += underFootprint(x, z) ? 1u : 0u;
            f32 t[kSrc];
            termsOf(r, t);
            u32 big = sRolling;
            for (u32 k = 0; k < kSrc; ++k) {
                mag[k].push_back(std::abs(t[k]));
                if (k >= sRolling && k <= sBeds &&
                    std::abs(t[k]) > std::abs(t[big])) {
                    big = k;
                }
            }
            ++largest[big];
        }
    }
    if (land == 0) {
        LOG_INFO("  relief sources: no land");
        return;
    }
    str line;
    for (u32 k = 0; k < kSrc; ++k) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%s%s %.0f / %.0f", k ? ", " : "",
                      srcName[k], median(mag[k]), percentile(mag[k], 90));
        line += buf;
    }
    LOG_INFO("  relief sources ({} land points at 64 m), median |m| / p90: {}",
             land, line);
    LOG_INFO("  relief sources: the largest texture term is the rolling on "
             "{:.0f} % of the land, the designed on {:.0f} %, the chains on "
             "{:.0f} %, the beds on {:.0f} %; land under a landform "
             "footprint (1.5 r of a silhouette grand or moyen) {:.0f} %",
             100.0 * largest[sRolling] / land, 100.0 * largest[sDesigned] / land,
             100.0 * largest[sChains] / land, 100.0 * largest[sBeds] / land,
             100.0 * under / land);

    // (b) The §4 families of the published ground, 32 m lattice on a
    // 16 m raster: socle = slope < 10 deg and relief < 15 m over 250 m,
    // drame = slope > 30 deg, versant between.
    {
        const vis::Raster r = vis::rasterOf(view, 16.0f);
        u32 pts = 0, socle = 0, drame = 0, steep = 0;
        vector<f32> reliefs;
        for (f32 z = view.minZ + 16.0f; z < view.maxZ; z += 32.0f) {
            for (f32 x = view.minX + 16.0f; x < view.maxX; x += 32.0f) {
                const f32 h = r.sample(x, z);
                if (h <= view.seaLevel() + 1.0f) {
                    continue;
                }
                ++pts;
                const f32 slope = r.slope(x, z);
                f32 lo = h, hi = h;
                for (f32 dz = -128.0f; dz <= 128.0f; dz += 16.0f) {
                    for (f32 dx = -128.0f; dx <= 128.0f; dx += 16.0f) {
                        const f32 v = r.sample(x + dx, z + dz);
                        lo = glm::min(lo, v);
                        hi = glm::max(hi, v);
                    }
                }
                const f32 relief = hi - lo;
                reliefs.push_back(relief);
                if (slope > 0.5774f) {
                    ++drame;
                } else if (slope < 0.1763f && relief < 15.0f) {
                    ++socle;
                }
                steep += slope > 0.5774f;
            }
        }
        const u32 versant = pts - socle - drame;
        LOG_INFO("  families (§4) on the published ground ({} points): socle "
                 "{:.0f} % (slope < 10 deg, relief < 15 m / 250 m), versant "
                 "{:.0f} %, drame {:.0f} % (slope > 30 deg) — target 40 / 35 "
                 "/ 25; relief 250 m median {:.0f} m, p90 {:.0f} m (target "
                 "20-40)",
                 pts, pts ? 100.0 * socle / pts : 0.0,
                 pts ? 100.0 * versant / pts : 0.0,
                 pts ? 100.0 * drame / pts : 0.0, median(reliefs),
                 percentile(reliefs, 90));
    }

    // (c) The crest of each moyen by source: the analytic summit (the
    // highest land within 0.3 r) over the ring at 1.2 r, every source
    // read at those same points.
    vector<f32> prom[kSrc], total;
    u32 moyens = 0;
    for (const auto& s : sites) {
        if (s.tier != PoiTier::Moyen || !silhouette(s)) {
            continue;
        }
        const f32 core = glm::min(0.3f * s.radius, 400.0f);
        f32 best = -1.0e9f;
        ReliefSources summit;
        for (f32 z = s.z - core; z <= s.z + core; z += 32.0f) {
            for (f32 x = s.x - core; x <= s.x + core; x += 32.0f) {
                if ((x - s.x) * (x - s.x) + (z - s.z) * (z - s.z) >
                    core * core) {
                    continue;
                }
                const ReliefSources r = sourcesAt(x, z);
                if (r.land > best) {
                    best = r.land;
                    summit = r;
                }
            }
        }
        f32 ring[kSrc] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        f32 ringLand = 0.0f;
        for (u32 k = 0; k < 8; ++k) {
            const f32 a = static_cast<f32>(k) * 0.7853982f;
            const ReliefSources r =
                sourcesAt(s.x + 1.2f * s.radius * std::cos(a),
                          s.z + 1.2f * s.radius * std::sin(a));
            f32 t[kSrc];
            termsOf(r, t);
            for (u32 j = 0; j < kSrc; ++j) {
                ring[j] += t[j] * 0.125f;
            }
            ringLand += r.land * 0.125f;
        }
        f32 top[kSrc];
        termsOf(summit, top);
        f32 p[kSrc];
        for (u32 j = 0; j < kSrc; ++j) {
            p[j] = top[j] - ring[j];
            prom[j].push_back(p[j]);
        }
        total.push_back(summit.land - ringLand);
        ++moyens;
        LOG_INFO("    crest sources of the moyen {} at ({:.0f}, {:.0f}): "
                 "analytic {:.0f} m = world {:+.0f}, storey {:+.0f}, rolling "
                 "{:+.0f}, designed {:+.0f}, chains {:+.0f}, beds {:+.0f}, "
                 "basin {:+.0f}, terrace {:+.0f}",
                 render::terraingen::poiTypeName(s.type), s.x, s.z,
                 summit.land - ringLand, p[sWorld], p[sStorey], p[sRolling],
                 p[sDesigned], p[sChains], p[sBeds], p[sBasin], p[sTerrace]);
    }
    LOG_INFO("  crest sources over {} moyens (median): analytic {:.0f} m = "
             "world {:+.0f}, storey {:+.0f}, rolling {:+.0f}, designed "
             "{:+.0f}, chains {:+.0f}, beds {:+.0f}, basin {:+.0f}, terrace "
             "{:+.0f}",
             moyens, median(total), median(prom[sWorld]),
             median(prom[sStorey]), median(prom[sRolling]),
             median(prom[sDesigned]), median(prom[sChains]),
             median(prom[sBeds]), median(prom[sBasin]),
             median(prom[sTerrace]));
}

void reportPoiVisibility(ReportContext& ctx, const vis::Raster& r) {
    using render::terraingen::PoiTier;
    const game::MapView& view = *ctx.view;
    const auto& cp = ctx.cp;
    constexpr f32 kEye = 1.7f;
    constexpr f32 kMoyenReach = 3000.0f; // the goal of the next walk

    // The targets: the map's grands and moyens that stand up.
    const auto sites = render::terraingen::poiSitesNear(
        cp.world, cp.poi, view.minX, view.minZ, view.maxX, view.maxZ,
        zonesOf(cp));
    vector<vis::Target> grands, moyens;
    u32 grandSites = 0, moyenSites = 0;
    for (const auto& s : sites) {
        if (s.tier == PoiTier::Petit || !view.inside(s.x, s.z)) {
            continue;
        }
        (s.tier == PoiTier::Grand ? grandSites : moyenSites) += 1;
        const auto t = vis::targetOf(r, s, view.seaLevel());
        if (t) {
            (s.tier == PoiTier::Grand ? grands : moyens).push_back(*t);
        }
        // The site as planned and as baked: its summit, and how far it
        // stands above the ring at 1.2 radius (prominence).
        const f32 sx = t ? t->x : s.x;
        const f32 sz = t ? t->z : s.z;
        const f32 summit = r.sample(sx, sz);
        f32 ring = 0.0f;
        for (u32 k = 0; k < 8; ++k) {
            const f32 a = static_cast<f32>(k) * 0.7853982f;
            ring += r.sample(s.x + 1.2f * s.radius * std::cos(a),
                             s.z + 1.2f * s.radius * std::sin(a));
        }
        ring *= 0.125f;
        LOG_INFO("    {} {} at ({:.0f}, {:.0f}) r {:.0f} m lift {:.0f} m: "
                 "baked summit {:.0f} m, prominence {:.0f} m{}",
                 s.tier == PoiTier::Grand ? "grand" : "moyen",
                 render::terraingen::poiTypeName(s.type), s.x, s.z,
                 s.radius, s.height, summit, summit - ring,
                 t ? "" : " (no silhouette)");
    }

    // The walkable lattice: dry land under 30 deg, 32 m apart.
    const f32 step = 32.0f;
    const u32 n = static_cast<u32>(view.mapSize / step);
    vector<u8> cls(static_cast<size_t>(n) * n, 0); // 0 n/a, 1 none, 2 moyen, 3 grand, 4 both
    u32 land = 0, walkable = 0, seeGrand = 0, seeMoyen = 0, seeBoth = 0;
    u32 nearestSeen = 0;
    u32 byBand[3] = { 0, 0, 0 }, inBand[3] = { 0, 0, 0 }; // grand at < 2, 2-4, > 4 km
    for (u32 row = 0; row < n; ++row) {
        for (u32 c = 0; c < n; ++c) {
            const f32 x = view.minX + (static_cast<f32>(c) + 0.5f) * step;
            const f32 z = view.minZ + (static_cast<f32>(row) + 0.5f) * step;
            const f32 h = r.sample(x, z);
            if (h <= view.seaLevel() + 1.0f) {
                continue;
            }
            ++land;
            if (r.slope(x, z) > 0.5774f || view.wet(x, z)) {
                continue;
            }
            ++walkable;
            const f32 eye = h + kEye;
            bool grand = false;
            f32 dGrand = 1.0e9f;
            for (const vis::Target& t : grands) {
                dGrand = glm::min(dGrand, std::hypot(t.x - x, t.z - z));
                grand = grand || vis::seesTarget(r, x, z, eye, t);
            }
            bool moyen = false;
            const vis::Target* nearest = nullptr;
            f32 dNearest = 1.0e9f;
            for (const vis::Target& t : moyens) {
                const f32 d = std::hypot(t.x - x, t.z - z);
                if (d < dNearest) {
                    dNearest = d;
                    nearest = &t;
                }
                if (d <= kMoyenReach && !moyen) {
                    moyen = vis::seesTarget(r, x, z, eye, t);
                }
            }
            if (nearest && vis::seesTarget(r, x, z, eye, *nearest)) {
                ++nearestSeen;
            }
            seeGrand += grand;
            seeMoyen += moyen;
            seeBoth += grand && moyen;
            if (!grands.empty()) {
                const u32 band = dGrand < 2000.0f ? 0 : dGrand < 4000.0f ? 1 : 2;
                ++inBand[band];
                byBand[band] += grand;
            }
            cls[static_cast<size_t>(row) * n + c] =
                grand && moyen ? 4 : grand ? 3 : moyen ? 2 : 1;
        }
    }
    const f64 wk = static_cast<f64>(glm::max(walkable, 1u));
    LOG_INFO("  poi visibility: {} grands ({} stand up), {} moyens ({} stand "
             "up); walkable {:.0f} % of the land ({} points at 32 m)",
             grandSites, grands.size(), moyenSites, moyens.size(),
             100.0 * walkable / glm::max(land, 1u), walkable);
    LOG_INFO("  poi visibility: from the walkable ground — the grand {:.1f} %, "
             "a moyen within 3 km {:.1f} %, both {:.1f} % (target 90), the "
             "nearest moyen {:.1f} %; the grand by distance < 2 km {:.0f} %, "
             "2-4 km {:.0f} %, > 4 km {:.0f} %",
             100.0 * seeGrand / wk, 100.0 * seeMoyen / wk,
             100.0 * seeBoth / wk, 100.0 * nearestSeen / wk,
             100.0 * byBand[0] / glm::max(inBand[0], 1u),
             100.0 * byBand[1] / glm::max(inBand[1], 1u),
             100.0 * byBand[2] / glm::max(inBand[2], 1u));

    // The summit rewards: from each moyen summit, >= 2 other moyens and
    // the grand (>= 90 % of the summits).
    u32 summitsOk = 0, summitsGrand = 0;
    vector<f32> seenCounts;
    for (const vis::Target& s : moyens) {
        const f32 eye = s.h + kEye;
        u32 seen = 0;
        for (const vis::Target& t : moyens) {
            if (&t == &s) {
                continue;
            }
            seen += vis::seesTarget(r, s.x, s.z, eye, t);
        }
        bool grand = false;
        for (const vis::Target& t : grands) {
            grand = grand || vis::seesTarget(r, s.x, s.z, eye, t);
        }
        seenCounts.push_back(static_cast<f32>(seen));
        summitsGrand += grand;
        summitsOk += grand && seen >= 2;
    }
    LOG_INFO("  poi visibility: from the moyen summits — other moyens seen "
             "median {:.0f}, the grand {} / {}, >= 2 moyens + the grand {} / "
             "{} ({:.0f} %, target 90)",
             median(seenCounts), summitsGrand, moyens.size(), summitsOk,
             moyens.size(),
             100.0 * summitsOk / glm::max<size_t>(moyens.size(), 1));

    // The triangle along the walks: from the ground of the walk a -> w
    // -> b (eye 1.7 m), is b's summit seen at the start, lost on the
    // way, seen again before arrival. Both directions of every edge
    // whose ends both stand up. Each loss of the goal is laid on what
    // hides it — the first ground point over the sight line: the
    // goal's own foot (within 1.5 radius), the walker's foreground
    // (300 m), a border wall, a third zone's ground, the zone's own
    // relief — and every gate the walk crosses is read as a triangle:
    // the goal hidden at the ramp's foot, shown past the gate.
    const auto edges = render::terraingen::poiEdgesNear(
        cp.world, cp.poi, view.minX, view.minZ, view.maxX, view.maxZ,
        zonesOf(cp));
    const auto targetFor = [&](const render::terraingen::PoiSite& s) {
        for (const vis::Target& t : moyens) {
            if (t.site.cellX == s.cellX && t.site.cellZ == s.cellZ) {
                return static_cast<const vis::Target*>(&t);
            }
        }
        return static_cast<const vis::Target*>(nullptr);
    };
    enum Occluder : u32 {
        Body = 0, Apron, Foreground, Wall, Third, Relief, kOccluders
    };
    static const char* const kOccluderName[kOccluders] = {
        "the goal's own body", "the goal's apron", "the foreground",
        "a border wall", "a third zone", "the zone's relief"
    };
    const auto zoneOf = [&](f32 x, f32 z) {
        return render::terraingen::zoneSiteAt(cp.world, cp.zones, x, z).hash;
    };
    // What hides the target from the eye: the first ground point over
    // the sight line to its summit (the march of vis::sees), classified
    // — the goal's own body (within its radius), its apron (to 1.5
    // radius), the walker's foreground, a wall, a third zone, the rest
    // — and what kind of ground it is: a cliff step (slope over 30
    // degrees, or the controls' terrace field), a bump of texture (under
    // 8 m over the eye's ground), the flank itself.
    enum Kind : u32 { Cliff = 0, Bump, Flank, kKinds };
    static const char* const kKindName[kKinds] = { "a cliff step", "a bump",
                                                   "the flank" };
    struct Hider {
        Occluder who { Relief };
        Kind kind { Flank };
        f32 dist { 0.0f };  // eye to the occluder (m)
        f32 rise { 0.0f };  // the occluder over the eye's ground (m)
        f32 slope { 0.0f }; // degrees
    };
    const auto occluderOf = [&](f32 ex, f32 ez, f32 ey, const vis::Target& t,
                                u32 eyeZone, u32 goalZone) {
        f32 tx = t.x, tz = t.z, ty = t.h;
        if (t.rim > 0.0f) {
            const f32 dx = ex - t.site.x;
            const f32 dz = ez - t.site.z;
            const f32 len = std::sqrt(dx * dx + dz * dz);
            if (len > t.rim) {
                tx = t.site.x + dx / len * t.rim;
                tz = t.site.z + dz / len * t.rim;
                ty = r.sample(tx, tz);
            }
        }
        const f32 dx = tx - ex;
        const f32 dz = tz - ez;
        const f32 len = std::sqrt(dx * dx + dz * dz);
        f32 ox = ex, oz = ez;
        for (f32 d = 16.0f; d < len - 16.0f; d += 8.0f) {
            const f32 u = d / len;
            ox = ex + dx * u;
            oz = ez + dz * u;
            if (r.sample(ox, oz) > glm::mix(ey, ty, u) + 0.5f) {
                break;
            }
        }
        Hider h;
        h.dist = std::hypot(ox - ex, oz - ez);
        h.rise = r.sample(ox, oz) - (ey - kEye);
        h.slope = std::atan(r.slope(ox, oz)) * 57.29578f;
        const f32 terrace = ctx.controls.at(ox, oz).terrace;
        h.kind = (h.slope > 30.0f || terrace > 0.5f) ? Cliff
                 : h.rise < 8.0f                      ? Bump
                                                      : Flank;
        const f32 toGoal = std::hypot(ox - t.site.x, oz - t.site.z);
        if (toGoal < t.site.radius) {
            h.who = Body;
        } else if (toGoal < 1.5f * t.site.radius) {
            h.who = Apron;
        } else if (h.dist < 300.0f) {
            h.who = Foreground;
        } else if (render::terraingen::zoneSampleAt(cp.world, cp.zones, ox, oz)
                       .wall > 0.5f) {
            h.who = Wall;
        } else {
            const u32 zone = zoneOf(ox, oz);
            h.who = zone != eyeZone && zone != goalZone ? Third : Relief;
        }
        return h;
    };
    // The border crossings of the walks, by what carries the walk over
    // the riser: a zone gate, the walk's own corridor ramp, or the raw
    // wall; each read as a triangle (the goal at the sample before the
    // riser against the first sample past it).
    enum Crossing : u32 { ByGate = 0, ByCorridor, ByWall, kCrossings };
    static const char* const kCrossingName[kCrossings] = { "gate", "corridor",
                                                           "raw wall" };
    // One set of counters per family of lines: the plan's walks, then
    // the same walks routed on the ground (reportPaths).
    struct WalkStats {
        u32 walks = 0, hideReveal = 0, alwaysSeen = 0, neverSeen = 0,
            lostAtEnd = 0, lateOnly = 0, seenAtArrival = 0;
        u32 lostBy[kOccluders] = {};
        u32 neverBy[kOccluders] = {};
        u32 startBy[kOccluders] = {};
        u32 lostKind[kKinds] = {};
        u32 endKind[kKinds] = {}; // the hider of the walks hidden on arrival
        vector<f32> lostDist, lostRise;
        u32 crossed[kCrossings] = {}, crossTriangle[kCrossings] = {},
            crossBoth[kCrossings] = {}, crossNone[kCrossings] = {},
            crossLost[kCrossings] = {};
        u32 gatePads = 0, gatePadSees = 0;
        vector<str> failed;
        // Every crossing again, by what the door could do about it: the
        // way the riser is taken (up, down, level), the distance to the
        // goal (< 1 km, 1-2 km, beyond), and the crossings that are no
        // triangle where the SAME riser, taken up to 200 m to one side,
        // would be one (the goal hidden at that foot, shown at that top).
        struct Detail {
            u32 n[3] = {}, triangle[3] = {}, both[3] = {}, none[3] = {},
                lost[3] = {}, movable[3] = {};
            u32 nearN[3] = {}, nearTriangle[3] = {}, nearMovable[3] = {};
            // What hides the goal at the TOP of a riser taken up.
            u32 topHider[kOccluders] = {};
        } detail;
    };
    // The walk a -> b along `line` (its samples, a's foot first, b's
    // foot last; `total` meters): the arrival is the FOOT of the goal —
    // past its radius the walker is on it (on a mesa's top, under a
    // cone's summit) and sees no skyline of it.
    const auto walk = [&](const render::terraingen::PoiSite& a,
                          const render::terraingen::PoiSite& b,
                          const vector<Vec2>& line, f32 total, WalkStats& st) {
        const vis::Target* tb = targetFor(b);
        if (!tb || line.size() < 2) {
            return;
        }
        auto& [walks, hideReveal, alwaysSeen, neverSeen, lostAtEnd, lateOnly,
               seenAtArrival, lostBy, neverBy, startBy, lostKind, endKind,
               lostDist, lostRise, crossed, crossTriangle, crossBoth, crossNone,
               crossLost, gatePads, gatePadSees, failed, detail] = st;
        const u32 samples = static_cast<u32>(line.size()) - 1;
        Vec2 foot { line[0] };
        const u32 goalZone = zoneOf(b.x, b.z);
        bool seenEarly = false, lostMid = false, seenLate = false, any = false;
        bool prevSeen = false, lostOnce = false, inRiser = false,
             seenAtFoot = false, hadPad = false, padSees = false,
             hadGate = false, hadCorridor = false;
        Hider firstHider, lastHider;
        for (u32 i = 0; i <= samples; ++i) {
            const f32 u = static_cast<f32>(i) / static_cast<f32>(samples);
            const f32 x = line[i].x;
            const f32 z = line[i].y;
            const f32 ey = r.sample(x, z) + kEye;
            const bool seen = vis::seesTarget(r, x, z, ey, *tb);
            any = any || seen;
            if (u <= 0.2f) {
                seenEarly = seenEarly || seen;
            } else if (u < 0.8f) {
                lostMid = lostMid || !seen;
            } else {
                seenLate = seenLate || seen;
            }
            if (!seen && (i == 0 || prevSeen)) {
                const Hider h =
                    occluderOf(x, z, ey, *tb, zoneOf(x, z), goalZone);
                if (i == 0) {
                    firstHider = h;
                }
                if (prevSeen && !lostOnce) {
                    lostBy[h.who] += 1;
                    lostKind[h.kind] += 1;
                    lostDist.push_back(h.dist);
                    lostRise.push_back(h.rise);
                    lostOnce = true;
                }
                lastHider = h;
            }
            // The border crossings: the goal at the foot of the riser
            // (the sample before it) against the first sample past it.
            const auto zs =
                render::terraingen::zoneSampleAt(cp.world, cp.zones, x, z);
            if (zs.gate > 0.5f || zs.wall > 0.5f) {
                if (!inRiser) {
                    inRiser = true;
                    seenAtFoot = prevSeen;
                    foot = line[i > 0 ? i - 1 : 0];
                    hadPad = false;
                    padSees = false;
                    hadGate = false;
                    hadCorridor = false;
                }
                hadGate = hadGate || zs.gate > 0.5f;
                hadCorridor =
                    hadCorridor || ctx.controls.at(x, z).corridor > 0.5f;
                if (zs.gatePad > 0.5f) {
                    hadPad = true;
                    padSees = padSees || seen;
                }
            } else if (inRiser) {
                inRiser = false;
                const Crossing by = hadGate       ? ByGate
                                    : hadCorridor ? ByCorridor
                                                  : ByWall;
                ++crossed[by];
                if (!seenAtFoot && seen) {
                    ++crossTriangle[by];
                } else if (seenAtFoot && seen) {
                    ++crossBoth[by];
                } else if (!seenAtFoot) {
                    ++crossNone[by];
                } else {
                    ++crossLost[by];
                }
                gatePads += hadPad;
                gatePadSees += hadPad && padSees;
                const f32 footGround = r.sample(foot.x, foot.y);
                const f32 topGround = r.sample(x, z);
                const u32 way = topGround > footGround + 5.0f   ? 0u
                                : topGround < footGround - 5.0f ? 1u
                                                                : 2u;
                const f32 toGoal = std::hypot(b.x - x, b.z - z);
                const u32 band = toGoal < 1000.0f ? 0u : toGoal < 2000.0f ? 1u : 2u;
                const bool triangle = !seenAtFoot && seen;
                ++detail.n[way];
                ++detail.nearN[band];
                detail.triangle[way] += triangle;
                detail.nearTriangle[band] += triangle;
                detail.both[way] += seenAtFoot && seen;
                detail.none[way] += !seenAtFoot && !seen;
                detail.lost[way] += seenAtFoot && !seen;
                if (way == 0 && !seen) {
                    ++detail.topHider[
                        occluderOf(x, z, ey, *tb, zoneOf(x, z), goalZone).who];
                }
                if (!triangle) {
                    const Vec2 top { x, z };
                    const Vec2 dir = top - foot;
                    const f32 len = glm::length(dir);
                    bool movable = false;
                    for (f32 side = 50.0f; side <= 200.0f && len > 1.0f && !movable;
                         side += 50.0f) {
                        for (const f32 sign : { -1.0f, 1.0f }) {
                            const Vec2 shift =
                                Vec2 { -dir.y, dir.x } / len * (side * sign);
                            const Vec2 f2 = foot + shift;
                            const Vec2 t2 = top + shift;
                            const f32 fg = r.sample(f2.x, f2.y);
                            const f32 tg = r.sample(t2.x, t2.y);
                            if (std::abs(fg - footGround) > 15.0f ||
                                std::abs(tg - topGround) > 15.0f) {
                                continue; // no longer the same riser
                            }
                            if (!vis::seesTarget(r, f2.x, f2.y, fg + kEye, *tb) &&
                                vis::seesTarget(r, t2.x, t2.y, tg + kEye, *tb)) {
                                movable = true;
                            }
                        }
                    }
                    detail.movable[way] += movable;
                    detail.nearMovable[band] += movable;
                }
            }
            prevSeen = seen;
        }
        ++walks;
        seenAtArrival += seenLate;
        if (!any) {
            ++neverSeen;
            neverBy[firstHider.who] += 1;
        } else if (seenEarly && lostMid && seenLate) {
            ++hideReveal;
        } else if (!lostMid && seenEarly && seenLate) {
            ++alwaysSeen;
        } else if (!seenLate) {
            ++lostAtEnd;
            endKind[lastHider.kind] += 1;
        } else {
            ++lateOnly; // seen late, never early
            startBy[firstHider.who] += 1;
        }
        if (!any || !seenLate || !seenEarly) {
            const Hider& h = !any || seenLate ? firstHider : lastHider;
            failed.push_back(fmt::format(
                "walk {} ({:.0f}, {:.0f}) -> {} ({:.0f}, {:.0f}), {:.1f} km: "
                "{}, {} hides it — {} at {:.0f} m, {:+.0f} m over the eye's "
                "ground, {:.0f} deg",
                render::terraingen::poiTypeName(a.type), a.x, a.z,
                render::terraingen::poiTypeName(b.type), b.x, b.z,
                total / 1000.0f,
                !any         ? "never in view"
                : !seenLate  ? "hidden on arrival"
                             : "hidden at the start",
                kOccluderName[h.who], kKindName[h.kind], h.dist, h.rise,
                h.slope));
        }
    };
    // The plan's line a -> w -> b, from a's footprint edge to b's,
    // sampled every 25 m (a gate is 80 m wide).
    const auto planLine = [&](const render::terraingen::PoiSite& a,
                              const render::terraingen::PoiSite& b, f32 wx,
                              f32 wz, f32& total) {
        vector<Vec2> line;
        if (!view.inside(a.x, a.z) || !view.inside(b.x, b.z)) {
            return line;
        }
        const f32 l1 = std::hypot(wx - a.x, wz - a.z);
        const f32 l2 = std::hypot(b.x - wx, b.z - wz);
        total = l1 + l2;
        const f32 from = glm::min(a.radius, 0.4f * total);
        const f32 to = total - glm::min(b.radius, 0.4f * total);
        if (to - from < 200.0f) {
            return line;
        }
        const u32 samples =
            glm::max(8u, static_cast<u32>((to - from) / 25.0f));
        for (u32 i = 0; i <= samples; ++i) {
            const f32 d = glm::mix(
                from, to, static_cast<f32>(i) / static_cast<f32>(samples));
            if (d <= l1) {
                line.push_back({ glm::mix(a.x, wx, d / glm::max(l1, 1.0f)),
                                 glm::mix(a.z, wz, d / glm::max(l1, 1.0f)) });
            } else {
                line.push_back(
                    { glm::mix(wx, b.x, (d - l1) / glm::max(l2, 1.0f)),
                      glm::mix(wz, b.z, (d - l1) / glm::max(l2, 1.0f)) });
            }
        }
        return line;
    };
    WalkStats planStats, pathStats;
    for (const auto& e : edges) {
        f32 total = 0.0f;
        walk(e.a, e.b, planLine(e.a, e.b, e.wx, e.wz, total), total, planStats);
        walk(e.b, e.a, planLine(e.b, e.a, e.wx, e.wz, total), total, planStats);
    }
    for (const RoutedPath& path : ctx.paths) {
        walk(path.a, path.b, path.points, path.length, pathStats);
        const vector<Vec2> back(path.points.rbegin(), path.points.rend());
        walk(path.b, path.a, back, path.length, pathStats);
    }
    const auto printWalks = [&](const char* what, const WalkStats& st) {
    const auto& [walks, hideReveal, alwaysSeen, neverSeen, lostAtEnd, lateOnly,
                 seenAtArrival, lostBy, neverBy, startBy, lostKind, endKind,
                 lostDistC, lostRiseC, crossed, crossTriangle, crossBoth,
                 crossNone, crossLost, gatePads, gatePadSees, failed,
                 detail] = st;
    vector<f32> lostDist = lostDistC, lostRise = lostRiseC;
    LOG_INFO("  poi visibility: {} — {} measured, hide then reveal "
             "{} ({:.0f} %, target 80), always in view {}, seen late only {}, "
             "never in view {}, hidden on arrival {}; the goal in view at the "
             "arrival {} ({:.0f} %)",
             what, walks, hideReveal, 100.0 * hideReveal / glm::max(walks, 1u),
             alwaysSeen, lateOnly, neverSeen, lostAtEnd, seenAtArrival,
             100.0 * seenAtArrival / glm::max(walks, 1u));
    LOG_INFO("  poi visibility: what hides the goal — at the first loss: "
             "{} its own body, {} its apron, {} the foreground, {} a border "
             "wall, {} a third zone, {} the zone's relief; on the walks never "
             "in view: {} / {} / {} / {} / {} / {}; at the start of the walks "
             "seen late only: {} / {} / {} / {} / {} / {}",
             lostBy[Body], lostBy[Apron], lostBy[Foreground], lostBy[Wall],
             lostBy[Third], lostBy[Relief], neverBy[Body], neverBy[Apron],
             neverBy[Foreground], neverBy[Wall], neverBy[Third],
             neverBy[Relief], startBy[Body], startBy[Apron],
             startBy[Foreground], startBy[Wall], startBy[Third],
             startBy[Relief]);
    LOG_INFO("  poi visibility: the hider's kind — at the first loss: {} a "
             "cliff step, {} a bump, {} the flank (eye to hider median {:.0f} "
             "m, hider over the eye's ground median {:.0f} m); on the walks "
             "hidden on arrival: {} / {} / {}",
             lostKind[Cliff], lostKind[Bump], lostKind[Flank],
             lostDist.empty() ? 0.0f : median(lostDist),
             lostRise.empty() ? 0.0f : median(lostRise), endKind[Cliff],
             endKind[Bump], endKind[Flank]);
    for (u32 by = 0; by < kCrossings; ++by) {
        LOG_INFO("  poi visibility: {}, border crossings by {} — {} "
                 "crossed, the triangle (goal hidden at the foot, shown past "
                 "the riser) {} ({:.0f} %), shown at both {}, hidden at both "
                 "{}, lost past the riser {}",
                 what, kCrossingName[by], crossed[by], crossTriangle[by],
                 100.0 * crossTriangle[by] / glm::max(crossed[by], 1u),
                 crossBoth[by], crossNone[by], crossLost[by]);
    }
    LOG_INFO("  poi visibility: crossings with a reveal pad {}, the goal seen "
             "from the pad {}",
             gatePads, gatePadSees);
    static const char* const kWay[3] = { "up", "down", "level" };
    for (u32 way = 0; way < 3; ++way) {
        LOG_INFO("  poi visibility: {}, risers taken {} — {}: the triangle {}, "
                 "shown at both {}, hidden at both {}, lost past {}; no "
                 "triangle, but one within 200 m along the riser {}",
                 what, kWay[way], detail.n[way], detail.triangle[way],
                 detail.both[way], detail.none[way], detail.lost[way],
                 detail.movable[way]);
    }
    LOG_INFO("  poi visibility: {}, at the top of the risers taken up with the "
             "goal still hidden, what hides it — {} its own body, {} its "
             "apron, {} the foreground, {} a border wall, {} a third zone, {} "
             "the zone's relief",
             what, detail.topHider[Body], detail.topHider[Apron],
             detail.topHider[Foreground], detail.topHider[Wall],
             detail.topHider[Third], detail.topHider[Relief]);
    LOG_INFO("  poi visibility: {}, risers by distance to the goal — < 1 km: "
             "{} (triangle {}, movable {}); 1-2 km: {} ({}, {}); beyond: {} "
             "({}, {})",
             what, detail.nearN[0], detail.nearTriangle[0],
             detail.nearMovable[0], detail.nearN[1], detail.nearTriangle[1],
             detail.nearMovable[1], detail.nearN[2], detail.nearTriangle[2],
             detail.nearMovable[2]);
    for (const str& line : failed) {
        LOG_INFO("    {}", line);
    }
    };
    printWalks("the walks of the plan", planStats);
    printWalks("the paths on the ground", pathStats);

    // The petits (principle 6: every zone carries its small one): the
    // petits inside the map that are lifts, their prominence (centre
    // over the ring at 1.2 radius) at four levels — the plan's kernel,
    // the analytic ground, the continent, the baked ground — per type,
    // and the zones with a standing one (baked prominence >= 5 m).
    {
        using render::terraingen::PoiType;
        const auto& ctl = ctx.controls;
        const auto& continent = ctx.continent();
        enum Level : u32 { kPlan, kAnalytic, kContinent, kBaked, kLevels };
        const auto sampleAt = [&](u32 level, f32 x, f32 z) -> f32 {
            switch (level) {
            case kPlan: {
                const auto ps = render::terraingen::planSampleAt(
                    cp.world, cp.poi, x, z, zonesOf(cp));
                return ps.lift + ps.petitLift;
            }
            case kAnalytic:
                return render::terraingen::macroHeightAnalytic(
                    ctl, ctx.params.macro, x, z);
            case kContinent: {
                f32 h = 0.0f;
                if (continent && continent->heightAt(x, z, h)) {
                    return h;
                }
                return render::terraingen::macroHeightAnalytic(
                    ctl, ctx.params.macro, x, z);
            }
            default:
                return r.sample(x, z);
            }
        };
        const auto prominenceAt = [&](u32 level, const auto& s) {
            f32 ring = 0.0f;
            for (u32 k = 0; k < 8; ++k) {
                const f32 ang = static_cast<f32>(k) * 0.7853982f;
                ring += sampleAt(level, s.x + 1.2f * s.radius * std::cos(ang),
                                 s.z + 1.2f * s.radius * std::sin(ang));
            }
            return sampleAt(level, s.x, s.z) - ring / 8.0f;
        };
        std::map<PoiType, std::array<vector<f32>, kLevels>> byType;
        vector<f32> prominence;
        u32 petits = 0, standing = 0;
        std::set<u32> zonesWithPetit;
        for (const auto& s : sites) {
            if (s.tier != PoiTier::Petit || !view.inside(s.x, s.z) ||
                s.height <= 0.0f) {
                continue;
            }
            ++petits;
            auto& rows = byType[s.type];
            for (u32 level = 0; level < kLevels; ++level) {
                rows[level].push_back(prominenceAt(level, s));
            }
            const f32 p = rows[kBaked].back();
            prominence.push_back(p);
            if (p >= 5.0f) {
                ++standing;
                zonesWithPetit.insert(zoneOf(s.x, s.z));
            }
        }
        for (auto& [type, rows] : byType) {
            LOG_INFO("    petit {}: {} sites, radius median {:.0f} m, "
                     "prominence median plan {:.0f} -> analytic {:.0f} -> "
                     "continent {:.0f} -> baked {:.0f} m (p90 baked {:.0f})",
                     render::terraingen::poiTypeName(type), rows[kPlan].size(),
                     [&] {
                         vector<f32> radii;
                         for (const auto& s : sites) {
                             if (s.tier == PoiTier::Petit && s.type == type &&
                                 view.inside(s.x, s.z) && s.height > 0.0f) {
                                 radii.push_back(s.radius);
                             }
                         }
                         return median(radii);
                     }(),
                     median(rows[kPlan]), median(rows[kAnalytic]),
                     median(rows[kContinent]), median(rows[kBaked]),
                     percentile(rows[kBaked], 90));
        }
        std::set<u32> zones;
        for (f32 z = view.minZ + 125.0f; z < view.maxZ; z += 250.0f) {
            for (f32 x = view.minX + 125.0f; x < view.maxX; x += 250.0f) {
                const auto site =
                    render::terraingen::zoneSiteAt(cp.world, cp.zones, x, z);
                if (site.valid && !site.sea && !site.startMeadow &&
                    view.inside(site.x, site.z)) {
                    zones.insert(site.hash);
                }
            }
        }
        LOG_INFO("  poi visibility: the petits — {} lifts in the map, standing "
                 "(prominence >= 5 m) {}, prominence median {:.0f} m / p90 "
                 "{:.0f}; zones with a standing petit {} / {}",
                 petits, standing,
                 prominence.empty() ? 0.0f : median(prominence),
                 prominence.empty() ? 0.0f : percentile(prominence, 90),
                 zonesWithPetit.size(), zones.size());
    }

    ctx.census.seeGrand = 100.0 * seeGrand / wk;
    ctx.census.seeMoyen = 100.0 * seeMoyen / wk;
    ctx.census.seeBoth = 100.0 * seeBoth / wk;
    vis::writePng(view, r, cls, n, step, grands, moyens);
}

// Rivers hugging a map line: nodes within 150 m of the map's four
// border lines, per tier, and the longest run of consecutive nodes
// that stays there. Leaves the worst run's last node in the context
// for the across-the-line transect.
void reportRiversVsMapLines(ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    u32 nodesTotal = 0, nodesNear = 0;
    u32 longestRun = 0;
    u8 longestTier = 0;
    f32 longestX = 0.0f, longestZ = 0.0f;
    // A run's EXTENT along the line (meters between its first and
    // last node, projected on the line) tells a hug from an oblique
    // crossing: a 25-degree crossing stays within 150 m over 650 m
    // without ever running along.
    f32 longestAlong = 0.0f, longestAcross = 0.0f;
    for (const auto& river : view.rivers) {
        u32 run = 0;
        f32 runX0 = 0.0f, runZ0 = 0.0f;
        for (const auto& node : river.points) {
            ++nodesTotal;
            if (mapLineDistance(view, node.x, node.z) < 150.0f) {
                ++nodesNear;
                if (run == 0) {
                    runX0 = node.x;
                    runZ0 = node.z;
                }
                ++run;
                // Which line: the nearer axis decides along/across.
                const f32 dx = glm::min(std::abs(node.x - view.minX),
                                        std::abs(node.x - view.maxX));
                const f32 dz = glm::min(std::abs(node.z - view.minZ),
                                        std::abs(node.z - view.maxZ));
                const bool vertical = dx < dz;
                const f32 along = vertical ? std::abs(node.z - runZ0)
                                           : std::abs(node.x - runX0);
                // The worst run is the one that goes FURTHEST along
                // the line, whatever its node count.
                if (along > longestAlong) {
                    longestAlong = along;
                    longestAcross = vertical ? std::abs(node.x - runX0)
                                             : std::abs(node.z - runZ0);
                    longestRun = run;
                    longestTier = river.tier;
                    longestX = node.x;
                    longestZ = node.z;
                }
            } else {
                run = 0;
            }
        }
    }
    LOG_INFO("  rivers vs map lines: {} of {} nodes within 150 m of a line, "
             "longest run {} nodes, tier {} (last at {:.0f}, {:.0f}; ground "
             "there {:.1f} m, sea level {:.1f}); it spans {:.0f} m along "
             "the line for {:.0f} m across",
             nodesNear, nodesTotal, longestRun, longestTier, longestX,
             longestZ, view.height(longestX, longestZ), view.seaLevel(),
             longestAlong, longestAcross);
    ctx.longestX = longestX;
    ctx.longestZ = longestZ;
}

// --- shared by the river instruments ---------------------------------

// The course point nearest (x, z) within `reach` (interior points only:
// the perpendicular reads the neighbours), with the course's
// perpendicular there.
struct CoursePoint {
    bool found { false };
    const render::terraingen::RiverPoint* pt { nullptr };
    f32 px { 0.0f };
    f32 pz { 1.0f };
};
CoursePoint nearestCoursePoint(const game::MapView& view, f32 x, f32 z,
                               f32 reach) {
    CoursePoint out;
    f32 bestD2 = reach * reach;
    for (const auto& river : view.rivers) {
        for (size_t i = 1; i + 1 < river.points.size(); ++i) {
            const auto& pt = river.points[i];
            const f32 d2 = (pt.x - x) * (pt.x - x) + (pt.z - z) * (pt.z - z);
            if (d2 < bestD2) {
                bestD2 = d2;
                out.found = true;
                out.pt = &pt;
                const f32 dx = river.points[i + 1].x - river.points[i - 1].x;
                const f32 dz = river.points[i + 1].z - river.points[i - 1].z;
                const f32 len = glm::max(std::sqrt(dx * dx + dz * dz), 0.01f);
                out.px = -dz / len;
                out.pz = dx / len;
            }
        }
    }
    return out;
}

// A cut across a course at (x, z) along its perpendicular (px, pz):
// the published ground and the continent ground (stage 1, 16 m)
// against the water, -160..+160 m by 8 — whether the slot the water
// runs in was dug by the erosion or by the finalize.
void logCrossSection(const game::MapView& view,
                     const std::optional<render::terraingen::ContinentGround>& continent,
                     const char* label, f32 x, f32 z, f32 px, f32 pz,
                     f32 surface, f32 hw) {
    std::string line, cont;
    for (i32 d = -160; d <= 160; d += 8) {
        const f32 sx = x + px * static_cast<f32>(d);
        const f32 sz = z + pz * static_cast<f32>(d);
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%+.0f ", view.height(sx, sz) - surface);
        line += buf;
        f32 h = 0.0f;
        if (continent && continent->heightAt(sx, sz, h)) {
            std::snprintf(buf, sizeof(buf), "%+.0f ", h - surface);
        } else {
            std::snprintf(buf, sizeof(buf), "- ");
        }
        cont += buf;
    }
    LOG_INFO("    {} ({:.0f}, {:.0f}) hw {:.0f} water {:.1f}, -160..+160 m by "
             "8, published - water: {}",
             label, x, z, hw, surface, line);
    LOG_INFO("    {} ({:.0f}, {:.0f}) continent - water:      {}", label, x, z,
             cont);
}

// One cut across a course with a second wet run beside the ribbon's
// (reportRiverSections): the dry strip between them and the second run.
struct SplitCut {
    size_t river;
    const render::terraingen::RiverPoint* pt;
    f32 px, pz, hw;
    u32 tier;
    i32 half;    // the probe's half-extent (1 m samples)
    f32 gap;     // axis to the second channel, m
    f32 width;   // the dry strip, m
    f32 crest;   // the dry strip's top over the water, m
    f32 depth2;  // the second run's depth under the water, m
    f32 width2;  // the second run's wet width, m
    i32 secondK; // the second run's first sample (signed offset)
};

// The second channel of every split bed: its depth under the water,
// its wet width, whether it sits on the continent's thalweg (the
// lowest 16 m ground across the section) while the axis does not —
// the old valley floor beside a course moved off it; whether it lies
// under an accepted LAKE (the lake's shallow margin beside the course,
// not a channel of the course) or inside ANOTHER course's ribbon (a
// point of it within its half-width + 4 m: two courses side by side,
// not one course and its sheet), that course's water at another level
// (its nearest point's surface more than 0.5 m apart). The split beds
// the EYE sees: a bar standing >= 0.3 m over the water between the
// ribbon and a second channel >= 1 m deep and >= 6 m wide — the dev's
// "two parallel rivers"; the rest is a shelf at the waterline. Who
// owns a visible second channel: the nearest other course within 150
// m of it — a TRIBUTARY of this course (its tail within the junction
// reach of this course's points), another course, or none at all.
struct SecondChannelCensus {
    vector<f32> depth, width, depthF, crestF;
    u32 shelf { 0 }, bar { 0 }, onThalweg { 0 }, axisOnThalweg { 0 };
    u32 shelfF { 0 }, barF { 0 }, onThalwegF { 0 }, axisOnThalwegF { 0 };
    u32 withContinent { 0 }, withContinentF { 0 };
    u32 isLake { 0 }, isLakeF { 0 };
    u32 isCourse { 0 }, isCourseF { 0 };
    u32 courseLevel { 0 }, courseLevelF { 0 };
    u32 visible { 0 }, visibleF { 0 }, visibleCourse { 0 }, visibleCourseF { 0 };
    u32 visibleTrib { 0 }, visibleOther { 0 }, visibleNone { 0 };
    u32 visibleTribF { 0 }, visibleOtherF { 0 }, visibleNoneF { 0 };
    struct Visible {
        f32 x, z, surface, hw, gap, width, crest, depth2, width2;
        u32 tier;
        bool course, level;
        f32 nearDist, nearSurface; // the nearest other course
        u32 nearTier;
        i32 who; // 0 none, 1 a tributary of this course, 2 another course
    };
    vector<Visible> visibles;

    // Accounts one split cut; true when the second channel lies inside
    // another course's ribbon.
    bool account(const game::MapView& view,
                 const std::optional<render::terraingen::ContinentGround>& continent,
                 const SplitCut& s);
    void log(u32 split, u32 splitF); // sorts its samples
};

bool SecondChannelCensus::account(
    const game::MapView& view,
    const std::optional<render::terraingen::ContinentGround>& continent,
    const SplitCut& s) {
    const auto& pt = *s.pt;
    const bool fleuve = s.tier == 2;
    depth.push_back(s.depth2);
    width.push_back(s.width2);
    const f32 sx = pt.x + s.px * static_cast<f32>(s.secondK);
    const f32 sz = pt.z + s.pz * static_cast<f32>(s.secondK);
    const bool lake2 = render::terraingen::lakeCovering(view.lakes, sx, sz) != nullptr;
    isLake += lake2;
    isLakeF += lake2 && fleuve;
    bool secondCourse = false;
    f32 nearD2 = 1.0e30f;
    f32 nearSurface = pt.surface;
    for (size_t rj = 0; rj < view.rivers.size(); ++rj) {
        if (rj == s.river) {
            continue;
        }
        for (const auto& q : view.rivers[rj].points) {
            const f32 reach = q.halfWidth + 4.0f;
            const f32 qd2 = (q.x - sx) * (q.x - sx) + (q.z - sz) * (q.z - sz);
            if (qd2 <= reach * reach && qd2 < nearD2) {
                nearD2 = qd2;
                nearSurface = q.surface;
                secondCourse = true;
            }
        }
    }
    const bool secondLevel =
        secondCourse && std::abs(nearSurface - pt.surface) > 0.5f;
    isCourse += secondCourse;
    isCourseF += secondCourse && fleuve;
    courseLevel += secondLevel;
    courseLevelF += secondLevel && fleuve;
    if (s.crest >= 0.3f && s.depth2 >= 1.0f && s.width2 >= 6.0f) {
        ++visible;
        visibleF += fleuve;
        visibleCourse += secondCourse;
        visibleCourseF += secondCourse && fleuve;
        // The nearest other course to the second channel.
        f32 nd2 = 150.0f * 150.0f;
        size_t nearR = view.rivers.size();
        f32 nearSurf = 0.0f;
        u32 nearTier = 0;
        for (size_t rj = 0; rj < view.rivers.size(); ++rj) {
            if (rj == s.river) {
                continue;
            }
            for (const auto& q : view.rivers[rj].points) {
                const f32 qd2 = (q.x - sx) * (q.x - sx) + (q.z - sz) * (q.z - sz);
                if (qd2 < nd2) {
                    nd2 = qd2;
                    nearR = rj;
                    nearSurf = q.surface;
                    nearTier = q.tier;
                }
            }
        }
        i32 who = 0;
        if (nearR < view.rivers.size()) {
            who = 2;
            const auto& tail = view.rivers[nearR].points.back();
            for (const auto& q : view.rivers[s.river].points) {
                const f32 reach =
                    glm::max((tail.halfWidth + q.halfWidth) * 2.2f, 15.0f);
                const f32 td2 = (q.x - tail.x) * (q.x - tail.x) +
                                (q.z - tail.z) * (q.z - tail.z);
                if (td2 <= reach * reach) {
                    who = 1;
                    break;
                }
            }
        }
        visibleTrib += who == 1;
        visibleOther += who == 2;
        visibleNone += who == 0;
        visibleTribF += who == 1 && fleuve;
        visibleOtherF += who == 2 && fleuve;
        visibleNoneF += who == 0 && fleuve;
        if (visibles.size() < 40 && fleuve) {
            visibles.push_back({ pt.x, pt.z, pt.surface, s.hw, s.gap, s.width,
                                 s.crest, s.depth2, s.width2, s.tier,
                                 secondCourse, secondLevel, std::sqrt(nd2),
                                 nearSurf, nearTier, who });
        }
    }
    shelf += s.depth2 <= 2.0f;
    bar += s.crest <= 1.0f;
    if (fleuve) {
        depthF.push_back(s.depth2);
        crestF.push_back(s.crest);
        shelfF += s.depth2 <= 2.0f;
        barF += s.crest <= 1.0f;
    }
    if (continent) {
        // The continent's lowest ground across the probe.
        i32 lowK = 0;
        f32 low = 1.0e30f;
        bool any = false;
        for (i32 k = -s.half; k <= s.half; k += 2) {
            const f32 d = static_cast<f32>(k);
            f32 h = 0.0f;
            if (continent->heightAt(pt.x + s.px * d, pt.z + s.pz * d, h) &&
                h < low) {
                low = h;
                lowK = k;
                any = true;
            }
        }
        if (any) {
            ++withContinent;
            const bool secondAt = std::abs(lowK - s.secondK) <= 8;
            const bool axisAt = std::abs(lowK) <= 8;
            onThalweg += secondAt;
            axisOnThalweg += axisAt;
            if (fleuve) {
                ++withContinentF;
                onThalwegF += secondAt;
                axisOnThalwegF += axisAt;
            }
        }
    }
    return secondCourse;
}

void SecondChannelCensus::log(u32 split, u32 splitF) {
    LOG_INFO("  river sections, the second channel: depth under the water "
             "median {:.1f} / p90 {:.1f} m, wet width median {:.0f} m; a "
             "shelf (<= 2 m deep) {} of {}, behind a bar (crest <= 1 m) {}; "
             "on the continent's thalweg {} of {} (the axis on it {}); "
             "fleuves only: depth median {:.1f} m, crest median {:.1f} m, "
             "shelf {} of {}, bar {}, second on the thalweg {} of {} (axis "
             "{}); the second channel under an accepted lake {} ({} of the "
             "fleuves'), inside another course's ribbon {} ({} of the "
             "fleuves'), that course's water at another level {} ({})",
             median(depth), percentile(depth, 90), median(width), shelf, split,
             bar, onThalweg, withContinent, axisOnThalweg, median(depthF),
             median(crestF), shelfF, splitF, barF, onThalwegF, withContinentF,
             axisOnThalwegF, isLake, isLakeF, isCourse, isCourseF, courseLevel,
             courseLevelF);
    LOG_INFO("  river sections, the VISIBLE split beds (bar >= 0.3 m over the "
             "water, second channel >= 1 m deep and >= 6 m wide): {} ({} "
             "fleuves), another course's ribbon {} ({} of the fleuves'); the "
             "nearest other course within 150 m of the second channel: a "
             "tributary of this course {} ({}), another course {} ({}), none "
             "{} ({})",
             visible, visibleF, visibleCourse, visibleCourseF, visibleTrib,
             visibleTribF, visibleOther, visibleOtherF, visibleNone,
             visibleNoneF);
    for (const Visible& v : visibles) {
        char who[96];
        if (v.who == 0) {
            std::snprintf(who, sizeof(who), "no course within 150 m");
        } else {
            std::snprintf(who, sizeof(who),
                          "%s tier %u at %.0f m, its water %+.1f m",
                          v.who == 1 ? "a tributary" : "another course",
                          v.nearTier, v.nearDist, v.nearSurface - v.surface);
        }
        LOG_INFO("    visible split at ({:.0f}, {:.0f}) surf {:.1f} hw {:.1f}: "
                 "second channel {:.0f} m off, bar {:.0f} m wide at {:+.2f} m, "
                 "second {:.1f} m deep, {:.0f} m wet{}{} | {}",
                 v.x, v.z, v.surface, v.hw, v.gap, v.width, v.crest, v.depth2,
                 v.width2, v.course ? " — another course's ribbon" : "",
                 v.level ? " at another level" : "", who);
    }
}

// Who owns the water near the player (docs/PAYSAGE.md §1.5): the sim
// pins a course only from kPinHalfWidth of half-width AND while the
// bed stays within max(9, 1.5 hw) of the water; under the pin width
// the ribbon is a BROOK — the baked ribbon stays drawn inside the sim
// window (film relief only). A brook whose bed lies metres under its
// surface is a ribbon hanging in the air at close range; a brook that
// was a river a few points upstream is the steep narrowing at work.
struct BrookCensus {
    static constexpr f32 kPinHalfWidth = 4.0f; // sim default (pinRiverHalfWidth)
    static constexpr f32 kHangMin = 3.0f;      // bed this far under = hanging
    u32 count { 0 }, hang { 0 }, deep { 0 }, narrowed { 0 }, narrowedHang { 0 };
    u32 riverUnpinned { 0 }, riverDeep { 0 };
    vector<f32> hangM;
    vector<f32> hw;
    struct Hang {
        f32 x, z, surface, hw, lawHw, drop;
    };
    vector<Hang> hangs;

    void account(const game::MapView& view,
                 const render::terraingen::River& river, size_t i);
    void log(u32 sections); // sorts its samples
};

void BrookCensus::account(const game::MapView& view,
                          const render::terraingen::River& river, size_t i) {
    const auto& pt = river.points[i];
    const size_t count_ = river.points.size();
    const f32 halfWidth = pt.halfWidth;
    const f32 drop = pt.surface - view.height(pt.x, pt.z);
    if (halfWidth < kPinHalfWidth) {
        ++count;
        hw.push_back(halfWidth);
        f32 lawHw = halfWidth;
        for (size_t k = i >= 10 ? i - 10 : 0; k <= glm::min(i + 10, count_ - 1);
             ++k) {
            lawHw = glm::max(lawHw, river.points[k].halfWidth);
        }
        const bool fromRiver = lawHw >= kPinHalfWidth;
        narrowed += fromRiver ? 1 : 0;
        if (drop > kHangMin) {
            ++hang;
            hangM.push_back(drop);
            narrowedHang += fromRiver ? 1 : 0;
            deep += drop > 8.0f ? 1 : 0;
            if (hangs.size() < 6 && fromRiver && drop > 8.0f) {
                hangs.push_back({ pt.x, pt.z, pt.surface, halfWidth, lawHw, drop });
            }
        }
    } else if (drop > glm::max(9.0f, 1.5f * halfWidth)) {
        ++riverUnpinned;
        riverDeep += drop > 20.0f ? 1 : 0;
    }
}

void BrookCensus::log(u32 sections) {
    const auto pct = [&](u32 n) {
        return 100.0f * static_cast<f32>(n) / static_cast<f32>(sections);
    };
    LOG_INFO("  sim ownership (pin >= {:.0f} m hw, bed <= max(9, 1.5 hw) under): "
             "brooks {} cuts ({:.1f} %; hw median {:.1f} / p90 {:.1f} m), of "
             "which narrowed from a river (law hw >= pin within 10 pts) {} "
             "({:.1f} %); brook ribbons hanging "
             "> {:.0f} m over their bed {} ({:.1f} %; narrowed {}; > 8 m "
             "{}), hang median {:.1f} / p90 {:.1f} m; rivers too deep to "
             "pin {} ({:.1f} %; > 20 m {})",
             kPinHalfWidth, count, pct(count), median(hw), percentile(hw, 90),
             narrowed, pct(narrowed), kHangMin, hang, pct(hang), narrowedHang,
             deep, median(hangM), percentile(hangM, 90), riverUnpinned,
             pct(riverUnpinned), riverDeep);
    for (const Hang& h : hangs) {
        LOG_INFO("    hanging brook at ({:.0f}, {:.0f}) surf {:.1f}: hw {:.1f} "
                 "(law {:.1f}), bed {:.1f} m under",
                 h.x, h.z, h.surface, h.hw, h.lawHw, h.drop);
    }
}

// River sections: the published ground cut ACROSS every ribbon. A
// river reads as one channel when the water under its ribbon is one
// wet run; two wet runs with a thin dry strip between them (the groove
// the erosion dug beside the groove the carve dug) is a SPLIT bed. The
// deepest sample's lateral offset from the axis tells how far the
// course sits from its own thalweg; the banks at halfWidth + 30 m tell
// how incised the water runs. The second channels (SecondChannelCensus)
// and the sim's ownership (BrookCensus) read the same cuts.
void reportRiverSections(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& continent = ctx.continent();
    constexpr f32 kWetMargin = 0.2f;   // ground this far under the water
    constexpr f32 kSliverMax = 12.0f;  // dry strip still "thin"
    constexpr f32 kBankOut = 30.0f;    // bank probe beyond the ribbon
    u32 sections = 0, split = 0, sliver = 0, dryInRibbon = 0;
    u32 splitIn = 0, sliverIn = 0; // second channel starting INSIDE the ribbon
    u32 byTier[3] = {}, splitByTier[3] = {};
    vector<f32> offsets;   // |deepest - axis| / halfWidth
    vector<f32> sliverW;   // dry strip width (m) of split sections
    vector<f32> sliverH;   // dry strip crest above the water (m)
    vector<f32> gapM;      // axis-to-second-channel distance (m)
    vector<f32> bankLow;   // the lower bank at hw + 30 m, above water
    vector<f32> bankHigh;  // the higher bank
    vector<f32> ribbonDry; // % of the ribbon's width standing dry
    SecondChannelCensus second;
    BrookCensus brooks;
    struct Example {
        f32 x, z, surface, hw, gap, width, crest;
        u32 tier;
        bool course; // the second channel is another course's ribbon
    };
    vector<Example> examples;
    for (size_t ri = 0; ri < view.rivers.size(); ++ri) {
        const auto& river = view.rivers[ri];
        const size_t count = river.points.size();
        if (count < 9) {
            continue;
        }
        for (size_t i = 3; i + 3 < count; i += 2) {
            const auto& pt = river.points[i];
            if (render::terraingen::lakeCovering(view.lakes, pt.x, pt.z) ||
                pt.halfWidth < 0.5f) {
                continue;
            }
            if (pt.x < view.minX + 40.0f || pt.x > view.maxX - 40.0f ||
                pt.z < view.minZ + 40.0f || pt.z > view.maxZ - 40.0f) {
                continue;
            }
            const auto& fw = river.points[i + 1];
            const auto& bw = river.points[i - 1];
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = std::sqrt(dx * dx + dz * dz);
            if (len < 0.5f) {
                continue;
            }
            const f32 px = -dz / len;
            const f32 pz = dx / len;
            const f32 hw = pt.halfWidth;
            const f32 reach = glm::max(2.5f * hw, hw + 16.0f);
            // 1 m samples across; the ribbon is |d| <= hw.
            const i32 half = static_cast<i32>(std::ceil(reach));
            vector<u8> wet(static_cast<size_t>(2 * half + 1), 0);
            f32 deepest = 1.0e30f;
            f32 deepestD = 0.0f;
            u32 ribbonN = 0, ribbonDryN = 0;
            for (i32 k = -half; k <= half; ++k) {
                const f32 d = static_cast<f32>(k);
                const f32 g = view.height(pt.x + px * d, pt.z + pz * d);
                const bool w = g < pt.surface - kWetMargin;
                wet[static_cast<size_t>(k + half)] = w ? 1 : 0;
                if (g < deepest) {
                    deepest = g;
                    deepestD = d;
                }
                if (std::abs(d) <= hw) {
                    ++ribbonN;
                    ribbonDryN += w ? 0 : 1;
                }
            }
            ++sections;
            const u32 tier = glm::min(pt.tier, 2u);
            ++byTier[tier];
            brooks.account(view, river, i);
            offsets.push_back(std::abs(deepestD) / hw);
            if (ribbonN > 0) {
                ribbonDry.push_back(100.0f * static_cast<f32>(ribbonDryN) /
                                    static_cast<f32>(ribbonN));
                if (ribbonDryN > 0) {
                    ++dryInRibbon;
                }
            }
            const f32 gL = view.height(pt.x - px * (hw + kBankOut),
                                       pt.z - pz * (hw + kBankOut)) -
                           pt.surface;
            const f32 gR = view.height(pt.x + px * (hw + kBankOut),
                                       pt.z + pz * (hw + kBankOut)) -
                           pt.surface;
            bankLow.push_back(glm::min(gL, gR));
            bankHigh.push_back(glm::max(gL, gR));
            // Wet runs across: the axis run and the nearest other run.
            i32 axisK = 0;
            if (!wet[static_cast<size_t>(half)]) {
                // Axis dry: the nearest wet sample inside the ribbon
                // stands in for it.
                i32 best = half + 1;
                for (i32 k = -half; k <= half; ++k) {
                    if (wet[static_cast<size_t>(k + half)] &&
                        std::abs(k) <= static_cast<i32>(hw) + 1 &&
                        std::abs(k) < std::abs(best)) {
                        best = k;
                    }
                }
                if (best > half) {
                    continue; // no water under the ribbon at all
                }
                axisK = best;
            }
            i32 runLo = axisK, runHi = axisK;
            while (runLo > -half && wet[static_cast<size_t>(runLo - 1 + half)]) {
                --runLo;
            }
            while (runHi < half && wet[static_cast<size_t>(runHi + 1 + half)]) {
                ++runHi;
            }
            // The nearest other wet run on either side, its dry gap.
            f32 gap = 0.0f, width = 0.0f, crest = 0.0f;
            f32 depth2 = 0.0f, width2 = 0.0f;
            i32 secondK = 0;
            bool found = false;
            for (const i32 dir : { -1, 1 }) {
                i32 k = dir < 0 ? runLo - 1 : runHi + 1;
                i32 dry = 0;
                f32 top = -1.0e30f;
                while (k >= -half && k <= half &&
                       !wet[static_cast<size_t>(k + half)]) {
                    const f32 d = static_cast<f32>(k);
                    top = glm::max(top,
                                   view.height(pt.x + px * d, pt.z + pz * d) -
                                       pt.surface);
                    ++dry;
                    k += dir;
                }
                if (k < -half || k > half || dry == 0) {
                    continue; // reached the probe's end: one channel
                }
                // A second run must hold real water: 3 m+ wide.
                i32 w2 = 0;
                i32 kk = k;
                while (kk >= -half && kk <= half &&
                       wet[static_cast<size_t>(kk + half)]) {
                    ++w2;
                    kk += dir;
                }
                if (w2 < 3) {
                    continue;
                }
                f32 deep2 = 0.0f;
                for (i32 j = k; j != kk; j += dir) {
                    const f32 d = static_cast<f32>(j);
                    deep2 = glm::max(deep2, pt.surface - view.height(pt.x + px * d,
                                                                      pt.z + pz * d));
                }
                const f32 dryW = static_cast<f32>(dry);
                if (!found || dryW < width) {
                    found = true;
                    width = dryW;
                    crest = top;
                    secondK = k;
                    gap = std::abs(static_cast<f32>(secondK));
                    depth2 = deep2;
                    width2 = static_cast<f32>(w2);
                }
            }
            if (!found) {
                continue;
            }
            ++split;
            ++splitByTier[tier];
            gapM.push_back(gap);
            const SplitCut cut { ri,    &pt,   px,     pz,     hw,     tier,
                                 half,  gap,   width,  crest,  depth2, width2,
                                 secondK };
            const bool secondCourse = second.account(view, continent, cut);
            const bool inside = gap <= hw;
            splitIn += inside ? 1 : 0;
            if (width <= kSliverMax) {
                ++sliver;
                sliverIn += inside ? 1 : 0;
                sliverW.push_back(width);
                sliverH.push_back(crest);
                if (examples.size() < 6 && crest > 0.3f) {
                    examples.push_back({ pt.x, pt.z, pt.surface, hw, gap,
                                         width, crest, tier, secondCourse });
                }
            }
        }
    }
    if (sections == 0) {
        LOG_INFO("  river sections: none measurable");
        return;
    }
    const auto pct = [&](u32 n) {
        return 100.0f * static_cast<f32>(n) / static_cast<f32>(sections);
    };
    LOG_INFO("  river sections ({} cuts, r/R/F {}/{}/{}): split bed {} "
             "({:.1f} %; by tier {}/{}/{}; {} inside the ribbon), thin "
             "sliver (dry strip <= {:.0f} m) {} ({:.1f} %; {} inside the "
             "ribbon), width median {:.1f} m, crest above water median "
             "{:.2f} / p90 {:.2f} m, second channel at median {:.1f} m from "
             "the axis",
             sections, byTier[0], byTier[1], byTier[2], split, pct(split),
             splitByTier[0], splitByTier[1], splitByTier[2], splitIn,
             kSliverMax, sliver, pct(sliver), sliverIn, median(sliverW),
             median(sliverH), percentile(sliverH, 90), median(gapM));
    second.log(split, splitByTier[2]);
    LOG_INFO("  river sections: deepest sample off the axis median {:.2f} / "
             "p90 {:.2f} halfWidths; ribbon with dry ground {} ({:.1f} %), "
             "dry share of the ribbon median {:.0f} / p90 {:.0f} %; banks "
             "at hw + {:.0f} m above the water: lower median {:.1f} / p90 "
             "{:.1f} m, higher median {:.1f} / p90 {:.1f} m",
             median(offsets), percentile(offsets, 90), dryInRibbon,
             pct(dryInRibbon), median(ribbonDry), percentile(ribbonDry, 90),
             kBankOut, median(bankLow), percentile(bankLow, 90),
             median(bankHigh), percentile(bankHigh, 90));
    brooks.log(sections);
    for (const Example& e : examples) {
        LOG_INFO("    sliver: tier {} at ({:.0f}, {:.0f}) surf {:.1f} hw "
                 "{:.1f}: second channel {:.0f} m off, dry strip {:.0f} m "
                 "wide, crest +{:.2f} m{}",
                 e.tier, e.x, e.z, e.surface, e.hw, e.gap, e.width,
                 e.crest, e.course ? " — another course's ribbon" : "");
    }
    // Two transverse profiles for the eye.
    for (size_t n = 0; n < glm::min<size_t>(examples.size(), 2); ++n) {
        const Example& e = examples[n];
        const CoursePoint cp = nearestCoursePoint(view, e.x, e.z, 1.0e15f);
        logCrossSection(view, continent, "profile", e.x, e.z, cp.px, cp.pz,
                        e.surface, e.hw);
    }
}

// Along the two longest fleuves: water, published axis ground,
// continent axis ground and the lower bank, every ~250 m — the flats
// and falls of the profile against the floor they ride; then the
// longest run of flat water (< 0.1 m per point) with a bank over 20 m,
// every 3rd point (24 m) — what the slot the flat water runs in is made
// of.
void reportFleuveProfiles(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& continent = ctx.continent();
    vector<size_t> fleuves;
    for (size_t r = 0; r < view.rivers.size(); ++r) {
        const auto& river = view.rivers[r];
        if (river.points.size() > 40 && river.tier == 2) {
            fleuves.push_back(r);
        }
    }
    std::sort(fleuves.begin(), fleuves.end(), [&](size_t a, size_t b) {
        return view.rivers[a].points.size() > view.rivers[b].points.size();
    });
    for (size_t n = 0; n < glm::min<size_t>(fleuves.size(), 2); ++n) {
        const auto& river = view.rivers[fleuves[n]];
        std::string line;
        f32 arc = 0.0f, nextAt = 0.0f;
        for (size_t i = 1; i + 1 < river.points.size(); ++i) {
            const auto& pt = river.points[i];
            arc += std::hypot(pt.x - river.points[i - 1].x,
                              pt.z - river.points[i - 1].z);
            if (arc < nextAt) {
                continue;
            }
            nextAt += 250.0f;
            const f32 dx = river.points[i + 1].x - river.points[i - 1].x;
            const f32 dz = river.points[i + 1].z - river.points[i - 1].z;
            const f32 len = glm::max(std::sqrt(dx * dx + dz * dz), 0.01f);
            const f32 px = -dz / len;
            const f32 pz = dx / len;
            const f32 out = pt.halfWidth + 30.0f;
            const f32 bank = glm::min(
                view.height(pt.x - px * out, pt.z - pz * out),
                view.height(pt.x + px * out, pt.z + pz * out));
            f32 c = 0.0f;
            const bool hasC = continent && continent->heightAt(pt.x, pt.z, c);
            char buf[96];
            std::snprintf(buf, sizeof(buf), "[%.1fkm w%.0f g%+.0f c%s%.0f b%+.0f] ",
                          arc / 1000.0f, pt.surface,
                          view.height(pt.x, pt.z) - pt.surface,
                          hasC ? (c - pt.surface >= 0 ? "+" : "") : "?",
                          hasC ? c - pt.surface : 0.0f, bank - pt.surface);
            line += buf;
        }
        LOG_INFO("  fleuve {} ({} pts, hw {:.0f}-{:.0f} m) along: w water, "
                 "g axis ground - w, c continent - w, b lower bank - w: {}",
                 fleuves[n], river.points.size(),
                 river.points.front().halfWidth,
                 river.points.back().halfWidth, line);
        size_t bestA = 0, bestB = 0;
        size_t a = 0;
        for (size_t i = 1; i <= river.points.size(); ++i) {
            bool cont = i < river.points.size();
            if (cont) {
                const auto& p = river.points[i];
                const auto& q = river.points[i - 1];
                const f32 dx = p.x - q.x, dz = p.z - q.z;
                const f32 len = glm::max(std::hypot(dx, dz), 0.01f);
                const f32 out = p.halfWidth + 30.0f;
                const f32 bank = glm::min(
                    view.height(p.x + dz / len * out, p.z - dx / len * out),
                    view.height(p.x - dz / len * out, p.z + dx / len * out));
                cont = std::abs(q.surface - p.surface) < 0.1f &&
                       bank - p.surface > 20.0f;
            }
            if (!cont) {
                if (i - a > bestB - bestA) {
                    bestA = a;
                    bestB = i;
                }
                a = i;
            }
        }
        if (bestB > bestA + 6) {
            std::string zoom;
            for (size_t i = bestA; i < bestB; i += 3) {
                const auto& p = river.points[i];
                const size_t j = i + 1 < river.points.size() ? i + 1 : i;
                const size_t k = i > 0 ? i - 1 : i;
                const f32 dx = river.points[j].x - river.points[k].x;
                const f32 dz = river.points[j].z - river.points[k].z;
                const f32 len = glm::max(std::hypot(dx, dz), 0.01f);
                const f32 out = p.halfWidth + 30.0f;
                const f32 bank = glm::min(
                    view.height(p.x + dz / len * out, p.z - dx / len * out),
                    view.height(p.x - dz / len * out, p.z + dx / len * out));
                f32 c = 0.0f;
                const bool hasC = continent && continent->heightAt(p.x, p.z, c);
                const bool inLake =
                    render::terraingen::lakeCovering(view.lakes, p.x, p.z) != nullptr;
                char buf[96];
                std::snprintf(buf, sizeof(buf), "[w%.1f g%+.0f c%+.0f b%+.0f hw%.0f%s] ",
                              p.surface, view.height(p.x, p.z) - p.surface,
                              hasC ? c - p.surface : 0.0f, bank - p.surface,
                              p.halfWidth, inLake ? " L" : "");
                zoom += buf;
            }
            LOG_INFO("    flat-in-gorge run of {} pts from ({:.0f}, {:.0f}), "
                     "every 24 m: {}",
                     bestB - bestA, river.points[bestA].x,
                     river.points[bestA].z, zoom);
        }
    }
}

// Longitudinal: the water slope per ~48 m of course, length-weighted —
// whether the water visibly descends.
void reportRiverSlopes(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    f64 lenTotal = 0.0, lenFlat = 0.0, lenGentle = 0.0, lenSteep = 0.0;
    vector<f32> slopes;
    f64 dropTotal = 0.0;
    u32 courses = 0;
    for (const auto& river : view.rivers) {
        const size_t count = river.points.size();
        if (count < 8) {
            continue;
        }
        ++courses;
        dropTotal += river.points.front().surface - river.points.back().surface;
        for (size_t i = 0; i + 6 < count; i += 6) {
            f32 arc = 0.0f;
            for (size_t k = i + 1; k <= i + 6; ++k) {
                arc += std::hypot(river.points[k].x - river.points[k - 1].x,
                                  river.points[k].z - river.points[k - 1].z);
            }
            if (arc < 1.0f) {
                continue;
            }
            const f32 slope =
                (river.points[i].surface - river.points[i + 6].surface) / arc;
            slopes.push_back(100.0f * slope);
            lenTotal += arc;
            if (slope < 0.003f) {
                lenFlat += arc;
            } else if (slope < 0.02f) {
                lenGentle += arc;
            } else if (slope >= 0.08f) {
                lenSteep += arc;
            }
        }
    }
    if (lenTotal > 0.0) {
        LOG_INFO("  river slopes ({} courses, {:.1f} km, mean drop per "
                 "course {:.0f} m): flat < 0.3 % on {:.0f} % of the length, "
                 "gentle 0.3-2 % on {:.0f} %, steep >= 8 % on {:.0f} %; "
                 "slope median {:.2f} / p90 {:.2f} %",
                 courses, lenTotal / 1000.0,
                 courses ? dropTotal / courses : 0.0,
                 100.0 * lenFlat / lenTotal, 100.0 * lenGentle / lenTotal,
                 100.0 * lenSteep / lenTotal, median(slopes),
                 percentile(slopes, 90));
    }
}

// Buried runs: consecutive course points whose published axis ground
// stands > 2 m above the water (outside lakes), as RUNS. Each run is
// sorted into one family by what surrounds it:
//   groove  — a lower ground (< +2 m) within 60 m beside the axis:
//             the polyline rides a spur next to its real channel;
//   inherit — no groove and the continent ground is itself above
//             the water there: the map routed water through
//             terrain the continent never pierced;
//   fine    — no groove, continent at or under the water: the fine
//             stage (erosion, carve gate) raised the ground back.
void reportBuriedRuns(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& continent = ctx.continent();
    constexpr f32 kBuried = 2.0f;
    constexpr f32 kGrooveOut = 60.0f;
    constexpr f32 kBorder = 100.0f;
    struct Run {
        f32 x, z, len, worst, groove, cont;
        u32 tier, family; // 0 groove, 1 inherit, 2 fine
        bool border;
    };
    vector<Run> runs;
    f64 courseLen = 0.0, buriedLen = 0.0;
    f64 lenByTier[3] = {}, buriedByTier[3] = {};
    for (const auto& river : view.rivers) {
        const size_t count = river.points.size();
        if (count < 3) {
            continue;
        }
        const u32 tier = glm::min(static_cast<u32>(river.tier), 2u);
        vector<f32> excess(count, 0.0f);
        vector<f32> seg(count, 0.0f);
        vector<u8> flag(count, 0);
        for (size_t i = 0; i < count; ++i) {
            const auto& pt = river.points[i];
            excess[i] = view.height(pt.x, pt.z) - pt.surface;
            flag[i] = excess[i] > kBuried &&
                              !render::terraingen::lakeCovering(view.lakes, pt.x, pt.z)
                          ? 1
                          : 0;
            if (i > 0) {
                seg[i] = std::hypot(pt.x - river.points[i - 1].x,
                                    pt.z - river.points[i - 1].z);
                courseLen += seg[i];
                lenByTier[tier] += seg[i];
            }
        }
        size_t i = 0;
        while (i < count) {
            if (!flag[i]) {
                ++i;
                continue;
            }
            size_t j = i;
            f32 len = 0.0f, worst = excess[i];
            size_t worstAt = i;
            while (j + 1 < count && flag[j + 1]) {
                ++j;
                len += seg[j];
                if (excess[j] > worst) {
                    worst = excess[j];
                    worstAt = j;
                }
            }
            buriedLen += len;
            buriedByTier[tier] += len;
            // Groove probe at the deepest burial, across the course.
            const auto& pt = river.points[worstAt];
            const size_t fwI = worstAt + 1 < count ? worstAt + 1 : worstAt;
            const size_t bwI = worstAt > 0 ? worstAt - 1 : worstAt;
            const f32 dx = river.points[fwI].x - river.points[bwI].x;
            const f32 dz = river.points[fwI].z - river.points[bwI].z;
            const f32 dl = glm::max(std::hypot(dx, dz), 0.01f);
            const f32 px = -dz / dl;
            const f32 pz = dx / dl;
            f32 groove = 1.0e30f;
            for (f32 d = 4.0f; d <= pt.halfWidth + kGrooveOut; d += 4.0f) {
                groove = glm::min(groove,
                                  view.height(pt.x + px * d, pt.z + pz * d) -
                                      pt.surface);
                groove = glm::min(groove,
                                  view.height(pt.x - px * d, pt.z - pz * d) -
                                      pt.surface);
            }
            f32 c = 0.0f;
            const bool hasC = continent && continent->heightAt(pt.x, pt.z, c);
            const f32 cont = hasC ? c - pt.surface : -1.0e30f;
            const u32 family = groove < kBuried ? 0u
                               : cont > kBuried  ? 1u
                                                 : 2u;
            const bool border =
                pt.x < view.minX + kBorder || pt.x > view.maxX - kBorder ||
                pt.z < view.minZ + kBorder || pt.z > view.maxZ - kBorder;
            runs.push_back({ pt.x, pt.z, len, worst, groove, cont, tier,
                             family, border });
            i = j + 1;
        }
    }
    if (runs.empty() || courseLen <= 0.0) {
        return;
    }
    u32 byFamily[3] = {}, byFamilyBorder[3] = {};
    f64 lenByFamily[3] = {};
    vector<f32> lens, worsts;
    u32 shortRuns = 0, deepRuns = 0, shallowRuns = 0;
    for (const Run& r : runs) {
        ++byFamily[r.family];
        lenByFamily[r.family] += r.len;
        byFamilyBorder[r.family] += r.border ? 1 : 0;
        lens.push_back(r.len);
        worsts.push_back(r.worst);
        shortRuns += r.len <= 160.0f && r.worst <= 32.0f ? 1 : 0;
        shallowRuns += r.worst <= 8.0f ? 1 : 0;
        deepRuns += r.worst > 32.0f ? 1 : 0;
    }
    const auto pctLen = [](f64 part, f64 whole) {
        return whole > 0.0 ? 100.0 * part / whole : 0.0;
    };
    LOG_INFO("  buried runs (axis ground > {:.0f} m over the water, "
             "outside lakes): {} runs, {:.1f} of {:.1f} km ({:.1f} %; by "
             "tier r/R/F {:.1f}/{:.1f}/{:.1f} %), length median {:.0f} / "
             "p90 {:.0f} m, burial median {:.1f} / p90 {:.1f} m; saddle-"
             "sized (<= 160 m, <= 32 m) {}, shallow <= 8 m {}, deep > 32 "
             "m {}",
             kBuried, runs.size(), buriedLen / 1000.0, courseLen / 1000.0,
             pctLen(buriedLen, courseLen),
             pctLen(buriedByTier[0], lenByTier[0]),
             pctLen(buriedByTier[1], lenByTier[1]),
             pctLen(buriedByTier[2], lenByTier[2]), median(lens),
             percentile(lens, 90), median(worsts),
             percentile(worsts, 90), shortRuns, shallowRuns, deepRuns);
    LOG_INFO("  buried runs by family: groove beside (< {:.0f} m within "
             "{:.0f} m) {} runs {:.1f} km ({} at a map line), continent "
             "above the water too {} runs {:.1f} km ({} at a line), fine "
             "stage only {} runs {:.1f} km ({} at a line)",
             kBuried, kGrooveOut, byFamily[0], lenByFamily[0] / 1000.0,
             byFamilyBorder[0], byFamily[1], lenByFamily[1] / 1000.0,
             byFamilyBorder[1], byFamily[2], lenByFamily[2] / 1000.0,
             byFamilyBorder[2]);
    std::sort(runs.begin(), runs.end(), [](const Run& a, const Run& b) {
        return a.len > b.len;
    });
    for (size_t n = 0; n < glm::min<size_t>(runs.size(), 8); ++n) {
        const Run& r = runs[n];
        LOG_INFO("    buried run tier {} at ({:.0f}, {:.0f}): {:.0f} m "
                 "long, burial {:.0f} m, groove beside {:+.0f} m, "
                 "continent {:+.0f} m, {}{}",
                 r.tier, r.x, r.z, r.len, r.worst,
                 r.groove < 1.0e29f ? r.groove : 0.0f,
                 r.cont > -1.0e29f ? r.cont : 0.0f,
                 r.family == 0 ? "groove" : r.family == 1 ? "inherit" : "fine",
                 r.border ? ", at a map line" : "");
    }
}

// The MASTER network's own courses (128 m, routed on the border-SHAPED
// surface): if a master course hugs the line, the imprint carves it
// there whatever the bake does afterwards. Then each fleuve course
// touching the map: where it rises, where it ends, whether the routing
// reached the sea or the super-cell rim.
void reportMasterCourses(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& master = ctx.masterNear();
    u32 mTotal = 0, mNear = 0, mRun = 0;
    f32 mX = 0.0f, mZ = 0.0f;
    for (const auto& river : master) {
        u32 run = 0;
        for (const auto& node : river.nodes) {
            ++mTotal;
            if (mapLineDistance(view, node.x, node.z) < 150.0f) {
                ++mNear;
                if (++run > mRun) {
                    mRun = run;
                    mX = node.x;
                    mZ = node.z;
                }
            } else {
                run = 0;
            }
        }
    }
    LOG_INFO("  master courses vs map lines: {} courses, {} of {} nodes "
             "within 150 m of a line, longest run {} nodes (last at "
             "{:.0f}, {:.0f})",
             master.size(), mNear, mTotal, mRun, mX, mZ);
    // The master bed the imprint stamps (reprofileMasterCourse): how
    // much of it is flood-flat and how deep the bowls under it are —
    // the stage-1 side of the "rivers have no slope" question (the
    // imprint's bed floats over the bowls; the pierce drains them).
    {
        u32 nodes = 0, lakeNodes = 0, bowlNodes = 0;
        vector<f32> depths;
        f64 lenAll = 0.0, flatBed = 0.0, steepBed = 0.0;
        for (const auto& river : master) {
            if (river.nodes.size() < 3) {
                continue;
            }
            const auto bed = render::terraingen::reprofileMasterCourse(
                river, ctx.params.imprint, ctx.params.macro.seaLevel);
            for (size_t k = 0; k < river.nodes.size(); ++k) {
                ++nodes;
                lakeNodes += (river.nodes[k].flags &
                              render::terraingen::kMasterNodeLake) != 0
                                 ? 1
                                 : 0;
                bowlNodes += river.nodes[k].depth >
                                     ctx.params.imprint.bedDepth + 1.0f
                                 ? 1
                                 : 0;
                depths.push_back(river.nodes[k].depth);
                if (k + 1 < river.nodes.size()) {
                    const f32 run = glm::max(bed.arc[k + 1] - bed.arc[k], 1.0f);
                    const f32 sB = (bed.surface[k] - bed.surface[k + 1]) / run;
                    lenAll += run;
                    flatBed += sB < 0.003f ? run : 0.0f;
                    steepBed += sB >= 0.08f ? run : 0.0f;
                }
            }
        }
        const f64 L = glm::max(lenAll, 1.0);
        LOG_INFO("  master bed profiles: {} nodes ({} lake nodes, {} in a bowl "
                 "deeper than the bed; bowl depth median {:.0f} / p90 {:.0f} "
                 "/ max {:.0f} m), {:.1f} km; imprinted bed flat < 0.3 % on "
                 "{:.0f} %, steep >= 8 % on {:.0f} %",
                 nodes, lakeNodes, bowlNodes, median(depths),
                 percentile(depths, 90),
                 depths.empty() ? 0.0f
                                : *std::max_element(depths.begin(), depths.end()),
                 lenAll / 1000.0, 100.0 * flatBed / L, 100.0 * steepBed / L);
    }
    for (const auto& river : master) {
        if (river.nodes.empty()) {
            continue;
        }
        const auto& first = river.nodes.front();
        const auto& lastNode = river.nodes.back();
        f32 length = 0.0f;
        for (size_t k = 1; k < river.nodes.size(); ++k) {
            length += std::hypot(river.nodes[k].x - river.nodes[k - 1].x,
                                 river.nodes[k].z - river.nodes[k - 1].z);
        }
        // A course that stops on another course's node is a
        // tributary (the tracer breaks at the confluence).
        bool joins = false;
        for (const auto& other : master) {
            if (&other == &river) {
                continue;
            }
            for (const auto& node : other.nodes) {
                if (node.x == lastNode.x && node.z == lastNode.z) {
                    joins = true;
                    break;
                }
            }
            if (joins) {
                break;
            }
        }
        LOG_INFO("    fleuve: {} nodes, {:.1f} km, from ({:.0f}, {:.0f}) "
                 "surface {:.0f} m to ({:.0f}, {:.0f}) surface {:.0f} m, "
                 "area {:.0f} km2, {}",
                 river.nodes.size(), length / 1000.0f, first.x, first.z,
                 first.surface, lastNode.x, lastNode.z, lastNode.surface,
                 lastNode.area / 1.0e6f,
                 river.reachesSea ? "reaches the sea"
                 : joins          ? "joins another course"
                                  : "ends at the routing rim");
    }
}

// The ground ACROSS the line at the longest run (32 m steps,
// -400..400 m): is the run in a trough, on a crest, at a rim? Then the
// same transect on the ANALYTIC and its components: which layer digs
// the trough.
void reportGroundAcrossLine(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto& cp = ctx.cp;
    const auto& ctl = ctx.controls;
    const f32 longestX = ctx.longestX;
    const f32 longestZ = ctx.longestZ;
    const bool vertical =
        std::abs(longestX - view.minX) < 150.0f ||
        std::abs(longestX - view.maxX) < 150.0f;
    const f32 line = vertical
                         ? (std::abs(longestX - view.minX) < 150.0f
                                ? view.minX
                                : view.maxX)
                         : (std::abs(longestZ - view.minZ) < 150.0f
                                ? view.minZ
                                : view.maxZ);
    str profile;
    for (f32 d = -400.0f; d <= 400.0f; d += 32.0f) {
        const f32 x = vertical ? line + d : longestX;
        const f32 z = vertical ? longestZ : line + d;
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%.0f ", view.height(x, z));
        profile += buf;
    }
    LOG_INFO("  ground across the line at the run ({} line {:.0f}, "
             "-400..+400 m by 32): {}",
             vertical ? "vertical" : "horizontal", line, profile);
    str an, base, plateau, basin, bed, storey;
    for (f32 d = -400.0f; d <= 400.0f; d += 32.0f) {
        const f32 x = vertical ? line + d : longestX;
        const f32 z = vertical ? longestZ : line + d;
        char buf[20];
        std::snprintf(buf, sizeof(buf), "%.0f ",
                      render::terraingen::macroHeightAnalytic(
                          ctl, ctx.params.macro, x, z));
        an += buf;
        const render::terraingen::ControlSample cs = ctl.at(x, z);
        std::snprintf(buf, sizeof(buf), "%.0f ", cs.base);
        base += buf;
        std::snprintf(buf, sizeof(buf), "%.0f ", cs.plateau);
        plateau += buf;
        std::snprintf(buf, sizeof(buf), "%.0f ", cs.basinDepth);
        basin += buf;
        std::snprintf(buf, sizeof(buf), "%.0f ", cs.bedDepth);
        bed += buf;
        const render::terraingen::ZoneSample zs =
            render::terraingen::zoneSampleAt(cp.world, cp.zones, x, z);
        std::snprintf(buf, sizeof(buf), "%.0f ", zs.storeyHeight);
        storey += buf;
    }
    LOG_INFO("  analytic: {}", an);
    if (ctx.params.continent.enabled) {
        const auto& continent = ctx.continent();
        str cont;
        for (f32 d = -400.0f; d <= 400.0f; d += 32.0f) {
            const f32 x = vertical ? line + d : longestX;
            const f32 z = vertical ? longestZ : line + d;
            f32 h = 0.0f;
            char buf[20];
            if (continent && continent->heightAt(x, z, h)) {
                std::snprintf(buf, sizeof(buf), "%.0f ", h);
            } else {
                std::snprintf(buf, sizeof(buf), "- ");
            }
            cont += buf;
        }
        LOG_INFO("  continent ground: {}", cont);
    }
    LOG_INFO("  base: {}", base);
    LOG_INFO("  plateau (POI lift): {}", plateau);
    LOG_INFO("  basinDepth: {}", basin);
    LOG_INFO("  bedDepth: {}", bed);
    LOG_INFO("  zone storey: {}", storey);
}

// The four border lines' resolved styles (a Sea arm IS a water channel
// along the line).
void reportBorderLines(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const TileBakeParams& params = ctx.params;
    const auto& controls = ctx.controls;
    const i32 mapX = ctx.mapX;
    const i32 mapZ = ctx.mapZ;
    render::terraingen::MapGridSpec grid;
    grid.valid = true;
    grid.seed = params.worldSeed;
    grid.mapSize = view.mapSize;
    grid.seaLevel = params.macro.seaLevel;
    const auto styleName = [](render::terraingen::MapEdgeStyle st) {
        switch (st) {
        case render::terraingen::MapEdgeStyle::Sea: return "Sea";
        case render::terraingen::MapEdgeStyle::Ridges: return "Ridges";
        default: return "Open";
        }
    };
    LOG_INFO("  border lines: west {} | east {} | south {} | north {}",
             styleName(render::terraingen::mapBorderStyleResolved(
                 controls, params.macro, grid, mapX, mapZ, true)),
             styleName(render::terraingen::mapBorderStyleResolved(
                 controls, params.macro, grid, mapX + 1, mapZ, true)),
             styleName(render::terraingen::mapBorderStyleResolved(
                 controls, params.macro, grid, mapZ, mapX, false)),
             styleName(render::terraingen::mapBorderStyleResolved(
                 controls, params.macro, grid, mapZ + 1, mapX, false)));
}

// One line of history per run.
void appendHistoryLine(const ReportContext& ctx) {
    const Census& c = ctx.census;
    std::ofstream log { ctx.cacheDir / "landscape-report.log",
                        std::ios::app };
    if (log) {
        const std::time_t now = std::time(nullptr);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M",
                      std::localtime(&now));
        log << stamp << " map " << ctx.mapX << "," << ctx.mapZ << " key "
            << std::hex << ctx.key << std::dec << " | spawn slope "
            << c.meanSlopeSpawn << " % >30 " << c.steep30 << " % >45 "
            << c.steep45 << " % walls/km " << c.wallsPerKm << " relief250 "
            << c.relief250Spawn << " rise95 " << c.rise100p95 << " high "
            << c.highGroundSpawn << " % | map relief250 " << c.relief250Map
            << " high " << c.highGroundMap << " % lakes " << c.lakes
            << " rivers " << c.rivers << " | poi grand " << c.seeGrand
            << " % moyen " << c.seeMoyen << " % both " << c.seeBoth
            << " %\n";
    }
}

// The terrain mesh the game draws, at one LOD, at (x, z): the chunk
// mesher's vertices (multiples of `spacing`, meshHeight = the min over
// the flow-gated support at coarse LODs) and its triangulation (the
// i00-i11 diagonal). Vertices are memoised per LOD: a census touches
// each one many times.
struct LodMesh {
    const render::TerrainParams& tp;
    f32 spacing;
    std::unordered_map<u64, f32> vertices;

    f32 vertex(i64 ix, i64 iz) {
        const u64 key = (static_cast<u64>(static_cast<u32>(ix)) << 32) |
                        static_cast<u64>(static_cast<u32>(iz));
        const auto it = vertices.find(key);
        if (it != vertices.end()) {
            return it->second;
        }
        const f32 h = render::terrain::meshHeight(
            tp, static_cast<f32>(ix) * spacing, static_cast<f32>(iz) * spacing,
            spacing);
        vertices.emplace(key, h);
        return h;
    }
    f32 at(f32 x, f32 z) {
        const f32 fx = std::floor(x / spacing);
        const f32 fz = std::floor(z / spacing);
        const auto ix = static_cast<i64>(fx);
        const auto iz = static_cast<i64>(fz);
        const f32 tx = x / spacing - fx;
        const f32 tz = z / spacing - fz;
        const f32 h00 = vertex(ix, iz);
        const f32 h11 = vertex(ix + 1, iz + 1);
        if (tz >= tx) { // triangle i00, i01, i11
            const f32 h01 = vertex(ix, iz + 1);
            return h00 + (h11 - h01) * tx + (h01 - h00) * tz;
        }
        const f32 h10 = vertex(ix + 1, iz); // triangle i00, i11, i10
        return h00 + (h10 - h00) * tx + (h11 - h10) * tz;
    }
};

// The drawn mesh against the water, LOD by LOD: a coarse LOD bridges
// a bed narrower than its spacing shut and the ground then stands
// above the ribbon (the dev's "sol low poly au-dessus de la rivière").
// Same cuts as the river sections; per LOD the cuts whose axis the
// mesh covers and the share of the ribbon's width it covers.
void reportLodMeshVsWater(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto underLake = [&](f32 x, f32 z) {
        return render::terraingen::lakeCovering(view.lakes, x, z) != nullptr;
    };
    constexpr f32 kWetMargin = 0.2f;
    constexpr u32 kLods = render::TerrainSystem::kLodCount;
    vector<LodMesh> meshes;
    for (u32 lod = 0; lod < kLods; ++lod) {
        meshes.push_back({ view.tp,
                           render::TerrainSystem::kChunkSize /
                               static_cast<f32>(render::TerrainSystem::lodQuads(lod)) });
    }
    u32 cuts = 0;
    u32 axisOver[kLods] = {}, axisOverTier[kLods][3] = {};
    u32 byTier[3] = {};
    u64 ribbonN = 0, ribbonOver[kLods] = {};
    // Where the published ground itself stands over the water at the
    // axis: a carve residue (under 1 m), a terrace, or a buried stretch.
    u32 dryAxisBand[4] = {}; // < 1 m, 1-5 m, 5-20 m, > 20 m
    for (const auto& river : view.rivers) {
        const size_t count = river.points.size();
        if (count < 9) {
            continue;
        }
        for (size_t i = 3; i + 3 < count; i += 2) {
            const auto& pt = river.points[i];
            if (underLake(pt.x, pt.z) || pt.halfWidth < 0.5f ||
                !view.inside(pt.x, pt.z, 40.0f)) {
                continue;
            }
            const auto& fw = river.points[i + 1];
            const auto& bw = river.points[i - 1];
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = std::sqrt(dx * dx + dz * dz);
            if (len < 0.5f) {
                continue;
            }
            const f32 px = -dz / len;
            const f32 pz = dx / len;
            const u32 tier = glm::min(pt.tier, 2u);
            ++cuts;
            ++byTier[tier];
            const i32 half = static_cast<i32>(pt.halfWidth);
            const f32 axisUp = view.height(pt.x, pt.z) - pt.surface;
            if (axisUp >= -kWetMargin) {
                ++dryAxisBand[axisUp < 1.0f ? 0 : axisUp < 5.0f ? 1
                                            : axisUp < 20.0f ? 2 : 3];
            }
            for (u32 lod = 0; lod < kLods; ++lod) {
                bool over = false;
                for (i32 k = -half; k <= half; ++k) {
                    const f32 d = static_cast<f32>(k);
                    const f32 m = meshes[lod].at(pt.x + px * d, pt.z + pz * d);
                    const bool above = m >= pt.surface - kWetMargin;
                    if (lod == 0) {
                        ++ribbonN;
                    }
                    ribbonOver[lod] += above ? 1 : 0;
                    over = over || (k == 0 && above);
                }
                if (over) {
                    ++axisOver[lod];
                    ++axisOverTier[lod][tier];
                }
            }
        }
    }
    if (cuts == 0) {
        return;
    }
    LOG_INFO("  lod mesh vs water: published ground over the water at the "
             "axis: < 1 m {}, 1-5 m {}, 5-20 m {}, > 20 m {} of {} cuts",
             dryAxisBand[0], dryAxisBand[1], dryAxisBand[2], dryAxisBand[3],
             cuts);
    for (u32 lod = 0; lod < kLods; ++lod) {
        LOG_INFO("  lod mesh vs water: LOD{} ({:.0f} m): mesh above the "
                 "water at the axis {} / {} cuts ({:.1f} %; r/R/F {}/{}/{} "
                 "of {}/{}/{}), {:.1f} % of the ribbon's width",
                 lod, meshes[lod].spacing, axisOver[lod], cuts,
                 100.0f * static_cast<f32>(axisOver[lod]) /
                     static_cast<f32>(cuts),
                 axisOverTier[lod][0], axisOverTier[lod][1],
                 axisOverTier[lod][2], byTier[0], byTier[1], byTier[2],
                 100.0 * static_cast<f64>(ribbonOver[lod]) /
                     static_cast<f64>(glm::max<u64>(ribbonN, 1)));
    }
    // Lake sheets: the floor is carved lakeDepthCoef m per m from the
    // shore, so near the rim it lies within a few dm of the sheet — a
    // coarse LOD drawn between a bank vertex and a rim vertex crosses
    // the sheet well inside the lake. Per LOD, the share of the lakes'
    // cells (their 8 m masks) the mesh covers.
    u64 lakeCells = 0, lakeOver[kLods] = {}, lakeDry = 0;
    for (const auto& lake : view.lakes) {
        if (lake.mask.empty()) {
            continue;
        }
        for (u32 mz = 0; mz < lake.maskHeight; ++mz) {
            for (u32 mx = 0; mx < lake.maskWidth; ++mx) {
                if (!lake.mask[static_cast<size_t>(mz) * lake.maskWidth + mx]) {
                    continue;
                }
                const f32 x = lake.minX + (static_cast<f32>(mx) + 0.5f) * lake.maskTexel;
                const f32 z = lake.minZ + (static_cast<f32>(mz) + 0.5f) * lake.maskTexel;
                if (!view.inside(x, z, 40.0f)) {
                    continue;
                }
                ++lakeCells;
                lakeDry += view.height(x, z) >= lake.level - kWetMargin ? 1 : 0;
                for (u32 lod = 0; lod < kLods; ++lod) {
                    lakeOver[lod] +=
                        meshes[lod].at(x, z) >= lake.level - kWetMargin ? 1 : 0;
                }
            }
        }
    }
    if (lakeCells > 0) {
        std::string line;
        for (u32 lod = 0; lod < kLods; ++lod) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), " LOD%u %.1f %%", lod,
                          100.0 * static_cast<f64>(lakeOver[lod]) /
                              static_cast<f64>(lakeCells));
            line += buf;
        }
        LOG_INFO("  lod mesh vs water: lake cells ({} of {} lakes) with the "
                 "mesh above the sheet: ground {:.1f} %,{}",
                 lakeCells, view.lakes.size(),
                 100.0 * static_cast<f64>(lakeDry) / static_cast<f64>(lakeCells),
                 line);
    }
}

// The far water the game draws past the resident map (cached .twb
// of the neighbours, master fleuves beyond) against the ground the
// FarTerrain shows (sandboxFallbackHeight: the neighbours' overviews,
// then the continent): nodes hanging in the air or buried, with the
// master ribbons routed as they are and seated on that ground.
void reportFarWater(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    if (!view.sandbox) {
        return;
    }
    render::terraingen::ProceduralControlParams cp = ctx.params.controls;
    cp.seed = ctx.params.worldSeed;
    render::terraingen::MasterNetworkParams net = ctx.params.network;
    net.seaLevel = ctx.params.macro.seaLevel;
    net.mapGrid = view.sandbox->grid;
    constexpr f32 kPinHalfWidth = 4.0f; // the sim's pin (WaterSimControl)
    const auto census = [&](const render::SandboxTerrain* seatOn,
                            const char* label) {
        const auto set = game::collectFarWater(
            ctx.cacheDir, ctx.mapX, ctx.mapZ, ctx.params.tileSize, cp,
            ctx.params.macro, net, view.sandbox->grid,
            ctx.params.hydrology.widthLaw(), kPinHalfWidth,
            ctx.params.macro.seaLevel, view.centreX(), view.centreZ(),
            1.5f * view.mapSize, seatOn);
        vector<f32> master, baked;
        for (const auto& ribbon : set.ribbons) {
            for (const auto& n : ribbon.nodes) {
                const f32 d = n.surface -
                              render::sandboxFallbackHeight(*view.sandbox,
                                                            n.x, n.z);
                (ribbon.master ? master : baked).push_back(d);
            }
        }
        const auto line = [&](vector<f32>& v, const char* where) {
            if (v.empty()) {
                LOG_INFO("  far water ({}): {} none", label, where);
                return;
            }
            u32 air = 0, buried = 0;
            vector<f32> absd;
            for (const f32 d : v) {
                air += d > 2.0f ? 1 : 0;
                buried += d < -2.0f ? 1 : 0;
                absd.push_back(std::abs(d));
            }
            const f32 n = static_cast<f32>(v.size());
            LOG_INFO("  far water ({}): {} {} nodes: in the air > 2 m "
                     "{:.1f} %, buried < -2 m {:.1f} %, surface - horizon "
                     "ground median {:+.1f} / p90 {:+.1f} m, |d| p90 {:.1f} m",
                     label, where, v.size(), 100.0f * air / n,
                     100.0f * buried / n, median(v), percentile(v, 90),
                     percentile(absd, 90));
        };
        line(master, "master courses past the baked maps,");
        line(baked, "baked ribbons of this map and its neighbours,");
        LOG_INFO("  far water ({}): {} ribbons, {} lakes", label,
                 set.ribbons.size(), set.lakes.size());
    };
    census(nullptr, "routed");
    census(view.sandbox.get(), "seated");
}

// Parallel fleuves: every pair of tier-2 courses running within 150 m
// of each other over 200 m or more — the drainage each carries at the
// matched points (a tributary carries its own small catchment, a
// DUPLICATE carries the receiver's), the level gap, and whether both
// lie on a master trace (the promotion matched both to the same
// course). Plus every tier-2 course against the master traces.
void reportParallelFleuves(const ReportContext& ctx) {
    const game::MapView& view = *ctx.view;
    const auto masterDist = [&](f32 x, f32 z) {
        return masterNodeDistance(ctx, x, z);
    };
    vector<size_t> fleuves;
    for (size_t r = 0; r < view.rivers.size(); ++r) {
        for (const auto& p : view.rivers[r].points) {
            if (p.tier == 2) {
                fleuves.push_back(r);
                break;
            }
        }
    }
    // Every tier-2 course: its mouth area and its share on a master
    // trace (points within 150 m of a master node).
    u32 offTrace = 0;
    std::string offList;
    for (const size_t r : fleuves) {
        const auto& river = view.rivers[r];
        u32 n = 0, on = 0;
        for (const auto& p : river.points) {
            if (p.tier != 2) {
                continue;
            }
            ++n;
            on += masterDist(p.x, p.z) <= 150.0f;
        }
        if (n > 0 && on * 2 < n) {
            ++offTrace;
            if (offList.size() < 600) {
                char buf[96];
                std::snprintf(buf, sizeof(buf),
                              " | river %zu %u pts, %.0f km2, %.0f %% on a trace",
                              r, n, river.mouthArea / 1.0e6f,
                              100.0f * static_cast<f32>(on) / static_cast<f32>(n));
                offList += buf;
            }
        }
    }
    LOG_INFO("  fleuves vs the master traces: {} tier-2 courses, {} with "
             "less than half their fleuve points within 150 m of a master "
             "node{}",
             fleuves.size(), offTrace, offList);
    struct Pair {
        size_t a, b;
        u32 n;
        f32 len, gap, dLevel, areaA, areaB, onA, onB;
        f32 px, pz, qx, qz; // the first matched pair of points
        size_t ia, ib;      // their indices
    };
    vector<Pair> pairs;
    f64 kmParallel = 0.0;
    u32 sameWater = 0, bothOnTrace = 0;
    for (size_t ia = 0; ia < fleuves.size(); ++ia) {
        for (size_t ib = ia + 1; ib < fleuves.size(); ++ib) {
            const auto& A = view.rivers[fleuves[ia]];
            const auto& B = view.rivers[fleuves[ib]];
            Pair pr { fleuves[ia], fleuves[ib], 0, 0.0f, 0.0f, 0.0f,
                      0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0, 0 };
            vector<f32> areasA, areasB;
            for (size_t i = 1; i < A.points.size(); ++i) {
                const auto& p = A.points[i];
                if (p.tier != 2) {
                    continue;
                }
                f32 best = 150.0f * 150.0f;
                const render::terraingen::RiverPoint* q = nullptr;
                for (const auto& c : B.points) {
                    const f32 d2 = (c.x - p.x) * (c.x - p.x) + (c.z - p.z) * (c.z - p.z);
                    if (d2 < best) {
                        best = d2;
                        q = &c;
                    }
                }
                if (!q) {
                    continue;
                }
                if (pr.n == 0) {
                    pr.px = p.x;
                    pr.pz = p.z;
                    pr.qx = q->x;
                    pr.qz = q->z;
                    pr.ia = i;
                    pr.ib = static_cast<size_t>(q - B.points.data());
                }
                ++pr.n;
                pr.len += std::hypot(p.x - A.points[i - 1].x, p.z - A.points[i - 1].z);
                pr.gap += std::sqrt(best);
                pr.dLevel += std::abs(p.surface - q->surface);
                areasA.push_back(p.area);
                areasB.push_back(q->area);
                pr.onA += masterDist(p.x, p.z) <= 150.0f;
                pr.onB += masterDist(q->x, q->z) <= 150.0f;
            }
            if (pr.n < 25) {
                continue;
            }
            pr.gap /= static_cast<f32>(pr.n);
            pr.dLevel /= static_cast<f32>(pr.n);
            pr.onA = 100.0f * pr.onA / static_cast<f32>(pr.n);
            pr.onB = 100.0f * pr.onB / static_cast<f32>(pr.n);
            pr.areaA = median(areasA);
            pr.areaB = median(areasB);
            kmParallel += pr.len / 1000.0;
            const f32 lo = glm::min(pr.areaA, pr.areaB);
            const f32 hi = glm::max(pr.areaA, pr.areaB);
            sameWater += hi > 0.0f && lo >= 0.5f * hi;
            bothOnTrace += pr.onA >= 80.0f && pr.onB >= 80.0f;
            pairs.push_back(pr);
        }
    }
    std::sort(pairs.begin(), pairs.end(),
              [](const Pair& x, const Pair& y) { return x.len > y.len; });
    LOG_INFO("  parallel fleuves (tier-2 pairs within 150 m over >= 200 m): "
             "{} pairs, {:.1f} km; the same water twice (areas within x2) {}, "
             "both on a master trace {}",
             pairs.size(), kmParallel, sameWater, bothOnTrace);
    for (size_t k = 0; k < pairs.size() && k < 12; ++k) {
        const Pair& p = pairs[k];
        const auto& A = view.rivers[p.a];
        const auto& B = view.rivers[p.b];
        LOG_INFO("    rivers {} ({} pts, mouth {:.0f} km2) and {} ({} pts, "
                 "mouth {:.0f} km2): {:.0f} m side by side, gap {:.0f} m, "
                 "levels {:.1f} m apart; area at the matched points {:.1f} "
                 "vs {:.1f} km2; on a master trace {:.0f} % / {:.0f} %; "
                 "first match pt {} ({:.0f}, {:.0f}) vs pt {} ({:.0f}, "
                 "{:.0f}), {:.0f} m from a tile line",
                 p.a, A.points.size(), A.mouthArea / 1.0e6f, p.b,
                 B.points.size(), B.mouthArea / 1.0e6f, p.len, p.gap,
                 p.dLevel, p.areaA / 1.0e6f, p.areaB / 1.0e6f, p.onA, p.onB,
                 p.ia, p.px, p.pz, p.ib, p.qx, p.qz,
                 glm::min(std::abs(std::fmod(p.px, 4096.0f)),
                          std::abs(std::fmod(p.pz, 4096.0f))));
    }
}

// Thin necks: two reaches of ONE course within kNeckMax of each
// other, >= kLoopMin apart along the course, with the published ground
// between them standing >= kNeckRise over both waters — a hairpin
// around a blade (the dev's "mur de pierre fin entre les deux bras").
// Per neck: the thinnest pair, the ridge over the water (published and
// continent: born in the erosion or in the bake), its width at
// mid-height and under its top, the two arms' widths against the
// law's (the valley fit reads the blade as a valley wall and narrows
// the ribbon below the law), and whether both arms ride a master trace.
void reportThinNecks(const ReportContext& ctx) {
    constexpr f32 kNeckMax = 150.0f;
    constexpr f32 kLoopMin = 200.0f;
    constexpr f32 kNeckRise = 30.0f;
    constexpr f32 kStep = 2.0f;
    const game::MapView& view = *ctx.view;
    const auto& continent = ctx.continent();
    const auto& master = ctx.masterNear();
    const auto onTrace = [&](f32 x, f32 z) {
        return masterNodeDistance(ctx, x, z) <= 150.0f;
    };
    const auto law = ctx.params.hydrology.widthLaw();
    struct Neck {
        size_t r, i, j;
        f32 neck, loop, rise, riseCont, midWidth, topWidth;
        u32 tier;
    };
    vector<Neck> necks;
    u32 lowRidges = 0;
    for (size_t r = 0; r < view.rivers.size(); ++r) {
        const auto& pts = view.rivers[r].points;
        const size_t n = pts.size();
        if (n < 8) {
            continue;
        }
        vector<f32> s(n, 0.0f);
        for (size_t i = 1; i < n; ++i) {
            s[i] = s[i - 1] + std::hypot(pts[i].x - pts[i - 1].x,
                                         pts[i].z - pts[i - 1].z);
        }
        // Each i: its nearest j further than the loop minimum along the
        // course; consecutive matched i form one neck, kept at its
        // thinnest pair.
        bool open = false;
        Neck best {};
        const auto close = [&]() {
            if (!open) {
                return;
            }
            open = false;
            const auto& a = pts[best.i];
            const auto& b = pts[best.j];
            const f32 water = glm::max(a.surface, b.surface);
            const f32 dx = b.x - a.x;
            const f32 dz = b.z - a.z;
            const f32 len = glm::max(std::hypot(dx, dz), kStep);
            vector<f32> ridge;
            f32 riseCont = -1.0e9f;
            for (f32 d = 0.0f; d <= len; d += kStep) {
                const f32 x = a.x + dx * d / len;
                const f32 z = a.z + dz * d / len;
                ridge.push_back(view.height(x, z) - water);
                f32 h = 0.0f;
                if (continent && continent->heightAt(x, z, h)) {
                    riseCont = glm::max(riseCont, h - water);
                }
            }
            f32 rise = -1.0e9f;
            for (const f32 h : ridge) {
                rise = glm::max(rise, h);
            }
            if (rise < kNeckRise) {
                ++lowRidges;
                return;
            }
            u32 mid = 0, top = 0;
            for (const f32 h : ridge) {
                mid += h >= 0.5f * rise;
                top += h >= rise - 10.0f;
            }
            best.rise = rise;
            best.riseCont = riseCont;
            best.midWidth = static_cast<f32>(mid) * kStep;
            best.topWidth = static_cast<f32>(top) * kStep;
            best.tier = glm::max(a.tier, b.tier);
            necks.push_back(best);
        };
        for (size_t i = 0; i < n; ++i) {
            f32 bestD2 = kNeckMax * kNeckMax;
            size_t bj = n;
            for (size_t j = i + 1; j < n; ++j) {
                if (s[j] - s[i] < kLoopMin) {
                    continue;
                }
                const f32 d2 = (pts[j].x - pts[i].x) * (pts[j].x - pts[i].x) +
                               (pts[j].z - pts[i].z) * (pts[j].z - pts[i].z);
                if (d2 < bestD2) {
                    bestD2 = d2;
                    bj = j;
                }
            }
            if (bj == n) {
                close();
                continue;
            }
            const f32 d = std::sqrt(bestD2);
            if (!open || d < best.neck) {
                if (!open) {
                    best = Neck {};
                    best.r = r;
                    open = true;
                }
                best.i = i;
                best.j = bj;
                best.neck = d;
                best.loop = s[bj] - s[i];
            }
        }
        close();
    }
    std::sort(necks.begin(), necks.end(),
              [](const Neck& x, const Neck& y) { return x.rise > y.rise; });
    // The law read here from the point's area is a floor of the bake's
    // ribbon (the extraction's own width and the master match can be
    // wider): an arm under it was narrowed for sure.
    u32 tier2 = 0, born = 0, narrowed = 0;
    for (const Neck& k : necks) {
        tier2 += k.tier == 2;
        born += k.riseCont >= kNeckRise;
        const auto& a = view.rivers[k.r].points[k.i];
        const auto& b = view.rivers[k.r].points[k.j];
        const f32 lawA = render::terraingen::riverLawHalfWidth(law, a.area);
        const f32 lawB = render::terraingen::riverLawHalfWidth(law, b.area);
        narrowed += a.halfWidth < 0.9f * lawA || b.halfWidth < 0.9f * lawB;
    }
    LOG_INFO("  thin necks (one course back within {:.0f} m of itself after "
             ">= {:.0f} m, ground between >= {:.0f} m over both waters): {} "
             "({} on a tier-2 reach), {} already >= {:.0f} m in the continent, "
             "{} with an arm narrowed under the width law; {} loops with a "
             "lower ground between",
             kNeckMax, kLoopMin, kNeckRise, necks.size(), tier2, born,
             kNeckRise, narrowed, lowRidges);
    for (size_t k = 0; k < necks.size() && k < 12; ++k) {
        const Neck& x = necks[k];
        const auto& a = view.rivers[x.r].points[x.i];
        const auto& b = view.rivers[x.r].points[x.j];
        LOG_INFO("    river {} pts {}..{} at ({:.0f}, {:.0f}) tier {}: neck "
                 "{:.0f} m, loop {:.0f} m, waters {:.1f} / {:.1f}; ridge "
                 "+{:.0f} m (continent {:+.0f}), {:.0f} m wide at mid-height, "
                 "{:.0f} m under its top; arms hw {:.1f} / {:.1f} (law {:.1f} "
                 "/ {:.1f}); on a master trace {} / {}",
                 x.r, x.i, x.j, 0.5f * (a.x + b.x), 0.5f * (a.z + b.z), x.tier,
                 x.neck, x.loop, a.surface, b.surface, x.rise, x.riseCont,
                 x.midWidth, x.topWidth, a.halfWidth, b.halfWidth,
                 render::terraingen::riverLawHalfWidth(law, a.area),
                 render::terraingen::riverLawHalfWidth(law, b.area),
                 onTrace(a.x, a.z) ? "yes" : "no",
                 onTrace(b.x, b.z) ? "yes" : "no");
        const f32 mx = 0.5f * (a.x + b.x);
        const f32 mz = 0.5f * (a.z + b.z);
        std::string trace;
        for (size_t m = 0; m < master.size(); ++m) {
            const auto& course = master[m].nodes;
            for (size_t q = 0; q < course.size(); ++q) {
                const auto& node = course[q];
                if (std::hypot(node.x - mx, node.z - mz) > 200.0f) {
                    continue;
                }
                char buf[96];
                std::snprintf(buf, sizeof(buf),
                              " | course %zu node %zu (%.0f, %.0f) surf %.1f "
                              "q %.1f km2",
                              m, q, node.x, node.z, node.surface,
                              node.qArea / 1.0e6f);
                if (trace.size() < 900) {
                    trace += buf;
                }
            }
        }
        LOG_INFO("      master nodes within 200 m of the neck{}",
                 trace.empty() ? ": none" : trace);
    }
}

// --at x z: the ribbons near one point, their ground, flow gate and
// drawn mesh at every LOD, and a transverse cut — for a spot the dev
// names in game.
void reportZoom(const ReportContext& ctx) {
    if (!ctx.zoomAt) {
        return;
    }
    const game::MapView& view = *ctx.view;
    const Vec2 at = *ctx.zoomAt;
    constexpr u32 kLods = render::TerrainSystem::kLodCount;
    vector<LodMesh> meshes;
    for (u32 lod = 0; lod < kLods; ++lod) {
        meshes.push_back({ view.tp,
                           render::TerrainSystem::kChunkSize /
                               static_cast<f32>(render::TerrainSystem::lodQuads(lod)) });
    }
    const auto flowAt = [&](f32 x, f32 z) {
        const render::TerrainRegion* r =
            view.tp.base ? view.tp.base->regionAt(x, z) : nullptr;
        return r ? render::terrain::maskSample(*r, r->flow, x, z, 0.0f) : 0.0f;
    };
    LOG_INFO("  zoom at ({:.0f}, {:.0f}): ground {:.1f} m, flow {:.2f}, "
             "wet {}",
             at.x, at.y, view.height(at.x, at.y), flowAt(at.x, at.y),
             view.wet(at.x, at.y) ? "yes" : "no");
    // Across the nearest course (within 150 m): the published ground
    // and the continent ground (stage 1, 16 m) against its water,
    // -160..+160 m by 8 — whether a slot beside the course was dug by
    // the erosion or by the bake.
    if (const CoursePoint cp = nearestCoursePoint(view, at.x, at.y, 150.0f);
        cp.found) {
        logCrossSection(view, ctx.continent(), "across the course at",
                        cp.pt->x, cp.pt->z, cp.px, cp.pz, cp.pt->surface,
                        cp.pt->halfWidth);
    }
    for (size_t l = 0; l < view.lakes.size(); ++l) {
        const auto& lake = view.lakes[l];
        if (!lake.covers(at.x, at.y)) {
            continue;
        }
        std::string lods;
        for (u32 lod = 0; lod < kLods; ++lod) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), " LOD%u %+.2f", lod,
                          meshes[lod].at(at.x, at.y) - lake.level);
            lods += buf;
        }
        LOG_INFO("    lake {} level {:.2f} m, {} cells, {} [{:.0f}..{:.0f}] x "
                 "[{:.0f}..{:.0f}]: ground - level {:+.2f}; mesh - level at "
                 "the point:{}",
                 l, lake.level, lake.cells, lake.dug ? "pond" : "natural",
                 lake.minX, lake.maxX, lake.minZ, lake.maxZ,
                 view.height(at.x, at.y) - lake.level, lods);
        // The lake's own census: floor and meshes against the sheet.
        u64 n = 0, dry = 0, over[kLods] = {};
        for (u32 mz = 0; mz < lake.maskHeight; ++mz) {
            for (u32 mx = 0; mx < lake.maskWidth; ++mx) {
                if (!lake.mask[static_cast<size_t>(mz) * lake.maskWidth + mx]) {
                    continue;
                }
                const f32 x = lake.minX + (static_cast<f32>(mx) + 0.5f) * lake.maskTexel;
                const f32 z = lake.minZ + (static_cast<f32>(mz) + 0.5f) * lake.maskTexel;
                ++n;
                dry += view.height(x, z) >= lake.level - 0.2f ? 1 : 0;
                for (u32 lod = 0; lod < kLods; ++lod) {
                    over[lod] += meshes[lod].at(x, z) >= lake.level - 0.2f ? 1 : 0;
                }
            }
        }
        std::string line;
        for (u32 lod = 0; lod < kLods; ++lod) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), " LOD%u %llu", lod,
                          static_cast<unsigned long long>(over[lod]));
            line += buf;
        }
        LOG_INFO("    lake {}: {} mask cells, ground at/over the sheet {}, "
                 "mesh over the sheet:{}",
                 l, n, dry, line);
        // Ground and the LOD4 mesh against the sheet on a +-48 m grid
        // (8 m), rows along +z.
        for (i32 dz = -48; dz <= 48; dz += 8) {
            std::string g, m;
            for (i32 dx = -48; dx <= 48; dx += 8) {
                const f32 x = at.x + static_cast<f32>(dx);
                const f32 z = at.y + static_cast<f32>(dz);
                char buf[16];
                const bool in = lake.covers(x, z);
                std::snprintf(buf, sizeof(buf), "%s%+.1f ", in ? "" : "(",
                              view.height(x, z) - lake.level);
                g += buf;
                std::snprintf(buf, sizeof(buf), "%s%+.1f ", in ? "" : "(",
                              meshes[4].at(x, z) - lake.level);
                m += buf;
            }
            LOG_INFO("      z{:+d}: ground {} | LOD4 {}", dz, g, m);
        }
    }
    struct Near {
        f32 d2;
        size_t river, i;
    };
    vector<Near> near;
    for (size_t r = 0; r < view.rivers.size(); ++r) {
        const auto& pts = view.rivers[r].points;
        for (size_t i = 1; i + 1 < pts.size(); ++i) {
            const f32 d2 = (pts[i].x - at.x) * (pts[i].x - at.x) +
                           (pts[i].z - at.y) * (pts[i].z - at.y);
            if (d2 < 150.0f * 150.0f) {
                near.push_back({ d2, r, i });
            }
        }
    }
    std::sort(near.begin(), near.end(),
              [](const Near& a, const Near& b) { return a.d2 < b.d2; });
    size_t shown = 0;
    size_t lastRiver = SIZE_MAX;
    for (const Near& n : near) {
        if (n.river == lastRiver || shown >= 3) {
            continue; // one point per course: the nearest
        }
        lastRiver = n.river;
        ++shown;
        const auto& river = view.rivers[n.river];
        const auto& pt = river.points[n.i];
        std::string lods;
        for (u32 lod = 0; lod < kLods; ++lod) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), " LOD%u %+.1f", lod,
                          meshes[lod].at(pt.x, pt.z) - pt.surface);
            lods += buf;
        }
        LOG_INFO("    river {} tier {} pt {}/{} at ({:.0f}, {:.0f}) {:.0f} m "
                 "away: water {:.1f}, hw {:.1f}, ground - water {:+.1f}, "
                 "flow {:.2f}; mesh - water at the axis:{}",
                 n.river, river.tier, n.i, river.points.size(), pt.x, pt.z,
                 std::sqrt(n.d2), pt.surface, pt.halfWidth,
                 view.height(pt.x, pt.z) - pt.surface, flowAt(pt.x, pt.z),
                 lods);
        const auto& fw = river.points[n.i + 1];
        const auto& bw = river.points[n.i - 1];
        const f32 dx = fw.x - bw.x;
        const f32 dz = fw.z - bw.z;
        const f32 len = glm::max(std::sqrt(dx * dx + dz * dz), 0.01f);
        const f32 px = -dz / len;
        const f32 pz = dx / len;
        const i32 reach = static_cast<i32>(glm::max(2.0f * pt.halfWidth, 24.0f));
        const i32 step = reach > 40 ? 4 : 2;
        std::string ground, m2, m4;
        for (i32 d = -reach; d <= reach; d += step) {
            const f32 x = pt.x + px * static_cast<f32>(d);
            const f32 z = pt.z + pz * static_cast<f32>(d);
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%+.0f ", view.height(x, z) - pt.surface);
            ground += buf;
            std::snprintf(buf, sizeof(buf), "%+.0f ", meshes[2].at(x, z) - pt.surface);
            m2 += buf;
            std::snprintf(buf, sizeof(buf), "%+.0f ", meshes[4].at(x, z) - pt.surface);
            m4 += buf;
        }
        LOG_INFO("      cut -{}..+{} m by {}, ground - water: {}", reach, reach,
                 step, ground);
        LOG_INFO("      LOD2 (4 m) mesh - water:         {}", m2);
        LOG_INFO("      LOD4 (16 m) mesh - water:        {}", m4);
        // The course around the point: one line per published point
        // over +-20 points — the water, the half-width, the ground
        // under the axis and the lowest ground across the ribbon's
        // core, the slope to the next point, and the lake covering
        // it if any. Reads an interrupted ribbon or a dry sim reach
        // off the bake (a run's end, a lake cut, a core proud of the
        // water, a step).
        {
            const size_t lo = n.i >= 20 ? n.i - 20 : 0;
            const size_t hi = glm::min(n.i + 20, river.points.size() - 1);
            LOG_INFO("      course {} pts {}..{} (head {}, {} pts, "
                     "lake-fed {}): i | x z | water | hw | axis-water | "
                     "core min-water | slope % | lake", n.river, lo, hi,
                     river.headIsSource ? "source" : "outlet",
                     river.points.size(), river.lakeFed ? "yes" : "no");
            for (size_t k = lo; k <= hi; ++k) {
                const auto& p = river.points[k];
                const auto& f = river.points[glm::min(k + 1, river.points.size() - 1)];
                const auto& b = river.points[k > 0 ? k - 1 : 0];
                const f32 ddx = f.x - b.x;
                const f32 ddz = f.z - b.z;
                const f32 dl = glm::max(std::sqrt(ddx * ddx + ddz * ddz), 0.01f);
                const f32 nx = -ddz / dl;
                const f32 nz = ddx / dl;
                f32 coreMin = 1.0e30f;
                const f32 core = glm::max(p.halfWidth - 2.0f, 0.0f);
                for (i32 s = -4; s <= 4; ++s) {
                    const f32 d = core * static_cast<f32>(s) / 4.0f;
                    coreMin = glm::min(coreMin,
                                       view.height(p.x + nx * d, p.z + nz * d));
                }
                const f32 seg = std::hypot(f.x - p.x, f.z - p.z);
                const f32 slope = seg > 0.01f ? 100.0f * (p.surface - f.surface) / seg : 0.0f;
                i32 lakeIdx = -1;
                for (size_t l = 0; l < view.lakes.size(); ++l) {
                    if (view.lakes[l].covers(p.x, p.z)) {
                        lakeIdx = static_cast<i32>(l);
                        break;
                    }
                }
                LOG_INFO("        {:>4} | {:7.0f} {:7.0f} | {:7.1f} | {:5.1f} | "
                         "{:+6.1f} | {:+6.1f} | {:+6.1f} | {}",
                         k, p.x, p.z, p.surface, p.halfWidth,
                         view.height(p.x, p.z) - p.surface, coreMin - p.surface,
                         slope, lakeIdx >= 0 ? std::to_string(lakeIdx) : "-");
            }
        }
        // Every published point of ANY course within 40 m: a
        // tributary mouth or a sibling run hanging over the spot
        // (the nearest-course table above cannot show it).
        LOG_INFO("      all course points within 40 m: course i | x z | "
                 "water | hw | tier | ground - water");
        for (size_t r = 0; r < view.rivers.size(); ++r) {
            const auto& other = view.rivers[r];
            for (size_t k = 0; k < other.points.size(); ++k) {
                const auto& p = other.points[k];
                const f32 ox = p.x - at.x;
                const f32 oz = p.z - at.y;
                if (ox * ox + oz * oz > 40.0f * 40.0f) {
                    continue;
                }
                LOG_INFO("        {:>4} {:>4} | {:7.0f} {:7.0f} | {:7.1f} | "
                         "{:5.1f} | {} | {:+6.1f}",
                         r, k, p.x, p.z, p.surface, p.halfWidth, p.tier,
                         view.height(p.x, p.z) - p.surface);
            }
        }
    }
    if (shown == 0) {
        LOG_INFO("    no course within 150 m");
    }
}

} // namespace

int landscapeReport(char** argv, int argc) {
    const std::filesystem::path gameDir = argv[2];
    const i32 mapX = argc >= 5 ? std::atoi(argv[3]) : 0;
    const i32 mapZ = argc >= 5 ? std::atoi(argv[4]) : 0;
    std::optional<Vec2> zoomAt;
    std::optional<Vec2> witness;
    for (int a = 5; a + 2 < argc; a += 3) {
        const std::string flag = argv[a];
        const Vec2 at { static_cast<f32>(std::atof(argv[a + 1])),
                        static_cast<f32>(std::atof(argv[a + 2])) };
        if (flag == "--at") {
            zoomAt = at;
        } else if (flag == "--witness") {
            witness = at;
        } else {
            LOG_ERROR("landscape-report: unknown flag {}", flag);
            return 1;
        }
    }

    // The game's data stack -> the game's bake params (pupitre included).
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
        LOG_ERROR("landscape-report: no plugins under {} — wrong gameDir?",
                  dataDir.string());
        return 1;
    }
    data::FormDatabase forms;
    data::resolve(data::pointersOf(stack), formTypes, forms);
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);
    TileBakeParams params = game::makeTerrainBakeParams(
        tuning, data::resolveTerrainGenTuning(forms), &forms);
    if (witness) {
        params.witness.on = true;
        params.witness.x = witness->x;
        params.witness.z = witness->y;
    }
    const auto cacheDir = gameDir / "terrain-cache" /
                          std::to_string(tuning.terrainSeed);
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    render::terraingen::setMasterNetworkCacheDir(cacheDir);

    ReportContext ctx { params, mapX, mapZ, tuning.terrainSeed, cacheDir };
    ctx.forms = &forms;
    ctx.zoomAt = zoomAt;
    {
        assets::AssetDatabase assetDb;
        for (const data::Plugin& plugin : stack.plugins) {
            for (const data::AssetEntry& entry : plugin.assets) {
                assetDb.add(entry.id, plugin.baseDir, entry.path);
            }
        }
        ctx.biomes = world::buildBiomeSet(forms, assetDb);
        ctx.snowLine = tuning.sandboxSnowLine;
        ctx.treeLineFactor = tuning.treeLineFactor;
    }
    reportColdCosts(ctx);
    if (!bakeIfStale(ctx) || !loadBakedMap(ctx)) {
        return 1;
    }
    renderPlan(ctx);
    renderRelief(ctx);
    reportAnalyticCosts(ctx);
    reportCensus(ctx);
    reportCover(ctx);
    reportLakes(ctx);
    reportOrphanTails(ctx);
    reportContinent(ctx);
    reportLakesVsZones(ctx);
    reportWallsAndGates(ctx);
    {
        const vis::Raster ground16 = vis::rasterOf(*ctx.view, 16.0f);
        reportPaths(ctx, ground16);
        reportPoiVisibility(ctx, ground16);
        reportSettlements(ctx, ground16);
    }
    reportPlanVsGround(ctx);
    reportReliefSources(ctx);
    reportPinnacles(ctx);
    reportRiversVsMapLines(ctx);
    reportRiverSections(ctx);
    reportFleuveProfiles(ctx);
    reportRiverSlopes(ctx);
    reportBuriedRuns(ctx);
    reportParallelFleuves(ctx);
    reportThinNecks(ctx);
    reportLodMeshVsWater(ctx);
    reportFarWater(ctx);
    reportZoom(ctx);
    reportMasterCourses(ctx);
    reportGroundAcrossLine(ctx);
    reportBorderLines(ctx);
    appendHistoryLine(ctx);
    return 0;
}

} // namespace cooker
