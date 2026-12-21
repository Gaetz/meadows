#include <doctest/doctest.h>

#include "engine/dungeon/DungeonMetrics.hpp"

using namespace dungeon;

namespace {

// Entrance -> a -> goal, plus a locked shortcut entrance -> goal whose key
// hangs off `a`: the short way needs the detour.
MissionGraph lockedShortcut() {
    MissionGraph g;
    g.nodes.resize(4);
    g.nodes[0].kind = NodeKind::Entrance;
    g.nodes[1].kind = NodeKind::Room;
    g.nodes[2].kind = NodeKind::Goal;
    g.nodes[3].kind = NodeKind::Key;
    g.nodes[3].lockId = 1;
    g.entrance = 0;
    g.goal = 2;
    g.edges.push_back({ 0, 1, EdgeKind::Passage, false, 0 });
    g.edges.push_back({ 1, 2, EdgeKind::Passage, false, 0 });
    g.edges.push_back({ 1, 3, EdgeKind::Passage, false, 0 });
    g.edges.push_back({ 0, 2, EdgeKind::Locked, false, 1 });
    return g;
}

// A hall 40 x 8 x 20 m with a 1 m deck across it at mid height: two
// walkable floors in the same columns, open air between them.
f32 hallWithDeck(const Vec3& p) {
    const bool inHall = p.x > 0.0f && p.x < 40.0f && p.y > 0.0f &&
                        p.y < 8.0f && p.z > 0.0f && p.z < 20.0f;
    const bool inDeck = p.y > 3.5f && p.y < 4.5f && p.z > 8.0f && p.z < 12.0f;
    return inHall && !inDeck ? -0.5f : 0.5f;
}

} // namespace

TEST_CASE("dungeon metrics: structure readings of a small mission") {
    const DungeonMetrics m = measureMission(lockedShortcut());
    CHECK(m.nodes == 4);
    CHECK(m.edges == 4);
    CHECK(m.cycles == 1);
    CHECK(m.locks == 1);
    CHECK(m.decisions == 1); // node `a`
    CHECK(m.deadEnds == 1);  // the key
    CHECK(m.criticalPath == 2);
}

TEST_CASE("dungeon metrics: a deck over a hall reads as an overlook") {
    const DensityFn field = hallWithDeck;
    const NavGrid grid = bakeNavGrid(field, { -2.0f, -2.0f, -2.0f },
                                     { 42.0f, 10.0f, 22.0f }, 0.5f, 1.8f);
    REQUIRE_FALSE(grid.empty());
    DungeonMetrics m;
    measureSpace(m, grid, field);
    CHECK(m.walkableCells == grid.levels.size());
    CHECK(m.overlookCells > 0);
    CHECK(m.clearanceMax > 7.0f);
    CHECK(m.tallShare > 0.5f);
    // The hall is 40 m long: the long headings see most of it.
    CHECK(m.sightP90 > 15.0f);
    CHECK(m.sightMean > 5.0f);
    CHECK(m.sightMean < m.sightP90);
}

TEST_CASE("dungeon metrics: a vertical section shows the void and the deck") {
    const DensityFn field = hallWithDeck;
    const str cut = sectionAscii(field, { 20.0f, 0.0f, -2.0f },
                                 { 20.0f, 0.0f, 22.0f }, -1.0f, 9.0f, 1.0f);
    // Eleven rows of twenty-five columns.
    CHECK(cut.size() == 11 * 26);
    CHECK(cut.find(' ') != str::npos);
    // The row at y = 4 crosses the deck: air, rock, air.
    const str row = cut.substr(5 * 26, 25);
    CHECK(row.find(" #") != str::npos);
    CHECK(row.find("# ") != str::npos);
    CHECK(toText(DungeonMetrics {}).find("sight mean") != str::npos);
}
