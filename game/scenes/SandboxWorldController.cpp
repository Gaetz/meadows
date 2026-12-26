#include "game/scenes/SandboxWorldController.hpp"

#include <cmath>
#include <iterator>
#include <string>

#include <glm/glm.hpp>

#include "engine/core/Clock.hpp"
#include "engine/core/Log.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/render/WorldRenderer.hpp"
#include "engine/terrain/HeightPatches.hpp"
#include "engine/terrain/PathField.hpp"
#include "engine/terrain/SandboxTerrain.hpp"
#include "engine/terrain/WaterBodies.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"
#include "engine/terrain/generation/WaterSolve.hpp"
#include "game/MapBaker.hpp"
#include "game/TerrainCacheSweep.hpp"
#include "game/TerrainCollision.hpp"
#include "game/VegetationCollision.hpp"
#include "game/scenes/LandscapeTuning.hpp"
#include "world/building/VillagePlan.hpp"
#include "world/dungeon/DungeonMapSites.hpp"
#include "world/terrain/MapRecords.hpp"
#include "engine/core/Hash.hpp"
#include "engine/terrain/generation/DungeonSites.hpp"
#include "engine/terrain/generation/PoiPlan.hpp"
#include "engine/terrain/generation/VillageLots.hpp"
#include "world/terrain/TerrainRegions.hpp"
#include "world/terrain/WaterBodiesBuilder.hpp"

namespace game {

namespace {

struct Rect {
    f32 minX, minZ, maxX, maxZ;
};

// The bbox of a course's CENTRELINE (the ribbon's half-width excluded):
// the residency tests key on its centre. Caller guarantees points.
Rect riverBounds(const render::terraingen::River& river) {
    Rect r { 1.0e30f, 1.0e30f, -1.0e30f, -1.0e30f };
    for (const render::terraingen::RiverPoint& pt : river.points) {
        r.minX = glm::min(r.minX, pt.x);
        r.maxX = glm::max(r.maxX, pt.x);
        r.minZ = glm::min(r.minZ, pt.z);
        r.maxZ = glm::max(r.maxZ, pt.z);
    }
    return r;
}

// Chebyshev distance from the focus to the lake's BBOX, not its
// center: a lake spanning kilometres must stay resident while the
// player stands on an arm far from its middle.
f32 lakeBboxDistance(const render::terraingen::Lake& lake,
                     const Vec3& focus) {
    const f32 dx =
        glm::max(glm::max(lake.minX - focus.x, focus.x - lake.maxX), 0.0f);
    const f32 dz =
        glm::max(glm::max(lake.minZ - focus.z, focus.z - lake.maxZ), 0.0f);
    return glm::max(dx, dz);
}

// The 64 m chunk keys of `rect` clamped to the square of `reach` around
// the focus (empty intersection: none).
template <class Fn>
void forEachChunkWithinReach(const Rect& rect, const Vec3& focus, f32 reach,
                             Fn&& fn) {
    const f32 minX = glm::max(rect.minX, focus.x - reach);
    const f32 maxX = glm::min(rect.maxX, focus.x + reach);
    const f32 minZ = glm::max(rect.minZ, focus.z - reach);
    const f32 maxZ = glm::min(rect.maxZ, focus.z + reach);
    if (minX > maxX || minZ > maxZ) {
        return;
    }
    for (i32 cz = static_cast<i32>(std::floor(minZ / 64.0f));
         cz <= static_cast<i32>(std::floor(maxZ / 64.0f)); ++cz) {
        for (i32 cx = static_cast<i32>(std::floor(minX / 64.0f));
             cx <= static_cast<i32>(std::floor(maxX / 64.0f)); ++cx) {
            fn(render::HeightPatches::keyOf(cx, cz));
        }
    }
}

} // namespace

std::filesystem::path SandboxWorldController::cacheRoot(u32 terrainSeed) {
    return platform::executableDir() / "terrain-cache" /
           std::to_string(terrainSeed);
}

void SandboxWorldController::rebuildCollision(const SandboxContext& ctx,
                                              bool onlyIfBuilt) {
    if (onlyIfBuilt && !(ctx.physics && ctx.terrainCollision)) {
        return;
    }
    ctx.terrainCollision = std::make_unique<TerrainCollision>(
        *ctx.physics, ctx.terrainParams, &ctx.jobs);
    ctx.vegCollision = std::make_unique<VegetationCollision>(
        *ctx.physics, ctx.terrainParams, &ctx.jobs);
}

void SandboxWorldController::republishWorld(const SandboxContext& ctx) {
    render::TerrainParams& params = ctx.terrainParams;
    // A world-sized event keeps the contentTouchedSince contract (every
    // bump records its rects).
    params.contentEvents.push(params.contentStamp + 1, -1.0e9f, -1.0e9f,
                              1.0e9f, 1.0e9f);
    ++params.contentStamp;
    ctx.renderer.requestRegenerate();
    ctx.renderer.invalidateOcclusion();
    rebuildCollision(ctx, /*onlyIfBuilt=*/true);
}

u32 SandboxWorldController::loadNeighbourOverviews(
    const SandboxContext& ctx, render::SandboxTerrain& sb,
    const render::terraingen::TileBakeParams& bakeParams) const {
    // Cheap (a manifest read per missing neighbour): polled every 2 s so
    // a background prefetch shows up on the horizon without a relaunch.
    const auto root = cacheRoot(ctx.tuning.terrainSeed);
    u32 added = 0;
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dz == 0) {
                continue;
            }
            const i32 mx = mapX_ + dx;
            const i32 mz = mapZ_ + dz;
            bool held = false;
            for (const auto& o : sb.neighbourOverviews) {
                held = held || (o.mapX == mx && o.mapZ == mz);
            }
            if (held || !mapBakedAndValid(root, mx, mz, kMapTilesPerSide,
                                          &bakeParams)) {
                continue;
            }
            if (auto overview = loadMapOverview(mapCacheDir(root, mx, mz))) {
                sb.neighbourOverviews.push_back(
                    { mx, mz, overview->grid, std::move(overview->heights) });
                ++added;
            }
        }
    }
    if (added > 0) {
        LOG_INFO("Sandbox terrain: {} neighbour overview(s) loaded ({} held)",
                 added, sb.neighbourOverviews.size());
    }
    return added;
}

