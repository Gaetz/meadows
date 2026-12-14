#include <doctest/doctest.h>

#include <filesystem>

#include "data/forms/CoreForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/plugins/EditSession.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "world/terrain/MapRecords.hpp"
#include "world/terrain/TerrainRegions.hpp"
#include "world/worldspace/WorldForms.hpp"

using namespace world;

namespace {

const core::Guid kMapGuid =
    *core::Guid::fromString("aaaa0001-0000-4000-8000-000000000001");
const core::Guid kSliceAssetA =
    *core::Guid::fromString("aaaa0002-0000-4000-8000-000000000001");
const core::Guid kSliceAssetB =
    *core::Guid::fromString("aaaa0002-0000-4000-8000-000000000002");

render::TerrainRegion makeRegion(f32 originX, f32 originZ, f32 base) {
    render::TerrainRegion r;
    r.width = 9;
    r.height = 9;
    r.originX = originX;
    r.originZ = originZ;
    r.texelSize = 8.0f;
    r.edgeBlend = 0.0f;
    r.heights.resize(81);
    for (u32 i = 0; i < 81; ++i) {
        r.heights[i] = base + static_cast<f32>(i) * 0.25f;
    }
    return r;
}

vector<MapSliceRecord> testSlices() {
    return {
        { 0, 0, kSliceAssetA, 1.5f, 40.0f, 2 },
        { 1, 0, kSliceAssetB, 0.5f, 60.0f, 3 },
    };
}

render::terraingen::Lake testLake() {
    render::terraingen::Lake lake;
    lake.level = 55.5f;
    lake.minX = 10.0f;
    lake.minZ = 20.0f;
    lake.maxX = 40.0f;
    lake.maxZ = 60.0f;
    return lake;
}

render::terraingen::River testRiver() {
    render::terraingen::River river;
    river.points = { { 5.0f, 5.0f, 52.0f, 3.0f },
                     { 15.0f, 8.0f, 51.0f, 4.0f },
                     { 25.0f, 12.0f, 50.0f, 5.0f } };
    river.tier = 2; // a fleuve: the tier and its drag must round-trip
    return river;
}

} // namespace

