#include <doctest/doctest.h>

#include <cmath>

#include "DungeonFixtures.hpp"
#include "engine/dungeon/SpaceGraph.hpp"

// Seconds-to-minutes cases (bakes, sims): the "slow" suite, skipped by
// the fast run (-tse=slow), kept by the full one (docs/AUDIT/U9-tests.md).
TEST_SUITE_BEGIN("slow");

using namespace dungeon;
using dungeon_test::missionParams;
using dungeon_test::spaceParams;

TEST_CASE("dungeon space: embedding is deterministic and solvable over seeds") {
    for (u32 seed = 1; seed <= 60; ++seed) {
        const MissionGraph mission = buildMissionGraph(missionParams(seed));
        const SpaceGraph a = buildSpaceGraph(mission, spaceParams(seed));
        const SpaceGraph b = buildSpaceGraph(mission, spaceParams(seed));
        CAPTURE(seed);
        REQUIRE_FALSE(a.empty());
        CHECK(toAscii(a) == toAscii(b));
        CHECK(a.stations.size() == mission.nodes.size());
        CHECK(a.links.size() == mission.edges.size());
        CHECK(isSolvable(mission, a));
        for (u32 n = 0; n < a.stations.size(); ++n) {
            CHECK(a.stations[n].missionNode == n);
        }
    }
}

TEST_CASE("dungeon space: stations occupy distinct slots") {
    for (u32 seed = 1; seed <= 20; ++seed) {
        const MissionGraph mission = buildMissionGraph(missionParams(seed));
        const SpaceGraph g = buildSpaceGraph(mission, spaceParams(seed));
        CAPTURE(seed);
        REQUIRE_FALSE(g.empty());
        for (size_t i = 0; i < g.stations.size(); ++i) {
            CHECK(g.stations[i].pos.floor >= 0);
            CHECK(g.stations[i].pos.floor < g.params.floors);
            for (size_t j = i + 1; j < g.stations.size(); ++j) {
                CHECK_FALSE(g.stations[i].pos == g.stations[j].pos);
            }
        }
    }
}

TEST_CASE("dungeon space: voids gather stations and bridge them") {
    u32 withVoid = 0;
    u32 bridges = 0;
    u32 descending = 0;
    for (u32 seed = 1; seed <= 40; ++seed) {
        const MissionGraph mission = buildMissionGraph(missionParams(seed));
        const SpaceGraph g = buildSpaceGraph(mission, spaceParams(seed));
        CAPTURE(seed);
        REQUIRE_FALSE(g.empty());
        withVoid += g.spaces.empty() ? 0 : 1;
        for (u32 s = 0; s < g.spaces.size(); ++s) {
            const Space& space = g.spaces[s];
            CHECK(space.stations.size() >= 2);
            CHECK(space.boxMax.y > space.boxMin.y);
            for (const u32 member : space.stations) {
                const Station& station = g.stations[member];
                CHECK(station.space == static_cast<i32>(s));
                CHECK(glm::length(station.mouth) == doctest::Approx(1.0f));
                // The void's floor is level with its lowest members.
                CHECK(station.floor.y >= space.floorY - 0.001f);
                CHECK(member != g.entrance);
            }
        }
        for (const Link& link : g.links) {
            if (link.via == LinkKind::Tunnel) {
                CHECK(link.cells.size() == link.points.size());
                continue;
            }
            const Station& a = g.stations[link.a];
            const Station& b = g.stations[link.b];
            CHECK(a.space >= 0);
            CHECK(a.space == b.space);
            CHECK(link.lockId == 0);
            CHECK_FALSE(link.oneWay);
            if (link.via != LinkKind::Bridge) {
                continue;
            }
            ++bridges;
            REQUIRE(link.points.size() == 6);
            // Level landings, and a slope a walker can take.
            CHECK(link.points[0].y == link.points[2].y);
            CHECK(link.points[3].y == link.points[5].y);
            const Vec3 span = link.points[3] - link.points[2];
            const f32 run = std::sqrt(span.x * span.x + span.z * span.z);
            CHECK(std::abs(span.y) / run < 0.6f);
            descending += std::abs(span.y) > 1.0f ? 1 : 0;
        }
    }
    // The default layout asks for voids: most seeds get one, and some of
    // their bridges step down a floor.
    CHECK(withVoid >= 30);
    CHECK(bridges >= 30);
    CHECK(descending >= 10);
}