u32 SandboxWorldController::loadContinentGrounds(
    const SandboxContext& ctx, render::SandboxTerrain& sb,
    const render::terraingen::TileBakeParams& bakeParams) const {
    if (!bakeParams.continent.enabled || !sb.grid.valid) {
        return 0;
    }
    // The super cells under the horizon (3 maps past the active
    // one each way): one in the common case, four at a corner.
    const auto root = cacheRoot(ctx.tuning.terrainSeed);
    const f32 size = sb.grid.mapSize;
    const f32 reach = 3.0f * size;
    const f32 minX = static_cast<f32>(mapX_) * size - reach;
    const f32 minZ = static_cast<f32>(mapZ_) * size - reach;
    const f32 maxX = static_cast<f32>(mapX_ + 1) * size + reach;
    const f32 maxZ = static_cast<f32>(mapZ_ + 1) * size + reach;
    const auto& net = bakeParams.network;
    u32 added = 0;
    for (i32 sz = render::terraingen::continentSuperIndex(net, minZ);
         sz <= render::terraingen::continentSuperIndex(net, maxZ); ++sz) {
        for (i32 sx = render::terraingen::continentSuperIndex(net, minX);
             sx <= render::terraingen::continentSuperIndex(net, maxX);
             ++sx) {
            bool held = false;
            for (const auto& c : sb.continents) {
                held = held || (c.superX == sx && c.superZ == sz);
            }
            if (held) {
                continue;
            }
            if (auto ground = render::terraingen::loadContinentOverview(
                    root, bakeParams, size, sx, sz)) {
                sb.continents.push_back({ sx, sz, ground->grid,
                                          std::move(ground->height) });
                ++added;
            }
        }
    }
    if (added > 0) {
        LOG_INFO("Sandbox terrain: {} continent ground(s) loaded ({} held)",
                 added, sb.continents.size());
    }
    return added;
}

Vec3 SandboxWorldController::probeSpawn(const SandboxContext& ctx) const {
    const render::TerrainParams& params = ctx.terrainParams;
    const auto& sandbox = params.sandbox;
    const f32 size = sandbox->grid.mapSize;
    // The map's cached water (nothing is published yet): the probe
    // must not pick a lake bed -- the flattest ground there is.
    const render::WaterSystem::FarWaterSet water = makeFarWaterProvider(
        ctx, mapX_, mapZ_, sandbox, ctx.mapBakeParams(), sandbox->grid,
        ctx.renderer.waterSystem().simConfig().pinRiverHalfWidth)(
        (static_cast<f32>(mapX_) + 0.5f) * size,
        (static_cast<f32>(mapZ_) + 0.5f) * size, size * 0.5f);
    if (const auto spot = render::probeMapSpawn(
            *sandbox, mapX_, mapZ_, ctx.tuning.seaLevel,
            [&water](f32 x, f32 z) { return farWaterWetAt(water, x, z); })) {
        return *spot;
    }
    return { (static_cast<f32>(mapX_) + 0.5f) * size, 0.0f,
             (static_cast<f32>(mapZ_) + 0.5f) * size };
}

void SandboxWorldController::travelTo(const SandboxContext& ctx, i32 mapX,
                                      i32 mapZ, const Vec2* arrival) {
    // Procedural maps share ONE worldspace record (the implicit-cell
    // grid separates their content by coordinates).
    applyMap(ctx, mapX, mapZ);
    if (arrival) {
        arrival_ = *arrival;
        // Land at the pass's far side, grounded on the map fallback
        // (overview when baked, shaped analytic otherwise); the warmup
        // spawn validation refines it on the real baked ground.
        const render::TerrainParams& params = ctx.terrainParams;
        const f32 h = render::terrain::height(params, arrival->x, arrival->y);
        spawn_ = { arrival->x, h, arrival->y };
    } else {
        spawn_ = probeSpawn(ctx);
    }
    spawnValid_ = true;
    // The rings wait for the arrival's slices (publishTiles releases
    // them) -- unless the slices kept across the line already cover it:
    // nothing is left to land, and a hold would never be released.
    const TerrainBakeStreamer::RingStatus ring = streamer_->ringStatus(spawn_);
    ctx.renderer.setStreamingHold(ring.published < ring.needed);
    // A crossing must READ as one: hold the veil at least ~1 s even
    // with both maps warm in cache (the instant swap was unreadable at
    // the col). The arrival is an AUTHORED point: the wet-spawn
    // validation may nudge it a couple hundred meters (a pond at the
    // pass), never re-scout kilometers away.
    ctx.armWarmup(spawn_, 1.0f, 240.0f);
    // MOVE the traveler: the old position lies outside the new map's
    // rect — nothing streams there, the fallback reads open sea, and a
    // player left behind stares at water forever. Same mechanism as
    // performTravel: respawn the capsule, park the fly camera at the
    // spawn.
    ctx.reseatPlayer(spawn_);
    // A crossing is walked through, not teleported to: keep the look
    // direction (the start pose faced -Z, which read as "turning
    // around" at every line). The flag also covers the warmup's
    // re-placement once the slices land.
    keepHeading_ = arrival != nullptr;
    ctx.placeStartCamera();
    ctx.snapCellEntities();
}

void SandboxWorldController::requestTravel(i32 mapX, i32 mapZ,
                                           bool hasArrival,
                                           const Vec2& arrival) {
    pendingTravel_ = PendingTravel { mapX, mapZ, hasArrival, arrival };
}

void SandboxWorldController::runPendingTravel(const SandboxContext& ctx) {
    if (!pendingTravel_) {
        return;
    }
    const PendingTravel travel = *pendingTravel_;
    pendingTravel_.reset();
    travelTo(ctx, travel.mapX, travel.mapZ,
             travel.hasArrival ? &travel.arrival : nullptr);
}

void SandboxWorldController::queueCrossing(const SandboxContext& ctx,
                                           const Vec3& at) {
    const auto& sandbox = ctx.terrainParams.sandbox;
    if (!(sandbox && sandbox->grid.valid)) {
        return;
    }
    const f32 size = sandbox->grid.mapSize;
    const f32 minX = static_cast<f32>(mapX_) * size;
    const f32 minZ = static_cast<f32>(mapZ_) * size;
    const f32 out = 8.0f; // hysteresis past the line
    const i32 dx = at.x < minX - out          ? -1
                   : at.x > minX + size + out ? 1
                                              : 0;
    const i32 dz = at.z < minZ - out          ? -1
                   : at.z > minZ + size + out ? 1
                                              : 0;
    if (dx != 0 || dz != 0) {
        pendingTravel_ = PendingTravel { mapX_ + dx, mapZ_ + dz, true,
                                         Vec2 { at.x, at.z } };
    }
}

void SandboxWorldController::queueLandedMap(const SandboxContext& ctx) {
    // The veil lifts on a whole map only: a map that was not on disk
    // at the swap was read for nothing but its fallback shape, so the
    // frame its bake lands it is entered again, at the same point --
    // overview, paths, buildings and spawn all read from the bake.
    if (ctx.sandboxActive && streamer_ && streamer_->takeMapLanded()) {
        LOG_INFO("Sandbox terrain: map ({}, {}) baked behind the veil, "
                 "entered again",
                 mapX_, mapZ_);
        pendingTravel_ =
            PendingTravel { mapX_, mapZ_, arrival_.has_value(),
                            arrival_ ? *arrival_ : Vec2 { 0.0f, 0.0f } };
    }
}

