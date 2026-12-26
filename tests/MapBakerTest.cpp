#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>

#include "MapWorldFixture.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "game/MapBaker.hpp"
#include "game/TerrainBakeStreamer.hpp"

// The production path end to end (docs/PAYSAGE.md §7.3, palier B1):
// game::bakeMap on a small bounded map, its cache as the streamer and
// the diagnostics read it, and the content hash that every tuning
// brick re-pins. A 2x2-slice map (8 km, borders on) — the same recipe
// as the 24 km game map, four slices instead of thirty-six.

using namespace render::terraingen;

TEST_SUITE_BEGIN("slow");

namespace {

constexpr i32 kTps = 2;

std::filesystem::path freshCacheRoot() {
    const auto root = std::filesystem::temp_directory_path() /
                      "meadows-mapbake-test" / "1337";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    return root;
}

} // namespace

TEST_CASE("map bake: cache, overview, slices, streamer and content hash") {
    const TileBakeParams params = maptest::gameLikeParams(1337);
    const auto root = freshCacheRoot();
    CHECK_FALSE(game::mapBakedAndValid(root, 0, 0, kTps, &params));

    const game::MapBakeStats stats =
        game::bakeMap(params, 0, 0, root, nullptr, kTps);
    REQUIRE_FALSE(stats.cancelled);
    REQUIRE(stats.slicesWritten == 4);
    MESSAGE("8 km map: stage-1 ", stats.stage1Seconds, " s, slices ",
            stats.sliceSeconds, " s");

    // The manifest is the contract: coords, layout, bake version AND
    // the bake key — a changed data input (sea level, recurve, seed)
    // can never be judged on this cache.
    CHECK(game::mapBakedAndValid(root, 0, 0, kTps));
    CHECK(game::mapBakedAndValid(root, 0, 0, kTps, &params));
    CHECK_FALSE(game::mapBakedAndValid(root, 0, 0, 3)); // another layout
    CHECK_FALSE(game::mapBakedAndValid(root, 1, 0, kTps));
    {
        TileBakeParams other = params;
        other.macro.seaLevel += 1.0f;
        CHECK_FALSE(game::mapBakedAndValid(root, 0, 0, kTps, &other));
        other = params;
        other.macro.recurveMid += 0.05f;
        CHECK_FALSE(game::mapBakedAndValid(root, 0, 0, kTps, &other));
        other = params;
        other.mapGrid.valid = false;
        CHECK_FALSE(game::mapBakedAndValid(root, 0, 0, kTps, &other));
        CHECK(game::mapBakeKey(params, kTps) != game::mapBakeKey(params, 3));
    }

    // The overview: the map stage-1 (map + apron) decimated to 64 m.
    const auto overview = game::loadMapOverview(game::mapCacheDir(root, 0, 0));
    REQUIRE(overview.has_value());
    const f32 mapSize = params.tileSize * static_cast<f32>(kTps);
    CHECK(overview->grid.texelSize == doctest::Approx(64.0f));
    CHECK(overview->grid.originX == doctest::Approx(-kMapApron));
    CHECK(overview->grid.originZ == doctest::Approx(-kMapApron));
    const u32 stage1N =
        static_cast<u32>((mapSize + 2.0f * kMapApron) / params.macroTexel) +
        1;
    CHECK(overview->grid.n == (stage1N - 1) / 4 + 1);
    CHECK(overview->heights.size() == overview->grid.cells());

    // Every slice reads back as the streamer publishes it.
    const maptest::MapWorld world =
        maptest::loadOrBakeMap(params, 0, 0, kTps, root, false);
    REQUIRE(world.slicesLoaded == 4);
    const u32 sliceWidth = static_cast<u32>(
        (params.tileSize + 2.0f * params.overlapMargin) / 2.0f) + 1;
    bool finite = true;
    for (const auto& region : world.tp.base->regions) {
        CHECK(region->width == sliceWidth);
        CHECK(region->height == sliceWidth);
        CHECK(region->texelSize == doctest::Approx(2.0f));
        CHECK(region->maskWidth > 2);
        for (const f32 h : region->heights) {
            finite = finite && std::isfinite(h);
        }
    }
    CHECK(finite);
    CHECK(world.sandbox->overview.size() == overview->heights.size());

    // The published ground and the overview agree to the upsampling
    // error inside the map (the fallback is the map's own truth) —
    // except across the zone walls: a 64 m overview cannot follow a
    // 240 m riser that the 16 m stage-1 holds in one texel, so the
    // worst drift is a wall's height and the gate is the SHARE of
    // samples off by more than 60 m (a few percent: the risers).
    f32 worstDrift = 0.0f;
    f32 worstX = 0.0f, worstZ = 0.0f, worstPub = 0.0f, worstOv = 0.0f;
    u32 over60 = 0, drifts = 0;
    for (f32 z = 1500.0f; z < mapSize - 1500.0f; z += 333.0f) {
        for (f32 x = 1500.0f; x < mapSize - 1500.0f; x += 333.0f) {
            const f32 pub = world.height(x, z);
            const f32 ov = world.overviewHeight(x, z);
            ++drifts;
            over60 += std::abs(pub - ov) > 60.0f;
            if (std::abs(pub - ov) > worstDrift) {
                worstDrift = std::abs(pub - ov);
                worstX = x;
                worstZ = z;
                worstPub = pub;
                worstOv = ov;
            }
        }
    }
    MESSAGE("overview vs published ground, worst drift ", worstDrift,
            " m at (", worstX, ", ", worstZ, "): published ", worstPub,
            " overview ", worstOv, "; ", over60, " of ", drifts,
            " samples over 60 m");
    CHECK(over60 * 100 <= drifts * 8);
    CHECK(worstDrift < 400.0f); // four storeys and a border range at most

    // The spawn probe finds temperate land on this map, inside the rim
    // band, on ground that is not under water.
    const auto spawn =
        render::probeMapSpawn(*world.sandbox, 0, 0, params.macro.seaLevel);
    if (spawn) {
        CHECK(world.inside(spawn->x, spawn->z, kMapBorderMountainHalf));
        CHECK(spawn->y > params.macro.seaLevel + 8.0f);
        MESSAGE("spawn probe: (", spawn->x, ", ", spawn->y, ", ", spawn->z,
                ")");
    } else {
        MESSAGE("spawn probe: no temperate candidate on this 8 km map");
    }

    // The streamer, headless: reads the cache, refuses the outside.
    game::TerrainBakeStreamer::MapStreamConfig cfg;
    cfg.tilesPerSide = kTps;
    cfg.mapX = 0;
    cfg.mapZ = 0;
    game::TerrainBakeStreamer streamer { params, root, nullptr, cfg };
    u32 published = 0;
    const auto publish = [&](game::TerrainBakeStreamer::PublishedTile&& tile) {
        CHECK(tile.region.width == sliceWidth);
        CHECK(tile.tx >= 0);
        CHECK(tile.tx < kTps);
        ++published;
    };
    streamer.update({ 0.5f * mapSize, 0.0f, 0.5f * mapSize }, publish);
    CHECK(published == 4);
    CHECK(streamer.publishedCount() == 4);
    CHECK(streamer.pendingCount() == 0);
    streamer.update({ -3.0f * params.tileSize, 0.0f, 0.5f * mapSize },
                    publish);
    CHECK(published == 4); // nothing exists beyond the map rect
    CHECK(streamer.pendingCount() == 0);

    // The content hash: the golden of the bounded map at this
    // kTileBakeVersion. A tuning brick moves it BY DESIGN and re-pins
    // it; anything else that moves it changed the terrain. ONE value for
    // every compiler and platform (docs/DETERMINISM.md): where it
    // differs, `cooker determinism-report` on both sides tells which
    // artefact diverges first.
    const u64 hash = maptest::heightsHash(world);
    MESSAGE("map heights hash: ", hash);
    CHECK(hash == 18247229989809156306ull); // kTileBakeVersion 174 / continent 20

    // The water of the map, counted off the written .twb sidecars
    // (placed ponds are a render rule, counted apart).
    {
        u32 natural = 0, ponds = 0, outlets = 0;
        for (i32 dz = 0; dz < kTps; ++dz) {
            for (i32 dx = 0; dx < kTps; ++dx) {
                char stem[64];
                std::snprintf(stem, sizeof(stem), "tile_%d_%d_v%u.twb",
                              dx, dz,
                              render::terraingen::kTileBakeVersion);
                vector<render::terraingen::Lake> lakes;
                vector<render::terraingen::River> rivers;
                if (!game::readWaterFile(
                        game::mapCacheDir(root, 0, 0) / stem, lakes,
                        rivers)) {
                    continue;
                }
                for (const auto& lake : lakes) {
                    (lake.dug ? ponds : natural) += 1;
                }
                for (const auto& river : rivers) {
                    outlets += river.sourceLake >= 0 ? 1 : 0;
                }
            }
        }
        MESSAGE("map (0,0) water: ", natural, " natural lakes, ", ponds,
                " placed ponds, ", outlets, " lake outlets");
        // Reported, not bounded: the number of natural lakes is a
        // result of the ground, not a budget.
    }

    // A slice the manifest vouches for and nobody can read: the streamer
    // bakes the map again and the slice lands, the same bytes (a bake is
    // a function of its key).
    {
        char stem[64];
        std::snprintf(stem, sizeof(stem), "tile_0_0_v%u.trg",
                      render::terraingen::kTileBakeVersion);
        const auto slicePath = game::mapCacheDir(root, 0, 0) / stem;
        const auto sizeBefore = std::filesystem::file_size(slicePath);
        std::filesystem::resize_file(slicePath, 64);
        game::TerrainBakeStreamer again { params, root, nullptr, cfg };
        u32 landed = 0;
        const auto count = [&](game::TerrainBakeStreamer::PublishedTile&&) {
            ++landed;
        };
        const Vec3 centre { 0.5f * mapSize, 0.0f, 0.5f * mapSize };
        again.update(centre, count);
        CHECK(landed == 3); // the unreadable one is held back
        CHECK(again.pendingCount() == 0);
        again.update(centre, count); // deferred, baked again, read
        CHECK(landed == 4);
        CHECK(again.ringStatus(centre).published == 4);
        CHECK(std::filesystem::file_size(slicePath) == sizeBefore);
        CHECK(game::mapBakedAndValid(root, 0, 0, kTps, &params));
    }

    // Without its manifest the map is not a map (bake cancelled or
    // interrupted): a partial dir must re-bake, never half-load.
    std::error_code ec;
    std::filesystem::remove(game::mapCacheDir(root, 0, 0) / "manifest.txt",
                            ec);
    CHECK_FALSE(game::mapBakedAndValid(root, 0, 0, kTps, &params));
    std::filesystem::remove_all(root.parent_path(), ec);
}