TEST_CASE("map records: bake -> stage -> export -> resolve -> "
          "buildTerrainBase round-trip") {
    const auto dir =
        std::filesystem::temp_directory_path() / "meadows-maprec";
    std::filesystem::create_directories(dir);
    const render::TerrainRegion regionA = makeRegion(0.0f, 0.0f, 80.0f);
    const render::TerrainRegion regionB = makeRegion(64.0f, 0.0f, 120.0f);
    REQUIRE(writeTrgFile(dir / "slice_0_0.trg", regionA));
    REQUIRE(writeTrgFile(dir / "slice_1_0.trg", regionB));

    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    registerWorldFormTypes(types);
    data::FormDatabase db;
    data::EditSession session { db, types };

    const MapStageResult staged = stageMapRecords(
        session, db, kMapGuid, "TestMap", 2, -1, 24576.0f, 777u,
        testSlices(), { testLake() }, { testRiver() });
    CHECK(staged.worldspace == kMapGuid);
    CHECK(staged.slices == 2);
    CHECK(staged.lakes == 1);
    CHECK(staged.rivers == 1);

    // The export is an ORDINARY plugin; resolving it alone rebuilds the
    // whole map world (the §5 "a mod adds a map" contract).
    const data::Plugin plugin = session.exportPlugin(
        *core::Guid::fromString("aaaa00ff-0000-4000-8000-000000000001"),
        "test-map");
    data::FormDatabase resolved;
    data::resolve({ &plugin }, types, resolved);

    const auto* space = resolved.find<WorldspaceForm>(kMapGuid);
    REQUIRE(space != nullptr);
    CHECK(space->bounded);
    CHECK(space->mapX == 2);
    CHECK(space->mapZ == -1);
    CHECK(space->mapSize == doctest::Approx(24576.0f));
    CHECK(space->mapSeed == 777u);

    // The record set IS the slice list: buildTerrainBase scoped to the
    // map reloads the slices bit-identically.
    assets::AssetDatabase assetDb;
    assetDb.add(kSliceAssetA, dir, "slice_0_0.trg");
    assetDb.add(kSliceAssetB, dir, "slice_1_0.trg");
    const auto base = buildTerrainBase(resolved, assetDb,
                                       WorldspaceFilter { kMapGuid });
    REQUIRE(base->regions.size() == 2);
    for (const auto& region : base->regions) {
        const render::TerrainRegion& original =
            region->originX == regionA.originX ? regionA : regionB;
        CHECK(region->heights == original.heights); // bit-exact
    }
    // A detail knob travelled through the record, not the asset.
    bool sawDetail = false;
    for (const auto& region : base->regions) {
        if (region->detailAmplitude == doctest::Approx(1.5f)) {
            sawDetail = true;
        }
    }
    CHECK(sawDetail);

    // Scoping: another bounded map sees NONE of these slices.
    const auto other = buildTerrainBase(
        resolved, assetDb,
        WorldspaceFilter { *core::Guid::fromString(
            "bbbb0001-0000-4000-8000-000000000001") });
    CHECK(other->regions.empty());

    // Water records: scoped to the map, values carried through.
    u32 lakes = 0;
    data::forEach<WaterBodyForm>(
        resolved, [&](const WaterBodyForm& lake) {
            ++lakes;
            CHECK(lake.worldspace == kMapGuid);
            CHECK(lake.surfaceLevel == doctest::Approx(55.5f));
        });
    CHECK(lakes == 1);
    u32 riverPoints = 0;
    core::Guid riverGuid;
    data::forEach<RiverForm>(resolved, [&](const RiverForm& river) {
        CHECK(river.worldspace == kMapGuid);
        CHECK(river.tier == 2);
        CHECK(river.flowSpeed ==
              doctest::Approx(render::terraingen::riverFlowSpeedForTier(2)));
        riverGuid = river.id;
    });
    data::forEach<RiverPointForm>(
        resolved, [&](const RiverPointForm& pt) {
            ++riverPoints;
            CHECK(pt.parent == riverGuid);
        });
    CHECK(riverPoints == 3);
}

TEST_CASE("map records: riverThin keeps the ends, drops dense "
          "midpoints") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    registerWorldFormTypes(types);
    data::FormDatabase db;
    data::EditSession session { db, types };

    render::terraingen::River dense;
    for (i32 i = 0; i < 10; ++i) {
        dense.points.push_back(
            { static_cast<f32>(i) * 10.0f, 0.0f, 60.0f - i, 3.0f });
    }
    stageMapRecords(session, db, kMapGuid, "ThinMap", 0, 0, 24576.0f,
                    1u, {}, {}, { dense }, 48.0f);
    const data::Plugin plugin = session.exportPlugin(
        *core::Guid::fromString("aaaa00fe-0000-4000-8000-000000000001"),
        "thin-map");
    data::FormDatabase resolved;
    data::resolve({ &plugin }, types, resolved);
    vector<f32> xs;
    data::forEach<RiverPointForm>(
        resolved, [&](const RiverPointForm& pt) {
            xs.push_back(pt.position.x);
        });
    // 10 points at 10 m: the first, the first >= 48 m on (x=50), and
    // the LAST (always kept even under spacing).
    CHECK(xs.size() == 3);
    CHECK(std::count(xs.begin(), xs.end(), 0.0f) == 1);
    CHECK(std::count(xs.begin(), xs.end(), 90.0f) == 1);
}