void SandboxWorldController::updatePrefetch(const SandboxContext& ctx, f32 dt,
                                            const Vec3& cameraPosition) {
    // Nearing a rim warms the neighbour map in the background — the
    // crossing then costs a fade, not a bake. Cheap check every 2 s.
    prefetchCooldown_ -= dt;
    if (!(ctx.sandboxActive && streamer_ && prefetchCooldown_ <= 0.0f)) {
        return;
    }
    prefetchCooldown_ = 2.0f;
    const auto& sandbox = ctx.terrainParams.sandbox;
    if (!(sandbox && sandbox->grid.valid)) {
        return;
    }
    const Vec3 at = cameraPosition;
    const f32 nearRim = 1536.0f;
    const f32 size = sandbox->grid.mapSize;
    const f32 minX = static_cast<f32>(mapX_) * size;
    const f32 minZ = static_cast<f32>(mapZ_) * size;
    const i32 nx = at.x - minX < nearRim          ? -1
                   : minX + size - at.x < nearRim ? 1
                                                  : 0;
    const i32 nz = at.z - minZ < nearRim          ? -1
                   : minZ + size - at.z < nearRim ? 1
                                                  : 0;
    if (nx != 0) {
        streamer_->prefetchMap(mapX_ + nx, mapZ_);
    }
    if (nz != 0) {
        streamer_->prefetchMap(mapX_, mapZ_ + nz);
    }
    if (nx != 0 && nz != 0) {
        streamer_->prefetchMap(mapX_ + nx, mapZ_ + nz);
    }
    // Neighbour overviews landing (a prefetch finished): publish a new
    // sandbox identity holding them — the horizon past the rim becomes
    // the neighbour's own truth — and bump the content stamp on that
    // rect.
    auto next = std::make_shared<render::SandboxTerrain>(*sandbox);
    const render::terraingen::TileBakeParams bakeParams =
        ctx.mapBakeParams();
    const u32 overviews = loadNeighbourOverviews(ctx, *next, bakeParams);
    // A continent ground landing (the first bake of the session wrote
    // it) re-grounds the whole horizon past the overviews.
    const u32 continents = loadContinentGrounds(ctx, *next, bakeParams);
    if (overviews + continents > 0) {
        render::TerrainParams& tp = ctx.terrainParams;
        const f32 reach = continents > 0 ? 4.0f * size : size;
        tp.contentEvents.push(tp.contentStamp + 1, minX - reach,
                              minZ - reach, minX + size + reach,
                              minZ + size + reach);
        ++tp.contentStamp;
        tp.sandbox = next;
    }
}

render::WaterSystem::FarWaterFn SandboxWorldController::makeFarWaterProvider(
    const SandboxContext& ctx, i32 mapX, i32 mapZ,
    sptr<const render::SandboxTerrain> sandbox,
    const render::terraingen::TileBakeParams& bake,
    const render::terraingen::MapGridSpec& grid, f32 pinHalfWidth) const {
    render::terraingen::ProceduralControlParams cp = bake.controls;
    cp.seed = bake.worldSeed;
    render::terraingen::MasterNetworkParams net = bake.network;
    net.seaLevel = bake.macro.seaLevel;
    net.mapGrid = grid;
    return [cp, macro = bake.macro, net, grid, law = bake.hydrology.widthLaw(),
            pinHalfWidth, sea = ctx.tuning.seaLevel, tileSize = bake.tileSize,
            root = cacheRoot(ctx.tuning.terrainSeed), mapX, mapZ,
            sandbox = std::move(sandbox)](f32 cx, f32 cz, f32 halfSpan) {
        return collectFarWater(root, mapX, mapZ, tileSize, cp, macro, net,
                               grid, law, pinHalfWidth, sea, cx, cz,
                               halfSpan, sandbox.get());
    };
}

void SandboxWorldController::planDungeons(
    const SandboxContext& ctx, const render::SandboxTerrain& sandbox,
    const render::terraingen::TileBakeParams& bakeParams,
    const vector<render::terraingen::Village>& villages, i32 mapX, i32 mapZ) {
    namespace tg = render::terraingen;
    const f32 size = sandbox.grid.mapSize;
    const f32 minX = static_cast<f32>(mapX) * size;
    const f32 minZ = static_cast<f32>(mapZ) * size;
    const vector<tg::PoiSite> pois =
        tg::poiSitesNear(sandbox.controls.world, sandbox.controls.poi, minX,
                         minZ, minX + size, minZ + size,
                         &sandbox.controls.zones);
    vector<f32> decay;
    for (const tg::VillageState& state : tg::villageStates(villages)) {
        decay.push_back(state.decay);
    }
    const auto heightAt = [&sandbox](f32 x, f32 z) {
        return render::sandboxFallbackHeight(sandbox, x, z);
    };
    const u32 mapSeed = core::hashU32(
        ctx.tuning.terrainSeed ^
        core::hashU32(static_cast<u32>(mapX) * 73856093u ^
                      static_cast<u32>(mapZ) * 19349663u));
    vector<tg::DungeonSite> sites = tg::planDungeonSites(
        mapSeed, pois, villages, decay, heightAt, minX, minZ, size,
        world::dungeonSiteParams(ctx.forms, ctx.tuning.sandboxSnowLine));
    // No way in under water: a site in the sea, a lake or a river moves
    // to the nearest dry ground, or goes.
    auto tileSandbox = std::make_shared<render::SandboxTerrain>(sandbox);
    const render::WaterSystem::FarWaterSet water = makeFarWaterProvider(
        ctx, mapX, mapZ, tileSandbox, bakeParams, sandbox.grid,
        ctx.renderer.waterSystem().simConfig().pinRiverHalfWidth)(
        minX + 0.5f * size, minZ + 0.5f * size, size * 0.5f);
    const auto dry = [&](f32 x, f32 z) {
        return heightAt(x, z) > ctx.tuning.seaLevel + 1.0f &&
               !farWaterWetAt(water, x, z);
    };
    vector<tg::DungeonSite> kept;
    for (tg::DungeonSite site : sites) {
        bool found = dry(site.x, site.z);
        for (i32 ring = 1; ring <= 3 && !found; ++ring) {
            for (i32 step = 0; step < 8 && !found; ++step) {
                const f32 angle = 0.785398f * static_cast<f32>(step);
                const f32 x = site.x + std::cos(angle) * 40.0f *
                                           static_cast<f32>(ring);
                const f32 z = site.z + std::sin(angle) * 40.0f *
                                           static_cast<f32>(ring);
                if (x > minX && x < minX + size && z > minZ &&
                    z < minZ + size && dry(x, z)) {
                    site.x = x;
                    site.z = z;
                    found = true;
                }
            }
        }
        if (found) {
            kept.push_back(site);
        }
    }
    char mapName[48];
    std::snprintf(mapName, sizeof(mapName), "map_%d_%d", mapX, mapZ);
    auto plan = std::make_shared<world::MapDungeonPlan>(world::planMapDungeons(
        ctx.forms,
        world::mapWorldspaceGuid(ctx.tuning.terrainSeed, mapX, mapZ), mapName,
        kept));
    LOG_INFO("Sandbox terrain: {} dungeon(s) on the map ({} site(s) found, "
             "{} under water)",
             plan->dungeons.size(), sites.size(), sites.size() - kept.size());
    if (!plan->dungeons.empty()) {
        dungeonPlan_ = std::move(plan);
    }
}

