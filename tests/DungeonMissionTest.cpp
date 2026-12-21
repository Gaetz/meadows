#include <doctest/doctest.h>

#include "engine/dungeon/MissionGraph.hpp"

using namespace dungeon;

namespace {

MissionParams paramsWith(u32 seed, CyclePattern pattern) {
    MissionParams p;
    p.seed = seed;
    p.patterns = { pattern };
    return p;
}

i32 countKind(const MissionGraph& g, NodeKind kind) {
    i32 n = 0;
    for (const MissionNode& node : g.nodes) {
        if (node.kind == kind) {
            ++n;
        }
    }
    return n;
}

} // namespace

TEST_CASE("dungeon mission: same seed reproduces the graph bit for bit (§8)") {
    MissionParams p;
    p.seed = 42;
    const MissionGraph a = buildMissionGraph(p);
    const MissionGraph b = buildMissionGraph(p);
    CHECK(toDot(a) == toDot(b));
    REQUIRE(a.nodes.size() == b.nodes.size());
    for (size_t n = 0; n < a.nodes.size(); ++n) {
        CHECK(a.nodes[n].intensity == b.nodes[n].intensity);
    }
    p.seed = 43;
    CHECK(toDot(a) != toDot(buildMissionGraph(p)));
}

TEST_CASE("dungeon mission: every pattern is solvable in every archetype") {
    const CyclePattern patterns[] = {
        CyclePattern::TwoAlternativePaths, CyclePattern::SimpleLockKey,
        CyclePattern::HiddenShortcut,      CyclePattern::DangerousRoute,
        CyclePattern::BlockedRetreat,      CyclePattern::LockedShortcut,
        CyclePattern::TwoKeys,             CyclePattern::GuardedShortcut,
        CyclePattern::Gambit,              CyclePattern::AlteredReturn,
    };
    for (const Archetype archetype :
         { Archetype::Descent, Archetype::Hub, Archetype::Gauntlet }) {
        for (const CyclePattern pattern : patterns) {
            for (u32 seed = 1; seed <= 30; ++seed) {
                MissionParams p = paramsWith(seed, pattern);
                p.archetype = archetype;
                const MissionGraph g = buildMissionGraph(p);
                CAPTURE(static_cast<int>(archetype));
                CAPTURE(static_cast<int>(pattern));
                CAPTURE(seed);
                CHECK(isSolvable(g));
                CHECK(countKind(g, NodeKind::Entrance) == 1);
                CHECK(countKind(g, NodeKind::Goal) == 1);
            }
        }
    }
}

TEST_CASE("dungeon mission: mixed patterns with nesting stay solvable") {
    for (u32 seed = 1; seed <= 150; ++seed) {
        MissionParams p;
        p.seed = seed;
        p.archetype = static_cast<Archetype>(seed % 3);
        p.nestedCycles = 3;
        p.maxDepth = 3;
        p.sideBranches = 3;
        const MissionGraph g = buildMissionGraph(p);
        CAPTURE(seed);
        CHECK(isSolvable(g));
        // The space grid serves four tunnels per station.
        vector<u32> degree(g.nodes.size(), 0);
        for (const MissionEdge& e : g.edges) {
            ++degree[e.a];
            ++degree[e.b];
        }
        for (const u32 d : degree) {
            CHECK(d >= 1);
            CHECK(d <= 4);
        }
    }
}

TEST_CASE("dungeon mission: every lock has its key, every key its lock") {
    for (u32 seed = 1; seed <= 60; ++seed) {
        MissionParams p;
        p.seed = seed;
        p.archetype = static_cast<Archetype>(seed % 3);
        const MissionGraph g = buildMissionGraph(p);
        CAPTURE(seed);
        for (const MissionEdge& e : g.edges) {
            if (e.kind != EdgeKind::Locked) {
                CHECK(e.lockId == 0);
                continue;
            }
            REQUIRE(e.lockId != 0);
            i32 keys = 0;
            for (const MissionNode& node : g.nodes) {
                keys += node.kind == NodeKind::Key &&
                                node.lockId == e.lockId
                            ? 1
                            : 0;
            }
            CHECK(keys == 1);
        }
    }
}

