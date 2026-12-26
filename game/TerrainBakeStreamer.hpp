#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "engine/core/ConcurrentQueue.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/render/landscape/WaterSystem.hpp"
#include "game/MapBaker.hpp"
#include "engine/terrain/generation/TileBake.hpp"

namespace game {

// Water sidecar next to a slice's .trg (lakes with their basin masks +
// river polylines) — the streamer's cache format, shared with the map
// baker (docs/PAYSAGE.md §1.1).
bool writeWaterFile(const std::filesystem::path& path,
                    const vector<render::terraingen::Lake>& lakes,
                    const vector<render::terraingen::River>& rivers);
bool readWaterFile(const std::filesystem::path& path,
                   vector<render::terraingen::Lake>& lakes,
                   vector<render::terraingen::River>& rivers);

// The far-water provider's data pass: the lakes/rivers of every cached
// .twb of the active map inside the square (baked slices keep their
// REAL water even far away), plus the master-network fleuves wherever
// no slice is cached yet. Pure and worker-callable: file reads + the
// memoized master network. Lakes are downsampled to ~64 m coarse masks.
// `grid`: the border-transition lattice — master-fleuve ribbons are
// cut where a border reshaped the analytic ground they were routed on
// (a sea arm drowned it, or a range buried it), so no course floats
// over a channel the fallback terrain shows drowned. `farGround`: the
// ground the FarTerrain draws (sandboxFallbackHeight — the continent
// overviews past the baked maps); the master ribbons are seated on it,
// since their routed surface is the flood of a bowl the continent
// pierce drained (tens of metres over the floor, measured). Null =
// the routed surfaces as they are (the A/B, and the report's "before").
render::WaterSystem::FarWaterSet collectFarWater(
    const std::filesystem::path& cacheRoot, i32 mapX, i32 mapZ,
    f32 tileSize,
    const render::terraingen::ProceduralControlParams& controls,
    const render::terraingen::MacroParams& macro,
    const render::terraingen::MasterNetworkParams& net,
    const render::terraingen::MapGridSpec& grid,
    const render::terraingen::RiverWidthLaw& law, f32 pinHalfWidth,
    f32 seaLevel, f32 cx, f32 cz, f32 halfSpan,
    const render::SandboxTerrain* farGround);

// A map's hydrology window reaches past its rect, so its lakes' masks
// overshoot the map line — where the NEIGHBOUR map has its OWN
// hydrology (divergent window: its own basins, its own piercings).
// One authority per point: wherever a .twb is read for runtime display
// (near set, map-lake registry, far set, minimap), a lake's wet cells
// are clipped to its map's rect. Cells outside turn dry (bbox and mask
// frame kept — identity-stable for the runtime dedup); a lake left
// with no wet cell is dropped. Authored maskless ponds pass through.
void clipLakesToMapRect(vector<render::terraingen::Lake>& lakes,
                        f32 rectMinX, f32 rectMinZ, f32 rectSize);

// Point query on a far-water set: inside a coarse lake mask or within
// a fleuve ribbon's half-width. The spawn probe's water oracle before
// any slice of the map is published (sea level is the caller's).
bool farWaterWetAt(const render::WaterSystem::FarWaterSet& set, f32 x,
                   f32 z);

// Bounded-map streaming (chantier CARTES M1.4, docs/PAYSAGE.md §1.1):
// slices are READ from <cacheDir>/map_<mx>_<mz>/ — a request into an
// unbaked map defers the tile and kicks ONE background map bake
// (game::bakeMap on a worker; the deferred tiles occupy no worker,
// so the bake's own slice jobs cannot starve). Requests outside the
// active map rect are dropped (the M3.2 clamp — ringStatus counts
// only in-rect tiles or the warmup gate never completes at a rim).
// Namespace-scope (not nested): AppleClang rejects a nested struct's
// default member initializers used by an in-class `= {}` default arg.
struct MapStreamConfig {
    i32 tilesPerSide { kMapTilesPerSide };
    i32 mapX { 0 }; // the active map
    i32 mapZ { 0 };
    // Border transitions on (the grid spec derives from the
    // world seed + lattice in the ctor).
    bool borders { true };
};

// Bounded-map slice streamer (chantier CARTES; the windowed per-tile
// bake path died in M1.5b): slices of the ACTIVE map are READ from the
// map cache on workers and handed to the scene for publication into
// TerrainParams.base; a request into an unbaked map defers the tile
// and kicks ONE background game::bakeMap. Same mailbox pattern as
// TerrainCollision: workers push, the frame thread drains — the ECS
// world and the GPU never leave the main thread.
// Near a map line the slices of the NEIGHBOUR map within reach are read
// the same way once that map is baked (the approach prefetch bakes it):
// the ground and the water past the line are then the neighbour's own,
// resident like the active map's, before the crossing. An unbaked
// neighbour publishes nothing (its overview and far water stand in).
class TerrainBakeStreamer {
public:
    struct PublishedTile {
        render::TerrainRegion region;
        vector<render::terraingen::Lake> lakes;
        vector<render::terraingen::River> rivers;
        i32 tx { 0 };
        i32 tz { 0 };
        // Set by the worker whose slice could not be read: the streamer
        // keeps it (never handed to publish()).
        bool unreadable { false };
    };