void SandboxWorldController::applyMap(const SandboxContext& ctx, i32 mapX,
                                      i32 mapZ) {
    // A crossing (a sandbox map was already streaming) keeps the
    // previous map's resident slices and water -- see the base below.
    const bool crossing = ctx.sandboxActive && streamer_ != nullptr;
    arrival_.reset();
    mapX_ = mapX;
    mapZ_ = mapZ;
    render::TerrainParams& params = ctx.terrainParams;
    auto sandbox = std::make_shared<render::SandboxTerrain>();
    // The sandbox world IS a bounded map; the fallback beyond the
    // borders shows the lattice neighbours' preview. The fallback and
    // the spawn probe read the SAME params as the bake (the pupitre
    // included).
    const render::terraingen::TileBakeParams bakeParams = ctx.mapBakeParams();
    sandbox->controls = bakeParams.controls;
    sandbox->controls.seed = ctx.tuning.terrainSeed;
    sandbox->macro = bakeParams.macro;
    TerrainBakeStreamer::MapStreamConfig mapCfg;
    mapCfg.tilesPerSide = kMapTilesPerSide;
    mapCfg.mapX = mapX;
    mapCfg.mapZ = mapZ;
    sandbox->grid.valid = true;
    sandbox->grid.seed = ctx.tuning.terrainSeed;
    sandbox->grid.mapSize =
        bakeParams.tileSize * static_cast<f32>(mapCfg.tilesPerSide);
    sandbox->grid.seaLevel = ctx.tuning.seaLevel;
    // The baked map's overview (when the cache holds it): the
    // fallback inside the map becomes the map's own coarse truth.
    // A cold cache boots on the analytic + rim shape; the map is
    // entered again the frame its background bake lands
    // (updatePrefetch), behind the veil, and reads the overview then.
    const auto root = cacheRoot(ctx.tuning.terrainSeed);
    if (const auto overview =
            loadMapOverview(mapCacheDir(root, mapCfg.mapX, mapCfg.mapZ))) {
        sandbox->overviewGrid = overview->grid;
        sandbox->overview = std::move(overview->heights);
        LOG_INFO("Sandbox terrain: map overview loaded ({}x{} at "
                 "{:.0f} m)",
                 overview->grid.n, overview->grid.n,
                 overview->grid.texelSize);
    }
    // The baked map's trodden paths (its settlements sidecar): what the
    // ground paints and the scatter keeps clear. Same cold-cache rule
    // as the overview.
    params.paths.reset();
    villagePlan_.reset();
    dungeonPlan_.reset();
    {
        vector<render::terraingen::Village> villages;
        vector<render::terraingen::MapPath> paths;
        if (readMapSettlements(mapCacheDir(root, mapCfg.mapX, mapCfg.mapZ),
                               villages, paths)) {
            // The villages' buildings and the streets they face: a pure
            // function of the sidecar, trodden like the paths.
            vector<render::PathRun> runs =
                render::terraingen::pathRunsOf(paths);
            if (!villages.empty()) {
                auto plan = std::make_shared<world::VillageBuildingPlan>(
                    world::planVillageBuildings(
                        ctx.forms, villages, paths,
                        bakeParams.finalize.pathHalfWidth));
                runs.insert(runs.end(), plan->plan.streets.begin(),
                            plan->plan.streets.end());
                LOG_INFO("Sandbox terrain: {} building(s) in {} village(s), "
                         "{} street(s)",
                         plan->plan.lots.size(), villages.size(),
                         plan->plan.streets.size());
                villagePlan_ = std::move(plan);
            }
            // The ground past a line is the neighbour's, shown a slice
            // deep: its paths go with it, so a path that leaves the map
            // is seen going on. A neighbour baked later in the session
            // shows its paths at the next map swap.
            u32 beyond = 0;
            for (const auto& [dx, dz] :
                 { std::pair { -1, 0 }, std::pair { 1, 0 }, std::pair { 0, -1 },
                   std::pair { 0, 1 } }) {
                const i32 mx = mapCfg.mapX + dx;
                const i32 mz = mapCfg.mapZ + dz;
                vector<render::terraingen::Village> theirVillages;
                vector<render::terraingen::MapPath> theirPaths;
                if (mapBakedAndValid(root, mx, mz, kMapTilesPerSide,
                                     &bakeParams) &&
                    readMapSettlements(mapCacheDir(root, mx, mz), theirVillages,
                                       theirPaths)) {
                    vector<render::PathRun> theirs =
                        render::terraingen::pathRunsOf(theirPaths);
                    beyond += static_cast<u32>(theirPaths.size());
                    runs.insert(runs.end(),
                                std::make_move_iterator(theirs.begin()),
                                std::make_move_iterator(theirs.end()));
                }
            }
            planDungeons(ctx, *sandbox, bakeParams, villages, mapCfg.mapX,
                         mapCfg.mapZ);
            params.paths = render::PathField::build(runs);
            LOG_INFO("Sandbox terrain: {} path(s) on the ground, {} of the "
                     "neighbour maps past the lines ({} segments)",
                     paths.size(), beyond,
                     params.paths ? params.paths->segmentCount() : 0);
        }
    }
    loadNeighbourOverviews(ctx, *sandbox, bakeParams);
    loadContinentGrounds(ctx, *sandbox, bakeParams);
    params.sandbox = sandbox;
    ctx.activeSnowLine = ctx.tuning.sandboxSnowLine;
    streamer_ = std::make_unique<TerrainBakeStreamer>(bakeParams, root,
                                                      &ctx.jobs, mapCfg);
    if (sweptSeed_ != ctx.tuning.terrainSeed) {
        sweptSeed_ = ctx.tuning.terrainSeed;
        ctx.jobs.enqueue([root] {
            if (const u64 bytes = sweepTerrainCache(root)) {
                LOG_INFO("Terrain cache: {:.0f} MB of older bakes removed",
                         static_cast<f64>(bytes) / 1.0e6);
            }
        });
    }
    // The lake registry is per map: the new streamer re-scans.
    mapLakes_.clear();
    mapLakesValid_ = false;
    lakeRefreshFocusValid_ = false;
    LOG_INFO("Sandbox terrain: seed {}, map ({}, {}) = {:.0f} m "
             "island, {} m slices",
             ctx.tuning.terrainSeed, mapX, mapZ, sandbox->grid.mapSize,
             bakeParams.tileSize);
    // Live water sim (option C): boundary inflow from the master
    // network — worker-callable and pure (the memoized network
    // makes repeat queries cheap after the first).
    {
        render::terraingen::ProceduralControlParams cp = bakeParams.controls;
        cp.seed = bakeParams.worldSeed;
        render::terraingen::MasterNetworkParams net = bakeParams.network;
        net.seaLevel = bakeParams.macro.seaLevel;
        net.mapGrid = sandbox->grid;
        render::terraingen::WaterSolveParams solveParams =
            bakeParams.waterSolve;
        solveParams.seaLevel = bakeParams.macro.seaLevel;
        const render::terraingen::MacroParams macro = bakeParams.macro;
        ctx.renderer.waterSystem().setSimSources(
            [cp, macro, net, solveParams](f32 minX, f32 minZ, f32 maxX,
                                          f32 maxZ) {
                return render::terraingen::masterBoundarySources(
                    render::terraingen::ProceduralControls { cp }, macro,
                    net, solveParams, minX, minZ, maxX, maxZ);
            });
        ctx.renderer.waterSystem().simConfig().params.seaLevel =
            ctx.tuning.seaLevel;
        // Far water: distant lakes/rivers for the FarTerrain — cached
        // .twb + master fleuves, gathered on the worker.
        ctx.renderer.waterSystem().setFarWater(makeFarWaterProvider(
            ctx, mapX, mapZ, sandbox, bakeParams, sandbox->grid,
            ctx.renderer.waterSystem().simConfig().pinRiverHalfWidth));
        const f32 mapSize = sandbox->grid.mapSize;
        simOwnerRect_ = { static_cast<f32>(mapX) * mapSize,
                          static_cast<f32>(mapZ) * mapSize,
                          static_cast<f32>(mapX + 1) * mapSize,
                          static_cast<f32>(mapZ + 1) * mapSize };
        ctx.renderer.waterSystem().setSimOwnerRect(
            simOwnerRect_.x, simOwnerRect_.y, simOwnerRect_.z,
            simOwnerRect_.w);
    }
    // The base: the authored regions, plus -- on a crossing -- the
    // resident slices and their water, whichever map they belong to:
    // the previous map's behind the traveler, and the new map's own that
    // the approach already loaded. The ground stays the SAME ground
    // (heights, masks, hence materials and scatter) through the
    // crossing; the distance eviction in publishTiles prunes them like
    // any tile. The fresh streamer is told what it already holds (its
    // published set starts empty) and reads only the rest.
    {
        const sptr<const render::TerrainBase> authored =
            world::buildTerrainBase(ctx.forms, ctx.assetDb);
        auto base = std::make_shared<render::TerrainBase>();
        base->regions = authored->regions;
        if (crossing && ctx.terrainBase) {
            const auto isAuthored = [&](const render::TerrainRegion& r) {
                for (const auto& a : authored->regions) {
                    if (a->originX == r.originX && a->originZ == r.originZ &&
                        a->width == r.width && a->height == r.height) {
                        return true;
                    }
                }
                return false;
            };
            u32 kept = 0;
            for (const auto& rp : ctx.terrainBase->regions) {
                const render::TerrainRegion& r = *rp;
                if (isAuthored(r)) {
                    continue;
                }
                base->regions.push_back(rp);
                ++kept;
                if (streamer_) {
                    const f32 tile = streamer_->tileSize();
                    streamer_->markPublished(
                        static_cast<i32>(std::floor(
                            (r.originX + r.spanX() * 0.5f) / tile)),
                        static_cast<i32>(std::floor(
                            (r.originZ + r.spanZ() * 0.5f) / tile)));
                }
            }
            LOG_INFO("Sandbox terrain: {} resident slice(s) kept across the "
                     "line",
                     kept);
        } else {
            lakes_.clear();
            rivers_.clear();
        }
        base->buildIndex();
        ctx.terrainBase = base;
        params.base = ctx.terrainBase;
    }
    publishWaterBodies(ctx);
    params.snowLine = ctx.activeSnowLine;
    ctx.resetWorldTransients();
    republishWorld(ctx);
}