TEST_CASE("dungeon mission: the anatomy puts the goal far behind the door") {
    f32 total = 0.0f;
    for (u32 seed = 1; seed <= 60; ++seed) {
        MissionParams p;
        p.seed = seed;
        p.archetype = static_cast<Archetype>(seed % 3);
        const MissionGraph g = buildMissionGraph(p);
        CAPTURE(seed);
        const vector<u32> route = criticalRoute(g);
        REQUIRE(route.size() >= 2);
        CHECK(route.front() == g.entrance);
        CHECK(route.back() == g.goal);
        // Door, approach, antechamber, a way to the heart, a key to
        // fetch, the vault: never fewer than six edges.
        CHECK(route.size() - 1 >= 6);
        total += static_cast<f32>(route.size() - 1);

        i32 antechambers = 0;
        i32 hearts = 0;
        for (const MissionNode& node : g.nodes) {
            antechambers += node.role == NodeRole::Antechamber ? 1 : 0;
            hearts += node.role == NodeRole::Heart ? 1 : 0;
            CHECK(node.intensity >= 0.0f);
            CHECK(node.intensity <= 1.0f);
        }
        CHECK(antechambers == 1);
        CHECK(hearts == 1);
        CHECK(g.nodes[g.goal].role == NodeRole::Vault);
        CHECK(g.nodes[g.entrance].intensity == 0.0f);
        CHECK(g.nodes[g.goal].intensity == 1.0f);
        // The prize is shown from the antechamber.
        REQUIRE(g.sights.size() == 1);
        CHECK(g.nodes[g.sights[0].from].role == NodeRole::Antechamber);
        CHECK(g.sights[0].to == g.goal);
    }
    MESSAGE("mean critical path: ", total / 60.0f, " edges");
}

TEST_CASE("dungeon mission: side branches close dead ends on rewards") {
    MissionParams p;
    p.seed = 11;
    p.patterns = { CyclePattern::TwoAlternativePaths };
    p.sideBranches = 3;
    const MissionGraph g = buildMissionGraph(p);
    CHECK(countKind(g, NodeKind::Reward) == 3);
    vector<u32> degree(g.nodes.size(), 0);
    for (const MissionEdge& e : g.edges) {
        ++degree[e.a];
        ++degree[e.b];
    }
    for (u32 n = 0; n < g.nodes.size(); ++n) {
        if (g.nodes[n].kind == NodeKind::Reward) {
            CHECK(degree[n] == 1);
        }
    }
    p.sideBranches = 0;
    CHECK(countKind(buildMissionGraph(p), NodeKind::Reward) == 0);
}

TEST_CASE("dungeon mission: solvability rejects a keyless lock") {
    MissionGraph g;
    g.nodes.push_back({ 0, NodeKind::Entrance, 0,
                        CyclePattern::TwoAlternativePaths });
    g.nodes.push_back({ 0, NodeKind::Goal, 0,
                        CyclePattern::TwoAlternativePaths });
    g.entrance = 0;
    g.goal = 1;
    g.edges.push_back({ 0, 1, EdgeKind::Locked, false, 1 });
    CHECK_FALSE(isSolvable(g));

    // Adding the key (reachable before the lock) repairs it.
    g.nodes.push_back({ 1, NodeKind::Key, 0,
                        CyclePattern::TwoAlternativePaths });
    g.edges.push_back({ 0, 2, EdgeKind::Passage, false, 0 });
    CHECK(isSolvable(g));
}