    using MapStreamConfig = game::MapStreamConfig;

    TerrainBakeStreamer(const render::terraingen::TileBakeParams& params,
                        std::filesystem::path cacheDir,
                        core::JobSystem* jobs = nullptr,
                        MapStreamConfig map = {});

    // Converges the desired tile set around `focus` (its tile + any tile
    // within prefetch reach), drains finished bakes into `publish` on the
    // calling (frame) thread. Without a JobSystem, bakes run synchronous
    // — headless tests only.
    void update(const Vec3& focus,
                const std::function<void(PublishedTile&&)>& publish);

    u32 publishedCount() const {
        return static_cast<u32>(published.size());
    }
    // Tiles requested but not yet handed to publish() — the loading
    // gate holds on this while the map bakes.
    u32 pendingCount() const {
        return static_cast<u32>(pending.size());
    }

    // Ring completeness around `focus`: how many tiles the prefetch
    // square needs there vs how many are published. The warmup state
    // machine (boot, travel, the spectator catch-up bar) reads this —
    // ONE source for "is this place generated". A slice given up on
    // (unreadable after its map was baked again) counts as published:
    // the veil lifts on the overview's ground rather than never.
    struct RingStatus {
        u32 needed { 0 };
        u32 published { 0 };
    };
    RingStatus ringStatus(const Vec3& focus) const;
    // The slice under (x, z) is published: the ground read there is the
    // baked one, the same every session.
    bool publishedAt(f32 x, f32 z) const {
        return published.count(
                   keyOf(static_cast<i32>(std::floor(x / params.tileSize)),
                         static_cast<i32>(std::floor(z / params.tileSize)))) != 0;
    }
    f32 tileSize() const { return params.tileSize; }

    // The active map's WHOLE lake set, read once from the cache the
    // first time the map proves baked. A lake lives in ONE slice's
    // .twb (the one holding its bbox center), so per-tile transport
    // loses every lake whose owner slice is beyond prefetch reach
    // while the player stands over a far arm — the scene selects from
    // this registry by distance to the lake's BBOX instead. Returns
    // true once, when the worker's read lands.
    bool takeMapLakes(vector<render::terraingen::Lake>& out) {
        return mapLakesBuilt->tryPop(out);
    }
    // The active map is not on disk yet: its slices wait for the
    // background bake.
    bool activeMapBaking() const { return !deferredForMap.empty(); }
    // True once, the frame the active map's background bake proved
    // landed: what a cold map could not be read for at the swap (its
    // overview, its settlements) is on disk from here on.
    bool takeMapLanded() { return std::exchange(mapLanded, false); }
    // The scene evicted this tile's region: re-request it on return.
    void forgetTile(i32 tx, i32 tz) { published.erase(keyOf(tx, tz)); }
    // The scene already holds this tile's region (a slice kept across a
    // crossing): not read again while it stays.
    void markPublished(i32 tx, i32 tz);