void SandboxWorldController::restoreAuthoredWorld(const SandboxContext& ctx) {
    render::TerrainParams& params = ctx.terrainParams;
    spawnValid_ = false;
    params.sandbox = nullptr;
    params.paths.reset();
    ctx.activeSnowLine = ctx.tuning.snowLine;
    villagePlan_.reset();
    dungeonPlan_.reset();
    streamer_.reset();
    ctx.renderer.setStreamingHold(false);
    lakes_.clear();
    rivers_.clear();
    mapLakes_.clear();
    mapLakesValid_ = false;
    lakeRefreshFocusValid_ = false;
    // Back to the authored layers only.
    ctx.terrainBase = world::buildTerrainBase(ctx.forms, ctx.assetDb);
    params.base = ctx.terrainBase;
    publishWaterBodies(ctx);
    // The sim window runs here too (authored lakes pinned, rain,
    // the player's springs) — without the sandbox's master-network
    // inflows, which would answer for another world.
    ctx.renderer.waterSystem().setSimSources({});
    params.snowLine = ctx.activeSnowLine;
    republishWorld(ctx);
}

void SandboxWorldController::publishWaterBodies(const SandboxContext& ctx) {
    auto next = std::make_shared<render::WaterBodies>(
        *world::buildWaterBodies(ctx.forms, ctx.tuning.seaLevel));
    // Baked lakes + river ribbons are the OUTSIDE-WINDOW water (and
    // the fallback while the sim spins up): the real-time windowed
    // sim (option C, docs/PAYSAGE.md §2.3) owns everything near the
    // camera and replaces these per fragment inside its trusted rect.
    for (const render::terraingen::Lake& lake : lakes_) {
        render::LakeSurface surface;
        surface.level = lake.level;
        surface.minX = lake.minX;
        surface.minZ = lake.minZ;
        surface.maxX = lake.maxX;
        surface.maxZ = lake.maxZ;
        surface.maskWidth = lake.maskWidth;
        surface.maskHeight = lake.maskHeight;
        surface.maskTexel = lake.maskTexel;
        surface.mask = lake.mask;
        next->lakes.push_back(std::move(surface));
    }
    for (const render::terraingen::River& river : rivers_) {
        render::RiverSurface surface;
        surface.headType = river.headType;
        surface.headIsSource = river.headIsSource;
        surface.flowSpeed =
            render::terraingen::riverFlowSpeedForTier(river.tier);
        surface.minX = surface.minZ = 1.0e30f;
        surface.maxX = surface.maxZ = -1.0e30f;
        for (const render::terraingen::RiverPoint& pt : river.points) {
            render::RiverNode node;
            node.x = pt.x;
            node.z = pt.z;
            node.surface = pt.surface;
            node.halfWidth = pt.halfWidth;
            node.area = pt.area;
            surface.nodes.push_back(node);
            surface.minX = glm::min(surface.minX, pt.x - pt.halfWidth);
            surface.maxX = glm::max(surface.maxX, pt.x + pt.halfWidth);
            surface.minZ = glm::min(surface.minZ, pt.z - pt.halfWidth);
            surface.maxZ = glm::max(surface.maxZ, pt.z + pt.halfWidth);
        }
        if (surface.nodes.size() >= 2) {
            next->rivers.push_back(std::move(surface));
        }
    }
    ctx.waterBodies = next;
    ctx.renderer.waterSystem().setBodies(ctx.waterBodies);
    // The scatter rules read the same set (underLocalWater): no trees
    // or grass under altitude lakes/rivers. Same immutable-publish
    // contract as base/patches.
    ctx.terrainParams.water = ctx.waterBodies;
    if (!next->lakes.empty() || !next->rivers.empty()) {
        LOG_INFO("Water: {} lake(s), {} river(s)", next->lakes.size(),
                 next->rivers.size());
    }
}