TEST_CASE("dungeon mission: solvability rejects a strandable pocket") {
    // entrance -> (drop) -> pocket, whose only other exit is locked by a
    // key sitting OUTSIDE the pocket: reachable, completable from the
    // entrance's point of view — yet a player who takes the drop early is
    // stuck. The per-node no-stranding check must refuse it.
    MissionGraph g;
    g.nodes.push_back({ 0, NodeKind::Entrance, 0,
                        CyclePattern::BlockedRetreat });
    g.nodes.push_back({ 0, NodeKind::Goal, 0, CyclePattern::BlockedRetreat });
    g.nodes.push_back({ 0, NodeKind::Room, 0, CyclePattern::BlockedRetreat });
    g.nodes.push_back({ 1, NodeKind::Key, 0, CyclePattern::BlockedRetreat });
    g.entrance = 0;
    g.goal = 1;
    g.edges.push_back({ 0, 2, EdgeKind::Passage, true, 0 });  // drop in
    g.edges.push_back({ 2, 1, EdgeKind::Locked, false, 1 });  // locked out
    g.edges.push_back({ 0, 3, EdgeKind::Passage, false, 0 }); // key outside
    g.edges.push_back({ 1, 0, EdgeKind::Passage, false, 0 }); // goal loop
    CHECK_FALSE(isSolvable(g));

    // Moving the key INTO the pocket repairs it.
    g.edges[2] = { 2, 3, EdgeKind::Passage, false, 0 };
    CHECK(isSolvable(g));
}

TEST_CASE("dungeon mission: solvability rejects a one-way trap with no exit") {
    MissionGraph g;
    g.nodes.push_back({ 0, NodeKind::Entrance, 0,
                        CyclePattern::BlockedRetreat });
    g.nodes.push_back({ 0, NodeKind::Goal, 0, CyclePattern::BlockedRetreat });
    g.entrance = 0;
    g.goal = 1;
    g.edges.push_back({ 0, 1, EdgeKind::Passage, true, 0 }); // drop, no return
    CHECK_FALSE(isSolvable(g));

    // A return arc restores the cycle promise.
    g.edges.push_back({ 1, 0, EdgeKind::Passage, true, 0 });
    CHECK(isSolvable(g));
}

TEST_CASE("dungeon mission: the service exit loops the goal back to the entrance") {
    MissionParams p;
    p.seed = 9;
    p.patterns = { CyclePattern::TwoAlternativePaths }; // no other locks
    const MissionGraph g = buildMissionGraph(p);
    bool found = false;
    for (const MissionEdge& e : g.edges) {
        if (e.kind != EdgeKind::Locked ||
            (e.a != g.entrance && e.b != g.entrance)) {
            continue;
        }
        const u32 keyNode = e.a == g.entrance ? e.b : e.a;
        CHECK(g.nodes[keyNode].kind == NodeKind::Key);
        CHECK(g.nodes[keyNode].lockId == e.lockId);
        for (const MissionEdge& hop : g.edges) {
            if (hop.kind == EdgeKind::Passage &&
                ((hop.a == g.goal && hop.b == keyNode) ||
                 (hop.b == g.goal && hop.a == keyNode))) {
                found = true; // the lever room hangs off the goal
            }
        }
    }
    CHECK(found);
    CHECK(isSolvable(g));

    p.serviceExit = false;
    const MissionGraph without = buildMissionGraph(p);
    for (const MissionEdge& e : without.edges) {
        const bool exitLock = e.kind == EdgeKind::Locked &&
                              (e.a == without.entrance ||
                               e.b == without.entrance);
        CHECK_FALSE(exitLock);
    }
}

TEST_CASE("dungeon mission: dot dump names entrance and goal") {
    const MissionGraph g = buildMissionGraph(
        paramsWith(3, CyclePattern::TwoAlternativePaths));
    const str dot = toDot(g);
    CHECK(dot.find("entrance") != str::npos);
    CHECK(dot.find("goal") != str::npos);
    CHECK(dot.find("digraph") != str::npos);
}