    // Background-bakes ANOTHER map (the approach prefetch, chantier
    // CARTES M4.3): the player nearing a rim warms the neighbour so the
    // crossing costs a fade, not a bake. Shares the one-bake-in-flight
    // gate with the active map. No-op when already baked or busy.
    void prefetchMap(i32 mapX, i32 mapZ);

    // Bakes a map of a world nobody is in yet, through the same gate: the
    // streamer that later makes it the active one waits for this bake, or
    // finds it done. false = another bake holds the gate, ask again.
    static bool bakeAhead(const render::terraingen::TileBakeParams& params,
                          const std::filesystem::path& cacheDir,
                          core::JobSystem& jobs, const MapStreamConfig& map);

    // How many times a streamer bakes its active map before it gives
    // up on the slices that wait for it.
    static constexpr u32 kMapBakeAttempts = 2;

private:
    static u64 keyOf(i32 tx, i32 tz) {
        return (static_cast<u64>(static_cast<u32>(tx)) << 32) |
               static_cast<u64>(static_cast<u32>(tz));
    }
    void request(i32 tx, i32 tz);
    // Reads the active map's lake registry on a worker, once (the map
    // must be baked).
    void requestMapLakes();
    // Is neighbour map (mapX, mapZ) baked and valid? A "no" is asked
    // again only after a pause (a manifest read each).
    bool neighbourBaked(i32 mapX, i32 mapZ);
    // Starts the background bake of a map; false when a bake is already
    // in flight (any map, any streamer).
    bool kickMapBake(i32 mapX, i32 mapZ);
    // The deferred slices of the active map: read once its manifest
    // stands, its bake started (again, after one that left no manifest)
    // while attempts remain, given up on after the last.
    void serviceDeferred();
    // A slice a worker could not read.
    void onUnreadable(i32 tx, i32 tz);

    render::terraingen::TileBakeParams params;
    std::filesystem::path cacheDir;
    core::JobSystem* jobs { nullptr };
    MapStreamConfig map;
    // Tiles waiting for their map's bake to land (main thread only).
    std::unordered_set<u64> deferredForMap;
    // One map bake in flight, ever — for the PROCESS, not the streamer
    // (a streamer is made anew at each map entry while the bake its
    // predecessor started still runs): the worker clears it.
    std::shared_ptr<std::atomic<bool>> mapBaking;
    u32 manifestCheckCountdown { 0 };
    u32 activeBakeAttempts { 0 };
    // Slices given up on: never asked again, counted as published.
    std::unordered_set<u64> unreadable;
    bool mapLanded { false };
    std::unordered_set<u64> bakedNeighbours;
    std::unordered_map<u64, u32> neighbourRecheck; // updates to wait
    f32 prefetchReach { 1408.0f }; // beyond the view ring, before FarTerrain
    Vec3 lastFocus { 0.0f };       // for the heading-biased request order
    // Workers push, the frame thread drains; shared_ptr so in-flight
    // bakes outlive a teardown harmlessly (TerrainCollision postmortem).
    std::shared_ptr<core::ConcurrentQueue<PublishedTile>> built;
    // The map-wide lake registry read (one payload per streamer life).
    std::shared_ptr<
        core::ConcurrentQueue<vector<render::terraingen::Lake>>>
        mapLakesBuilt {
            std::make_shared<core::ConcurrentQueue<
                vector<render::terraingen::Lake>>>()
        };
    bool mapLakesRequested { false };
    std::unordered_set<u64> published;
    std::unordered_set<u64> pending;
    void drain(const std::function<void(PublishedTile&&)>& publish);
};

} // namespace game