TEST_CASE("map records: re-stage patches the same records, no duplicates") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    registerWorldFormTypes(types);
    data::FormDatabase db;
    data::EditSession session { db, types };

    const MapStageResult first = stageMapRecords(
        session, db, kMapGuid, "TestMap", 0, 0, 24576.0f, 1u,
        testSlices(), { testLake() }, { testRiver() });
    const u32 dirtyAfterFirst = session.dirtyCount();

    const MapStageResult second = stageMapRecords(
        session, db, kMapGuid, "TestMap", 0, 0, 24576.0f, 1u,
        testSlices(), { testLake() }, { testRiver() });
    CHECK(second.worldspace == first.worldspace);
    CHECK(session.dirtyCount() == dirtyAfterFirst);
}

TEST_CASE("map records: the villages and their paths round-trip as "
          "settlement and path records") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    registerWorldFormTypes(types);
    data::FormDatabase db;
    data::EditSession session { db, types };

    render::terraingen::Village low;
    low.x = 100.0f;
    low.z = 200.0f;
    low.theta = 0.5f;
    low.radius = 80.0f;
    low.levels = 3;
    low.level[0] = 50.0f;
    low.level[1] = 59.0f;
    low.level[2] = 70.0f;
    render::terraingen::Village high = low;
    high.x = 900.0f;
    high.levels = 2;
    high.mound = true;
    render::terraingen::MapPath path;
    path.from = 0;
    path.to = 1;
    path.length = 800.0f;
    for (i32 i = 0; i <= 50; ++i) {
        path.points.push_back(
            { 100.0f + static_cast<f32>(i) * 16.0f, 50.0f, 200.0f });
        path.footing.push_back(render::terraingen::PathFooting::Bench);
    }

    const MapSettlementStage staged = stageMapSettlements(
        session, db, kMapGuid, "TestMap", { low, high }, { path }, 48.0f);
    CHECK(staged.villages == 2);
    CHECK(staged.paths == 1);
    const u32 dirty = session.dirtyCount();
    // A re-stage patches the same records.
    stageMapSettlements(session, db, kMapGuid, "TestMap", { low, high },
                        { path }, 48.0f);
    CHECK(session.dirtyCount() == dirty);

    const data::Plugin plugin = session.exportPlugin(
        *core::Guid::fromString("aaaa00fd-0000-4000-8000-000000000001"),
        "settlements-map");
    data::FormDatabase resolved;
    data::resolve({ &plugin }, types, resolved);

    vector<const SettlementForm*> sites;
    data::forEach<SettlementForm>(resolved, [&](const SettlementForm& site) {
        sites.push_back(&site);
        CHECK(site.worldspace == kMapGuid);
        CHECK(site.kind == "village");
    });
    REQUIRE(sites.size() == 2);
    const SettlementForm* first =
        sites[0]->position.x < sites[1]->position.x ? sites[0] : sites[1];
    const SettlementForm* second = first == sites[0] ? sites[1] : sites[0];
    CHECK(first->levels == 3);
    CHECK(first->position.y == doctest::Approx(50.0f));
    CHECK(first->level1 == doctest::Approx(59.0f));
    CHECK(first->level2 == doctest::Approx(70.0f));
    CHECK(first->heading == doctest::Approx(0.5f));
    CHECK_FALSE(first->mound);
    CHECK(second->levels == 2);
    CHECK(second->mound);

    core::Guid pathGuid;
    u32 pathCount = 0;
    data::forEach<PathForm>(resolved, [&](const PathForm& p) {
        ++pathCount;
        pathGuid = p.id;
        CHECK(p.worldspace == kMapGuid);
        CHECK(p.from == first->id);
        CHECK(p.to == second->id);
        CHECK(p.length == doctest::Approx(800.0f));
    });
    CHECK(pathCount == 1);
    // 51 points at 16 m thinned to 48 m: every third, the last kept.
    vector<f32> xs;
    data::forEach<PathPointForm>(resolved, [&](const PathPointForm& pt) {
        CHECK(pt.parent == pathGuid);
        xs.push_back(pt.position.x);
    });
    CHECK(xs.size() == 18);
    CHECK(std::count(xs.begin(), xs.end(), 100.0f) == 1);
    CHECK(std::count(xs.begin(), xs.end(), 900.0f) == 1);
}
