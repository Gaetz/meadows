#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

#include "DungeonFixtures.hpp"
#include "engine/dungeon/DungeonBake.hpp"

// Seconds-to-minutes cases (bakes, sims): the "slow" suite, skipped by
// the fast run (-tse=slow), kept by the full one (docs/AUDIT/U9-tests.md).
TEST_SUITE_BEGIN("slow");

using namespace dungeon;

namespace {

DungeonParams mineParams(u32 seed) { return dungeon_test::bakeParams(seed); }

} // namespace

TEST_CASE("dungeon bake: produces cell meshes, torches and an entrance") {
    const DungeonBakeResult r = bakeDungeon(mineParams(42));
    REQUIRE_FALSE(r.empty());
    CHECK_FALSE(r.torches.empty());
    CHECK(r.space.stations.size() == r.mission.nodes.size());

    for (const auto& cellMesh : r.cellMeshes) {
        CHECK_FALSE(cellMesh.mesh.vertices.empty());
        CHECK(cellMesh.mesh.indices.size() % 3 == 0);
        // Vertices are local to their cell corner (apron tolerance: the
        // boundary cells of a chunk may overhang by a voxel).
        for (const render::MeshVertex& v : cellMesh.mesh.vertices) {
            CHECK(v.position.x > -3.0f);
            CHECK(v.position.x < 67.0f);
            CHECK(v.position.z > -3.0f);
            CHECK(v.position.z < 67.0f);
            CHECK(v.color.r >= 0.0f);
            CHECK(v.color.r <= 1.0f);
            CHECK(v.color.g >= 0.0f);
            CHECK(v.color.g <= 1.0f);
            CHECK(v.color.b >= 0.0f);
            CHECK(v.color.b <= 1.0f);
        }
    }

    // No two cell meshes may claim the same cell.
    for (size_t i = 0; i < r.cellMeshes.size(); ++i) {
        for (size_t j = i + 1; j < r.cellMeshes.size(); ++j) {
            const bool same = r.cellMeshes[i].cx == r.cellMeshes[j].cx &&
                              r.cellMeshes[i].cz == r.cellMeshes[j].cz;
            CHECK_FALSE(same);
        }
    }
}

TEST_CASE("dungeon bake: same seed replays bit for bit (§8)") {
    const DungeonBakeResult a = bakeDungeon(mineParams(7));
    const DungeonBakeResult b = bakeDungeon(mineParams(7));
    REQUIRE_FALSE(a.empty());
    REQUIRE(a.cellMeshes.size() == b.cellMeshes.size());
    for (size_t m = 0; m < a.cellMeshes.size(); ++m) {
        const render::MeshData& ma = a.cellMeshes[m].mesh;
        const render::MeshData& mb = b.cellMeshes[m].mesh;
        REQUIRE(ma.vertices.size() == mb.vertices.size());
        REQUIRE(ma.indices == mb.indices);
        for (size_t v = 0; v < ma.vertices.size(); ++v) {
            CHECK(ma.vertices[v].position == mb.vertices[v].position);
            CHECK(ma.vertices[v].color == mb.vertices[v].color);
        }
    }
    REQUIRE(a.torches.size() == b.torches.size());
    for (size_t t = 0; t < a.torches.size(); ++t) {
        CHECK(a.torches[t].position == b.torches[t].position);
    }
    CHECK(a.entrancePos == b.entrancePos);

    const DungeonBakeResult c = bakeDungeon(mineParams(8));
    CHECK((a.cellMeshes.size() != c.cellMeshes.size() ||
           a.torches.size() != c.torches.size()));
}

TEST_CASE("dungeon bake: lock-and-key missions anchor paired barriers and levers") {
    DungeonParams p = mineParams(5);
    p.mission.patterns = { CyclePattern::SimpleLockKey };
    const DungeonBakeResult r = bakeDungeon(p);
    REQUIRE_FALSE(r.empty());

    const auto barriers = r.anchorsOf(AnchorKind::Barrier);
    const auto levers = r.anchorsOf(AnchorKind::Lever);
    REQUIRE_FALSE(barriers.empty());
    REQUIRE(levers.size() == barriers.size());
    for (const auto& barrier : barriers) {
        CHECK(barrier.lockId != 0);
        bool paired = false;
        for (const auto& lever : levers) {
            paired = paired || lever.lockId == barrier.lockId;
        }
        CHECK(paired);
    }
    const auto chests = r.anchorsOf(AnchorKind::Chest);
    REQUIRE(chests.size() == 1);
    const Vec3 goalFloor = r.space.stations[r.space.goal].floor;
    CHECK(glm::length(chests[0].position - goalFloor) < 0.01f);
    // At least the goal guardian.
    CHECK(r.countOf(AnchorKind::EnemySpawn) > 0);
}