bool SandboxWorldController::refreshLakes(const Vec3& focus) {
    if (!mapLakesValid_ || !streamer_) {
        return false;
    }
    const f32 evict = streamer_->tileSize() * 2.5f;
    // Identity = the exact header fields both copies read from the
    // same .twb bytes (one hydrology per map: one level per basin).
    const auto sameLake = [](const render::terraingen::Lake& a,
                             const render::terraingen::Lake& b) {
        return a.level == b.level && a.minX == b.minX && a.minZ == b.minZ &&
               a.maxX == b.maxX && a.maxZ == b.maxZ;
    };
    vector<render::terraingen::Lake> next;
    // Residents of a PREVIOUS map kept across a crossing are not in
    // this map's registry: they stay, under the same bbox eviction.
    for (const render::terraingen::Lake& lake : lakes_) {
        bool governed = false;
        for (const render::terraingen::Lake& reg : mapLakes_) {
            if (sameLake(lake, reg)) {
                governed = true;
                break;
            }
        }
        if (!governed && lakeBboxDistance(lake, focus) <= evict) {
            next.push_back(lake);
        }
    }
    for (const render::terraingen::Lake& lake : mapLakes_) {
        if (lakeBboxDistance(lake, focus) <= evict) {
            next.push_back(lake);
        }
    }
    bool changed = next.size() != lakes_.size();
    if (!changed) {
        for (size_t i = 0; i < next.size(); ++i) {
            if (!sameLake(next[i], lakes_[i])) {
                changed = true;
                break;
            }
        }
    }
    if (changed) {
        lakes_ = std::move(next);
    }
    lastLakeRefreshFocus_ = focus;
    lakeRefreshFocusValid_ = true;
    return changed;
}

void SandboxWorldController::update(const SandboxContext& ctx,
                                    const Vec3& focus) {
    if (!streamer_) {
        return;
    }
    // Drain the WHOLE mailbox, publish once: N tiles used to mean N
    // water rebuilds, N collision rebuilds and N queue passes.
    vector<TerrainBakeStreamer::PublishedTile> batch;
    streamer_->update(focus,
                      [&batch](TerrainBakeStreamer::PublishedTile&& tile) {
                          batch.push_back(std::move(tile));
                      });
    // Map-wide lake registry: lands once per map, then membership
    // follows the focus (bbox distance) even between tile events —
    // a lake must be pinnable wherever the player stands on it,
    // not only while its owner slice is published.
    vector<render::terraingen::Lake> registry;
    bool lakesChanged = false;
    if (streamer_->takeMapLakes(registry)) {
        mapLakes_ = std::move(registry);
        mapLakesValid_ = true;
        LOG_INFO("Sandbox water: map lake registry loaded "
                 "({} lakes)",
                 mapLakes_.size());
        lakesChanged = refreshLakes(focus);
    } else if (mapLakesValid_ &&
               (!lakeRefreshFocusValid_ ||
                glm::max(std::abs(focus.x - lastLakeRefreshFocus_.x),
                         std::abs(focus.z - lastLakeRefreshFocus_.z)) >
                    512.0f)) {
        lakesChanged = refreshLakes(focus);
    }
    if (!batch.empty()) {
        publishTiles(ctx, std::move(batch), focus);
    } else if (lakesChanged) {
        publishWaterBodies(ctx);
        // A lakes-only arrival (registry landing, membership
        // refresh) changes the WATER under chunks that were
        // meshed and scattered before it: without a re-scatter,
        // trees and grass placed on a then-dry bed stand in the
        // new sheet until the chunk re-streams, and without a
        // re-mesh the coarse LODs keep bridging the sheet
        // (meshHeight reads the water). Ground is untouched;
        // both queues are bounded to resident chunks a lake
        // actually covers.
        const f32 reach =
            static_cast<f32>(ctx.tuning.terrainViewRadius + 1) * 64.0f;
        vector<u64> scatterKeys;
        for (const auto& lake : lakes_) {
            // Grown by the coarsest LOD's spacing: a vertex that far
            // from the sheet still reaches it.
            constexpr f32 kMeshReach = 16.0f;
            forEachChunkWithinReach(
                Rect { lake.minX - kMeshReach, lake.minZ - kMeshReach,
                       lake.maxX + kMeshReach, lake.maxZ + kMeshReach },
                focus, reach, [&](u64 key) { scatterKeys.push_back(key); });
        }
        ctx.renderer.requestRescatter(scatterKeys);
        ctx.renderer.requestRemesh(scatterKeys);
    }
    updateSimOwnerRect(ctx, focus);
}

void SandboxWorldController::updateSimOwnerRect(const SandboxContext& ctx,
                                                const Vec3& focus) {
    const auto& sandbox = ctx.terrainParams.sandbox;
    if (!streamer_ || !sandbox || !sandbox->grid.valid || !ctx.terrainBase) {
        return;
    }
    const f32 tile = streamer_->tileSize();
    const f32 size = sandbox->grid.mapSize;
    const i32 tps = static_cast<i32>(std::lround(size / tile));
    // The resident slices (a slice's region is its tile plus the overlap
    // margin on every side).
    vector<std::pair<i32, i32>> resident;
    for (const auto& rp : ctx.terrainBase->regions) {
        const render::TerrainRegion& r = *rp;
        if (std::abs(r.spanX() - r.spanZ()) < 1.0f && r.spanX() >= tile &&
            r.spanX() < tile * 1.25f) {
            resident.push_back(
                { static_cast<i32>(std::floor(
                      (r.originX + r.spanX() * 0.5f) / tile)),
                  static_cast<i32>(std::floor(
                      (r.originZ + r.spanZ() * 0.5f) / tile)) });
        }
    }
    const auto held = [&](i32 tx, i32 tz) {
        for (const auto& t : resident) {
            if (t.first == tx && t.second == tz) {
                return true;
            }
        }
        return false;
    };
    // What the live window and its frozen neighbours can reach.
    constexpr f32 kReach = 640.0f;
    const i32 fx0 = static_cast<i32>(std::floor((focus.x - kReach) / tile));
    const i32 fx1 = static_cast<i32>(std::floor((focus.x + kReach) / tile));
    const i32 fz0 = static_cast<i32>(std::floor((focus.z - kReach) / tile));
    const i32 fz1 = static_cast<i32>(std::floor((focus.z + kReach) / tile));
    const i32 ax0 = mapX_ * tps;
    const i32 ax1 = ax0 + tps - 1;
    const i32 az0 = mapZ_ * tps;
    const i32 az1 = az0 + tps - 1;
    // A side grows when every slice past it that the reach touches is
    // resident.
    const auto sideX = [&](i32 tx) {
        if (tx < fx0 || tx > fx1) {
            return false;
        }
        bool any = false;
        for (i32 tz = glm::max(fz0, az0); tz <= glm::min(fz1, az1); ++tz) {
            if (!held(tx, tz)) {
                return false;
            }
            any = true;
        }
        return any;
    };
    const auto sideZ = [&](i32 tz) {
        if (tz < fz0 || tz > fz1) {
            return false;
        }
        bool any = false;
        for (i32 tx = glm::max(fx0, ax0); tx <= glm::min(fx1, ax1); ++tx) {
            if (!held(tx, tz)) {
                return false;
            }
            any = true;
        }
        return any;
    };
    bool west = sideX(ax0 - 1);
    bool east = sideX(ax1 + 1);
    bool north = sideZ(az0 - 1);
    bool south = sideZ(az1 + 1);
    // A corner: both sides grown put the diagonal slice in the rect; if
    // it is not resident, only the side nearer the focus grows.
    const auto corner = [&](bool& sideA, i32 tx, f32 lineX, bool& sideB,
                            i32 tz, f32 lineZ) {
        if (sideA && sideB && !held(tx, tz)) {
            (std::abs(focus.x - lineX) <= std::abs(focus.z - lineZ) ? sideB
                                                                    : sideA) =
                false;
        }
    };
    const f32 minX = static_cast<f32>(mapX_) * size;
    const f32 minZ = static_cast<f32>(mapZ_) * size;
    corner(west, ax0 - 1, minX, north, az0 - 1, minZ);
    corner(east, ax1 + 1, minX + size, north, az0 - 1, minZ);
    corner(west, ax0 - 1, minX, south, az1 + 1, minZ + size);
    corner(east, ax1 + 1, minX + size, south, az1 + 1, minZ + size);
    const Vec4 rect { minX - (west ? tile : 0.0f), minZ - (north ? tile : 0.0f),
                      minX + size + (east ? tile : 0.0f),
                      minZ + size + (south ? tile : 0.0f) };
    if (rect != simOwnerRect_) {
        simOwnerRect_ = rect;
        ctx.renderer.waterSystem().setSimOwnerRect(rect.x, rect.y, rect.z,
                                                   rect.w);
        LOG_INFO("Sandbox water: the sim owns x {:.0f}..{:.0f}, z "
                 "{:.0f}..{:.0f}",
                 rect.x, rect.z, rect.y, rect.w);
    }
}