TEST_CASE("dungeon space: a sight line seats its far end as a guest") {
    u32 built = 0;
    for (u32 seed = 1; seed <= 40; ++seed) {
        const MissionGraph mission = buildMissionGraph(missionParams(seed));
        REQUIRE(mission.sights.size() == 1);
        const SpaceGraph g = buildSpaceGraph(mission, spaceParams(seed));
        CAPTURE(seed);
        REQUIRE_FALSE(g.empty());
        for (const SightLine& sight : g.sights) {
            ++built;
            const Station& from = g.stations[sight.from];
            const Station& to = g.stations[sight.to];
            // Both ends open on one void; the far end is its guest, with
            // no way across — every link it has is a tunnel.
            REQUIRE(from.space >= 0);
            CHECK(from.space == to.space);
            const Space& space = g.spaces[static_cast<size_t>(from.space)];
            CHECK(space.guest == static_cast<i32>(sight.to));
            CHECK(space.stations.back() == sight.to);
            for (const Link& link : g.links) {
                if (link.a == sight.to || link.b == sight.to) {
                    CHECK(link.via == LinkKind::Tunnel);
                }
            }
            // The seeing end heads the chain; the guest stands above the
            // gorge floor unless the gorge has no depth to spare.
            CHECK(space.stations.front() == sight.from);
            CHECK(to.floor.y <= from.floor.y + 0.001f);
            Vec3 eye;
            Vec3 target;
            sightEnds(g, sight, eye, target);
            CHECK(glm::length(target - eye) > 10.0f);
        }
        CHECK(isSolvable(mission, g));
    }
    CHECK(built >= 20);

    // Switched off, no guest is seated.
    const MissionGraph mission = buildMissionGraph(missionParams(2));
    SpaceParams params = spaceParams(2);
    params.sights = false;
    const SpaceGraph plain = buildSpaceGraph(mission, params);
    CHECK(plain.sights.empty());
    for (const Space& space : plain.spaces) {
        CHECK(space.guest == -1);
    }
}

TEST_CASE("dungeon space: a layout without voids is all bubbles and tunnels") {
    const MissionGraph mission = buildMissionGraph(missionParams(3));
    SpaceParams params = spaceParams(3);
    params.spaces = 0;
    const SpaceGraph g = buildSpaceGraph(mission, params);
    REQUIRE_FALSE(g.empty());
    CHECK(g.spaces.empty());
    CHECK(g.implied.empty());
    for (const Link& link : g.links) {
        CHECK(link.via == LinkKind::Tunnel);
    }
    for (const Station& station : g.stations) {
        CHECK(station.space == -1);
    }
}

TEST_CASE("dungeon space: tunnels only descend vertically on one-way edges") {
    for (u32 seed = 1; seed <= 40; ++seed) {
        MissionParams mp = missionParams(seed);
        mp.patterns = { CyclePattern::BlockedRetreat };
        const MissionGraph mission = buildMissionGraph(mp);
        const SpaceGraph g = buildSpaceGraph(mission, spaceParams(seed));
        CAPTURE(seed);
        REQUIRE_FALSE(g.empty());
        for (const Link& link : g.links) {
            for (size_t i = 1; i < link.cells.size(); ++i) {
                const GridPos& a = link.cells[i - 1];
                const GridPos& b = link.cells[i];
                const bool vertical = a.x == b.x && a.z == b.z &&
                                      a.floor != b.floor;
                if (vertical) {
                    CHECK(link.oneWay);            // drops only on one-ways
                    CHECK(b.floor == a.floor + 1); // and only downward
                }
            }
        }
    }
}