TEST_CASE("dungeon bake: the exit door hugs the entrance's outer wall") {
    const DungeonBakeResult r = bakeDungeon(mineParams(3));
    REQUIRE_FALSE(r.empty());
    const Station& entrance = r.space.stations[r.space.entrance];
    CHECK(entrance.pos.floor == 0);
    const Vec3 c = entrance.floor;
    // Against the border-side wall, inside the carved radius.
    CHECK(r.entrancePos.x < c.x - entrance.radius * 0.5f);
    CHECK(r.entrancePos.x > c.x - entrance.radius);
    CHECK(std::abs(r.entrancePos.z - c.z) < 0.01f);
    CHECK(r.entrancePos.y < 2.0f);
    CHECK(r.entrancePos.y > -2.0f);
}

TEST_CASE("dungeon bake: ladders get a mesh of their height and an anchor") {
    u32 ladders = 0;
    for (u32 seed = 1; seed <= 6 && ladders == 0; ++seed) {
        DungeonParams p = mineParams(seed);
        p.space.ladders = true;
        const DungeonBakeResult r = bakeDungeon(p);
        CAPTURE(seed);
        REQUIRE_FALSE(r.empty());
        for (const auto& anchor : r.anchorsOf(AnchorKind::Ladder)) {
            ++ladders;
            REQUIRE(anchor.piece >= 0);
            REQUIRE(static_cast<size_t>(anchor.piece) < r.pieces.size());
            const render::MeshData& mesh =
                r.pieces[static_cast<size_t>(anchor.piece)].mesh;
            CHECK_FALSE(mesh.vertices.empty());
            CHECK(mesh.indices.size() % 3 == 0);
            // About a floor high, and the mesh stands a little past it.
            const f32 height = anchor.halfExtents.y;
            CHECK(height > 8.0f);
            CHECK(height < 14.0f);
            f32 top = 0.0f;
            for (const render::MeshVertex& v : mesh.vertices) {
                top = std::max(top, v.position.y);
                CHECK(v.position.y >= 0.0f);
            }
            CHECK(top >= height);
            CHECK(top < height + 1.6f);
        }
    }
    CHECK(ladders >= 1);
}

// The comparison bench of the generator: the readings a redesign is judged
// on, over a fixed set of seeds. Thresholds stay loose — the numbers are
// logged to be compared between two versions, not pinned.
TEST_CASE("dungeon bake: metrics sweep over seeds") {
    f32 sightMean = 0.0f;
    f32 sightP90 = 0.0f;
    f32 tallShare = 0.0f;
    u32 overlooks = 0;
    u32 sights = 0;
    u32 sightsClear = 0;
    u32 criticalPath = 0;
    u32 baked = 0;
    for (u32 seed = 1; seed <= 8; ++seed) {
        const DungeonBakeResult r = bakeDungeon(mineParams(seed));
        if (r.empty()) {
            continue;
        }
        const DungeonMetrics& m = r.metrics;
        MESSAGE("seed ", seed, ": ", toText(m));
        CHECK(m.nodes == r.mission.nodes.size());
        CHECK(m.criticalPath > 0);
        CHECK(m.walkableCells > 0);
        CHECK(m.triangles > 0);
        sights += m.sights;
        sightsClear += m.sightsClear;
        sightMean += m.sightMean;
        sightP90 += m.sightP90;
        tallShare += m.tallShare;
        overlooks += m.overlookCells;
        criticalPath += m.criticalPath;
        ++baked;
    }
    REQUIRE(baked > 0);
    const f32 n = static_cast<f32>(baked);
    MESSAGE("sweep of ", baked, " dungeons: sight mean ", sightMean / n,
            " m, p90 ", sightP90 / n, " m, tall ", 100.0f * tallShare / n,
            " %, overlooks ", overlooks, ", critical path ",
            static_cast<f32>(criticalPath) / n);
    MESSAGE("sight lines: ", sightsClear, " clear of ", sights, " built");
    // Most dungeons show their prize from the antechamber, and what is
    // built is seen.
    CHECK(sights >= baked / 2);
    CHECK(sightsClear * 10 >= sights * 8);
    // Replays bit for bit, readings included.
    const DungeonBakeResult a = bakeDungeon(mineParams(5));
    const DungeonBakeResult b = bakeDungeon(mineParams(5));
    CHECK(a.metrics.sightMean == b.metrics.sightMean);
    CHECK(a.metrics.overlookCells == b.metrics.overlookCells);
}

TEST_SUITE_END();