// The seam guard (the line rule, docs/PAYSAGE.md §1.1): two neighbour maps,
// each baked on its own against the continent ground, publish the same
// ground in the band of their shared line and the same courses across
// it — every crossing on both maps, at the same place, level and width.
// The production recipe: continent ground on, so the maps read their
// lines. The continent ground (minutes to erode) stays in the temp
// cache between runs, keyed like the game's; the maps are baked afresh.
TEST_CASE("two worlds in the making write to their own folders") {
    const auto root =
        std::filesystem::temp_directory_path() / "meadows-worlds-test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    const auto cacheBefore = masterNetworkCacheDir(0);
    setMasterNetworkCacheDirs(
        [root](u32 seed) { return root / std::to_string(seed); });
    for (const u32 seed : { 90210u, 90211u }) {
        std::filesystem::create_directories(root / std::to_string(seed), ec);
        const TileBakeParams params = maptest::gameLikeParams(seed);
        computeMasterNetwork(ProceduralControls { params.controls },
                             params.macro, params.network, 0, 0);
        u32 files = 0;
        for ([[maybe_unused]] const auto& file :
             std::filesystem::directory_iterator {
                 root / std::to_string(seed) }) {
            ++files;
        }
        CHECK(files >= 1);
    }
    setMasterNetworkCacheDir(cacheBefore);
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("map seam: two neighbour maps publish the same line") {
    TileBakeParams params = maptest::gameLikeParams(1337);
    params.continent.enabled = true;
    const auto root = std::filesystem::temp_directory_path() /
                      "meadows-mapseam-test" / "1337";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    for (const i32 mapX : { 0, 1 }) {
        std::filesystem::remove_all(game::mapCacheDir(root, mapX, 0), ec);
    }
    // The continent ground and the master network cache where the game
    // caches them: next to the maps.
    const auto cacheBefore = masterNetworkCacheDir(params.worldSeed);
    setMasterNetworkCacheDir(root);
    core::JobSystem jobs;
    for (const i32 mapX : { 0, 1 }) {
        const game::MapBakeStats stats =
            game::bakeMap(params, mapX, 0, root, &jobs, kTps);
        REQUIRE_FALSE(stats.cancelled);
        REQUIRE(stats.slicesWritten == 4);
        REQUIRE(stats.lines.size() == 4);
        MESSAGE("map (", mapX, ", 0): continent ", stats.continentSeconds,
                " s, stage-1 ", stats.stage1Seconds, " s, ring ",
                stats.ringSeconds, " s, lines ", stats.lineSeconds,
                " s, slices ", stats.sliceSeconds, " s");
    }
    setMasterNetworkCacheDir(cacheBefore);
    const auto seam = game::measureMapSeam(params, root, kTps, 0, 0, 1, 0);
    REQUIRE(seam.has_value());
    MESSAGE("seam (0,0)/(1,0): ground RMS ", seam->groundRms, " m, worst ",
            seam->groundWorst, " m at (", seam->groundWorstX, ", ",
            seam->groundWorstZ, "); ", seam->paired,
            " crossings on both maps (place ", seam->placeWorst, " m, level ",
            seam->levelWorst, " m, half-width ", seam->widthWorst,
            " m at worst), ", seam->loneFirst.size() + seam->loneSecond.size(),
            " on one map only");
    for (const auto& c : seam->loneFirst) {
        MESSAGE("crossing on the first map only at ", c.along, ": tier ",
                c.tier, ", level ", c.surface, " m, half ", c.halfWidth);
    }
    for (const auto& c : seam->loneSecond) {
        MESSAGE("crossing on the second map only at ", c.along, ": tier ",
                c.tier, ", level ", c.surface, " m, half ", c.halfWidth);
    }
    CHECK(seam->vertical);
    // The fine erosion's own residual at the band's edge (the ground
    // pass, before any water): centimetres on average, a spot under a
    // metre.
    CHECK(seam->groundRms < 0.05f);
    CHECK(seam->groundWorst < 2.0f);
    CHECK(seam->paired >= 3);
    CHECK(seam->loneFirst.empty());
    CHECK(seam->loneSecond.empty());
    CHECK(seam->placeWorst < 0.5f);
    CHECK(seam->levelWorst < 0.05f);
    CHECK(seam->widthWorst < 0.5f);
}

TEST_SUITE_END();

// The settlements sidecar keeps every wet flag: a village's terraces (2)
// must not come back as water (1), pathRunsOf judges them apart.
TEST_CASE("map settlements: the sidecar round-trips paths and wet flags") {
    const auto dir = std::filesystem::temp_directory_path() /
                     "meadows-settlements-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    Village village;
    village.x = 120.0f;
    village.z = -40.0f;
    village.levels = 2;
    village.level[0] = 50.0f;
    village.level[1] = 58.5f;
    village.hash = 77;
    MapPath path;
    path.from = 0;
    path.to = 0;
    path.tier = render::terraingen::PathTier::Chemin;
    path.length = 48.0f;
    using enum render::terraingen::PathFooting;
    const render::terraingen::PathFooting flags[] = { Terrace, Terrace, Bench, Water,
                                                     Water, Bench, Terrace };
    for (u32 i = 0; i < 7; ++i) {
        path.points.push_back({ static_cast<f32>(i) * 8.0f, 50.0f, 3.0f });
        path.footing.push_back(flags[i]);
        path.country.push_back(0.125f);
    }
    path.crossings.push_back(
        { { 28.0f, 49.0f, 3.0f }, render::terraingen::CrossingKind::FleuveFord });
    REQUIRE(game::writeMapSettlements(dir, { village }, { path }));

    vector<Village> villages;
    vector<MapPath> paths;
    REQUIRE(game::readMapSettlements(dir, villages, paths));
    REQUIRE(villages.size() == 1);
    CHECK(villages[0].levels == 2);
    CHECK(villages[0].level[1] == doctest::Approx(58.5f));
    CHECK(villages[0].hash == 77);
    REQUIRE(paths.size() == 1);
    CHECK(paths[0].footing == path.footing);
    CHECK(paths[0].tier == render::terraingen::PathTier::Chemin);
    CHECK(paths[0].end == render::terraingen::PathEnd::MapLine); // to == from
    CHECK(paths[0].points.size() == 7);
    CHECK(paths[0].country.size() == 7);
    CHECK(paths[0].country[3] == doctest::Approx(0.125f));
    REQUIRE(paths[0].crossings.size() == 1);
    CHECK(paths[0].crossings[0].kind == render::terraingen::CrossingKind::FleuveFord);
    std::filesystem::remove_all(dir, ec);
}