void SandboxWorldController::publishTiles(
    const SandboxContext& ctx,
    vector<TerrainBakeStreamer::PublishedTile>&& tiles, const Vec3& focus) {
    // Section marks for the publish-spike breakdown logged at the end —
    // the numbers that order the incremental-invalidation work
    // (docs/archive/chantiers/CPU-PERF.md).
    const core::TimePoint publishStart = core::clockNow();
    core::TimePoint mark = publishStart;
    const auto sectionMs = [&mark] {
        const f64 ms = core::millisecondsSince(mark);
        mark = core::clockNow();
        return ms;
    };
    auto next = std::make_shared<render::TerrainBase>();
    if (ctx.terrainBase) {
        next->regions = ctx.terrainBase->regions;
    }
    // Changed rects (published AND evicted) feed the content-event ring
    // and the intersection gates below.
    vector<Rect> changedRects;
    // Bounded residency (sandbox streaming only): drop far-behind tiles;
    // the streamer re-requests them on the way back. Editor previews
    // (no streamer) keep every published region.
    if (streamer_) {
        const f32 tileSize = streamer_->tileSize();
        const f32 evict = tileSize * 2.5f;
        std::erase_if(next->regions,
                      [&](const sptr<const render::TerrainRegion>& rp) {
                          const render::TerrainRegion& r = *rp;
                          const f32 cx = r.originX + r.spanX() * 0.5f;
                          const f32 cz = r.originZ + r.spanZ() * 0.5f;
                          const bool out = std::abs(cx - focus.x) > evict ||
                                           std::abs(cz - focus.z) > evict;
                          if (out) {
                              streamer_->forgetTile(
                                  static_cast<i32>(std::floor(cx / tileSize)),
                                  static_cast<i32>(std::floor(cz / tileSize)));
                              changedRects.push_back(
                                  { r.originX, r.originZ,
                                    r.originX + r.spanX(),
                                    r.originZ + r.spanZ() });
                          }
                          return out;
                      });
        // The water follows the regions out: the flat lake/river
        // arrays used to grow forever, and every swim query and
        // reconcile scanned them all. Lakes: registry-driven selection
        // once the map scan landed (bbox distance — a big lake stays
        // while the player is anywhere ON it); the bbox fallback below
        // covers the frames before the scan.
        if (mapLakesValid_) {
            refreshLakes(focus);
        } else {
            std::erase_if(lakes_, [&](const render::terraingen::Lake& lake) {
                return lakeBboxDistance(lake, focus) > evict;
            });
        }
        std::erase_if(rivers_, [&](const render::terraingen::River& river) {
            if (river.points.empty()) {
                return true;
            }
            const Rect b = riverBounds(river);
            return std::abs((b.minX + b.maxX) * 0.5f - focus.x) > evict ||
                   std::abs((b.minZ + b.maxZ) * 0.5f - focus.z) > evict;
        });
    }
    const f64 evictMs = sectionMs();
    const size_t firstNew = next->regions.size();
    for (TerrainBakeStreamer::PublishedTile& tile : tiles) {
        next->regions.emplace_back(std::make_shared<render::TerrainRegion>(
            std::move(tile.region)));
        const i32 tps = kMapTilesPerSide;
        const auto mapOf = [tps](i32 t) {
            return t >= 0 ? t / tps : -((-t + tps - 1) / tps);
        };
        if (mapOf(tile.tx) != mapX_ || mapOf(tile.tz) != mapZ_) {
            // A neighbour's slice: its lakes are in no registry of this
            // map. Each once (a lake reaches several slices, and a slice
            // comes back after an eviction).
            for (render::terraingen::Lake& lake : tile.lakes) {
                bool known = false;
                for (const render::terraingen::Lake& have : lakes_) {
                    known = known ||
                            (have.level == lake.level &&
                             have.minX == lake.minX && have.minZ == lake.minZ &&
                             have.maxX == lake.maxX && have.maxZ == lake.maxZ);
                }
                if (!known) {
                    lakes_.push_back(std::move(lake));
                }
            }
        } else if (!mapLakesValid_) {
            // Pre-registry fallback only: once the map scan landed,
            // refreshLakes owns lake membership (a tile's lakes are a
            // subset of the registry — inserting them here would
            // duplicate the sheets).
            lakes_.insert(lakes_.end(), tile.lakes.begin(), tile.lakes.end());
        }
        rivers_.insert(rivers_.end(),
                       std::make_move_iterator(tile.rivers.begin()),
                       std::make_move_iterator(tile.rivers.end()));
    }
    for (size_t r = firstNew; r < next->regions.size(); ++r) {
        const render::TerrainRegion& region = *next->regions[r];
        changedRects.push_back({ region.originX, region.originZ,
                                 region.originX + region.spanX(),
                                 region.originZ + region.spanZ() });
    }
    next->buildIndex(); // regions final: per-sample scans go O(bucket)
    ctx.terrainBase = next;
    ctx.terrainParams.base = next;
    // The stamp bump + its scoped events (contentTouchedSince contract:
    // every bump records its rects).
    {
        render::TerrainParams& params = ctx.terrainParams;
        const u64 stamp = params.contentStamp + 1;
        for (const Rect& rect : changedRects) {
            params.contentEvents.push(stamp, rect.minX, rect.minZ, rect.maxX,
                                      rect.maxZ);
        }
        ++params.contentStamp; // FarTerrain/far-water rebake (unscoped)
    }
    ctx.renderer.setStreamingHold(false); // base regions exist: rings may stream
    // Remesh AND re-scatter the resident chunks the new regions cover
    // within the view ring (the deferred queues skip chunks that are
    // not resident). Both queues, like the sculpt commit:
    // grass/vegetation baked before the tile landed sit on the OLD
    // heights — without the scatter pass they float over the new ground.
    const f32 reach =
        static_cast<f32>(ctx.tuning.terrainViewRadius + 1) * 64.0f;
    vector<u64> rebuildKeys;
    for (size_t r = firstNew; r < next->regions.size(); ++r) {
        const render::TerrainRegion& region = *next->regions[r];
        forEachChunkWithinReach(
            Rect { region.originX, region.originZ,
                   region.originX + region.spanX(),
                   region.originZ + region.spanZ() },
            focus, reach, [&](u64 key) { rebuildKeys.push_back(key); });
    }
    ctx.renderer.requestRemesh(rebuildKeys);
    ctx.renderer.requestRescatter(rebuildKeys);
    // Horizon table: only when a changed region reaches the occlusion
    // rays (camera square of the view reach).
    const auto anyRectIntersects = [&](f32 minX, f32 minZ, f32 maxX,
                                       f32 maxZ) {
        for (const Rect& rect : changedRects) {
            if (rect.maxX >= minX && rect.minX <= maxX && rect.maxZ >= minZ &&
                rect.minZ <= maxZ) {
                return true;
            }
        }
        return false;
    };
    if (anyRectIntersects(focus.x - reach, focus.z - reach, focus.x + reach,
                          focus.z + reach)) {
        ctx.renderer.invalidateOcclusion();
    }
    const f64 regionsMs = sectionMs();
    rebuildCollision(ctx, /*onlyIfBuilt=*/true);
    ctx.snapCellEntities();
    const f64 collisionMs = sectionMs();
    // (The cross-tile duplicate-lake suppression lived here: one
    // hydrology per MAP gives every basin a single identity — there is
    // nothing left to dedupe.)
    const f64 dedupeMs = sectionMs();
    // (The runtime lake re-validation lived here: the in-bake
    // reconcile now sees past a slice's rect through the map fallback,
    // and slices of one map are carve-coherent — the belt is gone with
    // the divergence it guarded.)
    const f64 reconcileMs = sectionMs();
    publishWaterBodies(ctx);
    // Fresh regions changed the ground under the sim window — it
    // re-samples on its next step job. Scoped: a publish that never
    // reaches the 512 m window keeps the sim (and its breadcrumb cache)
    // untouched.
    bool simTouched = false;
    for (const Rect& rect : changedRects) {
        if (ctx.renderer.waterSystem().simWindowIntersects(
                rect.minX, rect.minZ, rect.maxX, rect.maxZ)) {
            simTouched = true;
            break;
        }
    }
    if (simTouched) {
        ctx.renderer.waterSystem().notifySimGroundChanged();
    }
    const f64 republishMs = sectionMs();
    LOG_INFO("Sandbox terrain: {} tile(s) published ({} lakes, {} "
             "rivers resident)",
             tiles.size(), lakes_.size(), rivers_.size());
    LOG_INFO("publish breakdown: {:.1f} ms total — evict {:.1f} | "
             "regions {:.1f} | collision {:.1f} | dedupe {:.1f} | "
             "reconcile {:.1f} | republish {:.1f}",
             core::millisecondsSince(publishStart), evictMs, regionsMs,
             collisionMs, dedupeMs, reconcileMs, republishMs);
}