TEST_CASE("dungeon space: ladders climb two-way tunnels, cell to cell") {
    u32 ladders = 0;
    for (u32 seed = 1; seed <= 40; ++seed) {
        const MissionGraph mission = buildMissionGraph(missionParams(seed));
        SpaceParams params = spaceParams(seed);
        params.ladders = true;
        const SpaceGraph g = buildSpaceGraph(mission, params);
        CAPTURE(seed);
        REQUIRE_FALSE(g.empty());
        CHECK(isSolvable(mission, g));
        for (const Link& link : g.links) {
            for (size_t i = 1; i < link.cells.size(); ++i) {
                const GridPos& a = link.cells[i - 1];
                const GridPos& b = link.cells[i];
                if (a.x != b.x || a.z != b.z || a.floor == b.floor) {
                    continue;
                }
                if (link.oneWay) {
                    CHECK(b.floor == a.floor + 1); // a drop, downward
                    continue;
                }
                ++ladders;
                // A ladder joins two tunnel cells, never a station.
                CHECK(i >= 2);
                CHECK(i + 1 < link.cells.size());
                CHECK(std::abs(a.floor - b.floor) == 1);
            }
        }
    }
    CHECK(ladders >= 10);
}

TEST_CASE("dungeon space: the goal anchors far from the entrance and deep") {
    for (u32 seed = 1; seed <= 30; ++seed) {
        const MissionGraph mission = buildMissionGraph(missionParams(seed));
        const SpaceGraph g = buildSpaceGraph(mission, spaceParams(seed));
        CAPTURE(seed);
        REQUIRE_FALSE(g.empty());
        const Station& entrance = g.stations[g.entrance];
        const Station& goal = g.stations[g.goal];
        // Far: at least half the (possibly grown) grid away in x.
        CHECK(goal.pos.x - entrance.pos.x >= g.params.gridX / 2 - 3);
        // Deep: the bottom half of the floors.
        CHECK(goal.pos.floor >= g.params.floors / 2);
    }
}

TEST_CASE("dungeon space: entrance sits near the grid edge, floor 0") {
    const MissionGraph mission = buildMissionGraph(missionParams(21));
    const SpaceGraph g = buildSpaceGraph(mission, spaceParams(21));
    REQUIRE_FALSE(g.empty());
    const Station& entrance = g.stations[g.entrance];
    CHECK(entrance.pos.x == 2);
    CHECK(entrance.pos.floor == 0);
    CHECK(entrance.space == -1);
}

TEST_CASE("dungeon space: world positions stack floors downward in Y") {
    SpaceParams p = spaceParams(1);
    const Vec3 top = slotCenter(p, { 2, 3, 0 });
    const Vec3 below = slotCenter(p, { 2, 3, 1 });
    // The per-slot height jitter is shared by every floor of a column, so
    // the floor spacing stays exact and the jitter stays bounded.
    CHECK(std::abs(top.y) <= p.slotHeightJitter);
    CHECK(below.y - top.y == -p.floorSpacing);
    CHECK(top.x == below.x);
    CHECK(top.z == below.z);
}

TEST_CASE("dungeon space: an impossible fit returns an empty graph, no crash") {
    const MissionGraph mission = buildMissionGraph(missionParams(5));
    SpaceParams p = spaceParams(5);
    p.gridX = 2;
    p.gridZ = 1;
    p.floors = 1;   // fewer slots than mission nodes
    p.attempts = 4; // below the growth threshold: the grid stays tiny
    p.spaces = 0;
    const SpaceGraph g = buildSpaceGraph(mission, p);
    CHECK(g.empty());
}

TEST_SUITE_END();