void SandboxWorldController::finalizeSpawn(const SandboxContext& ctx,
                                           f32 spawnSearchRadius) {
    // Called ONCE by the warmup, after the whole spawn ring (terrain AND
    // water) is published: no per-publish re-checks, no ordering races
    // with neighbour-owned lakes.
    if (!ctx.sandboxActive || !spawnValid_) {
        return;
    }
    const render::TerrainParams& params = ctx.terrainParams;
    // The search must stay INSIDE the active map's rect: a crossing
    // arrival sits meters from the line, the previous map's kept
    // slices make the far side look dry and trustworthy, and a spawn
    // relocated across the line is immediately bounced back by the
    // crossing detector (travel ping-pong, measured on a west line).
    // Inset past the detector's 8 m hysteresis.
    const auto& sandboxParams = params.sandbox;
    const bool bounded = sandboxParams && sandboxParams->grid.valid;
    const f32 mapSize = bounded ? sandboxParams->grid.mapSize : 0.0f;
    const f32 rectMinX = static_cast<f32>(mapX_) * mapSize;
    const f32 rectMinZ = static_cast<f32>(mapZ_) * mapSize;
    constexpr f32 kRectInset = 16.0f;
    const auto inActiveMap = [&](f32 x, f32 z) {
        return !bounded || (x >= rectMinX + kRectInset &&
                            x <= rectMinX + mapSize - kRectInset &&
                            z >= rectMinZ + kRectInset &&
                            z <= rectMinZ + mapSize - kRectInset);
    };
    const auto wetAt = [&](f32 x, f32 z, f32& outH) {
        outH = render::terrain::height(params, x, z);
        if (!ctx.terrainBase || !ctx.terrainBase->regionAt(x, z)) {
            return true; // unbaked ground is not a trustworthy spot
        }
        if (outH < params.seaLevel + 2.0f) {
            return true;
        }
        return ctx.waterBodies &&
               render::terrain::waterSurfaceAt(*ctx.waterBodies, x, z,
                                               outH + 1.0f)
                   .has_value();
    };
    f32 ground = 0.0f;
    if (wetAt(spawn_.x, spawn_.z, ground)) {
        // Reach past the largest flood basins (they span kilometers in
        // the compressed world) — a failed search keeps the old spot
        // and logs, never silently.
        bool relocated = false;
        for (f32 radius = 60.0f; radius <= spawnSearchRadius && !relocated;
             radius += 60.0f) {
            for (u32 k = 0; k < 12 && !relocated; ++k) {
                const f32 angle = static_cast<f32>(k) * (6.2831853f / 12.0f);
                const f32 x = spawn_.x + std::cos(angle) * radius;
                const f32 z = spawn_.z + std::sin(angle) * radius;
                if (inActiveMap(x, z) && !wetAt(x, z, ground)) {
                    spawn_ = { x, ground, z };
                    relocated = true;
                }
            }
        }
        if (relocated) {
            LOG_INFO("Sandbox spawn was wet on the baked terrain: "
                     "moved to ({:.0f}, {:.0f})",
                     spawn_.x, spawn_.z);
        } else {
            LOG_WARN("Sandbox spawn: no dry baked ground within 6 km — "
                     "keeping the probed spot");
        }
    } else {
        // Dry — re-seat on the exact baked ground level (the analytic
        // probe guessed it).
        spawn_.y = ground;
    }
    ctx.placeStartCamera();
}

} // namespace game
