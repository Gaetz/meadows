#pragma once

#include "engine/core/Defines.hpp"

// Stage D1 of the dungeon pipeline (docs/DUNGEON-GEN.md §8) — the mission
// graph: the dungeon as gameplay intent, before any spatial layout. Built in
// three passes:
//   1. the ANATOMY of the place (an archetype): approach, antechamber,
//      heart, vault — who guards what, where the prize is;
//   2. CYCLES between its parts (Dormans / Unexplored): two differentiated
//      arcs between two nodes, nested by replacing an edge with a cycle;
//   3. dead-end side branches, each ending on something worth the detour.
// Lock<->key relations are edges/fields of the graph itself and must survive
// every later stage: solvability is a structural invariant re-checked after
// each transformation, never a post-hoc repair.

namespace dungeon {

// Non-terminal node roles, resolved into concrete content by later stages
// ("low resolution first"): a Key may become a lever, an item, or knowledge;
// locks live on edges, not nodes.
enum class NodeKind : u8 {
    Entrance,
    Goal,
    Room,     // neutral filler
    Key,      // grants its lockId when visited
    Reward,   // treasure / ore vein / chest (the end of a side branch)
    Obstacle, // a guardian, a trap, a hazard: resolved by the theme
};

// The part a node plays in the place (the anatomy pass). Later stages read
// it to size, light and people the node; None = plain connective tissue.
enum class NodeRole : u8 {
    None,
    Approach,    // between the door and the place proper
    Antechamber, // where the place is first seen, and its guard met
    Heart,       // the centre of the place
    Vault,       // what the place keeps: the goal
};

enum class EdgeKind : u8 {
    Passage,   // plain traversal
    Locked,    // requires the key holding the matching lockId
    Hidden,    // secret passage (findable, so traversable for solvability)
    Dangerous, // hazard arc: steep drop, unstable gallery, ambush
    Count,
};

// Everything the later stages read "per edge kind", one row per EdgeKind in
// enum order (pinned by static_assert). Adding a kind = one enum value + one
// row; the `kind == …` tests this replaced across the stages cannot come
// back. The lock topology itself (isSolvable) is not a trait: Locked IS the
// lock.
struct EdgeKindTraits {
    bool shareable;       // corridor may share grid cells (SpaceGraph routing)
    f32 radiusScale;      // tunnel radius multiplier (DensityField)
    bool lit;             // torch anchors along the corridor (DungeonBake)
    bool spawnsEnemy;     // an enemy at the corridor's middle (populate)
    bool barred;          // a barrier + lever pair on the corridor (populate)
    const char* dotStyle; // Graphviz attributes, leading space (toDot)
};

inline constexpr EdgeKindTraits kEdgeKinds[] = {
    // Passage
    { true, 1.0f, true, false, false, "" },
    // Locked (toDot appends the lock label)
    { false, 1.0f, true, false, true, " color=red" },
    // Hidden
    { false, 0.7f, false, false, false, " style=dashed" },
    // Dangerous
    { true, 1.0f, true, true, false, " color=orange" },
};
static_assert(sizeof(kEdgeKinds) / sizeof(kEdgeKinds[0]) ==
              static_cast<size_t>(EdgeKind::Count));

inline constexpr const EdgeKindTraits& edgeTraits(EdgeKind kind) {
    return kEdgeKinds[static_cast<size_t>(kind)];
}

// Cycle vocabulary: each pattern is one intent between two nodes, `from`
// and `to`. Adding one = one enum value + one case in buildCycle.
enum class CyclePattern : u8 {
    TwoAlternativePaths, // short arc vs long arc, both plain
    SimpleLockKey,       // `to` solely behind a lock, the key one step away
    HiddenShortcut,      // long visible route, short secret one
    DangerousRoute,      // short but hazardous vs long but safe
    BlockedRetreat,      // the way in closes behind; another way out
    LockedShortcut,      // the long way holds the key that opens the short
    TwoKeys,             // two locks in series, a key down each of two arcs
    GuardedShortcut,     // the short arc runs through an obstacle
    Gambit,              // a hazardous spur off the long arc, a reward on it
    AlteredReturn,       // a one-way mid-arc: the way back is another way
};

// The anatomy of the place: an authored skeleton the cycles then flesh out.
enum class Archetype : u8 {
    // Approach, antechamber, one cycle down to the heart, the vault behind
    // a lock whose key the heart's guardian keeps.
    Descent,
    // The heart is a hub: two wings each end on a key, the vault sits
    // behind two locks in series.
    Hub,
    // One long guarded way in, obstacles in a row, the key hidden off it.
    Gauntlet,
};

struct MissionNode {
    u32 lockId { 0 }; // Key nodes: the lock this opens (0 = none)
    NodeKind kind { NodeKind::Room };
    u8 depth { 0 };   // cycle nesting depth (0 = the skeleton)
    CyclePattern pattern { CyclePattern::TwoAlternativePaths }; // creator
    NodeRole role { NodeRole::None };
    // 0 at the door, 1 at the goal: rises along the critical route and
    // eases after each lock. Drives how much stands in the player's way.
    f32 intensity { 0.0f };
};

struct MissionEdge {
    u32 a { 0 };
    u32 b { 0 };
    EdgeKind kind { EdgeKind::Passage };
    bool oneWay { false }; // traversable a->b only (collapse, chute)
    u32 lockId { 0 };      // Locked edges: key required
};

// A view the place should offer: from `from`, the player sees `to` before
// being able to reach it. Not a way through — the space stage builds it
// (both ends on one void) and checks it.
struct SightLine {
    u32 from { 0 };
    u32 to { 0 };
};

struct MissionGraph {
    vector<MissionNode> nodes;
    vector<MissionEdge> edges;
    vector<SightLine> sights;
    u32 entrance { 0 };
    u32 goal { 0 };
};

// The design dial: two kinds of dungeon differ by these values, not by
// code. Patterns absent from `patterns` are never drawn.
struct MissionParams {
    u32 seed { 1337 };
    Archetype archetype { Archetype::Descent };
    vector<CyclePattern> patterns {
        CyclePattern::TwoAlternativePaths, CyclePattern::SimpleLockKey,
        CyclePattern::HiddenShortcut,      CyclePattern::DangerousRoute,
        CyclePattern::BlockedRetreat,      CyclePattern::LockedShortcut,
        CyclePattern::TwoKeys,             CyclePattern::GuardedShortcut,
        CyclePattern::Gambit,              CyclePattern::AlteredReturn,
    };
    i32 approachRooms { 1 }; // rooms between the door and the antechamber
    i32 arcRoomsMin { 1 };
    i32 arcRoomsMax { 2 };
    i32 nestedCycles { 1 }; // plain edges replaced by a cycle
    i32 maxDepth { 2 };     // nesting depth allowed for those
    i32 sideBranches { 2 }; // dead ends, each closing on a reward
    // The service exit: a short way from the goal back to the entrance,
    // closed by a lock whose key sits on the GOAL side — seen on the way
    // in, one pull on the way out.
    bool serviceExit { true };
    // A sight line from the antechamber to the goal: the prize is shown
    // long before it is reached.
    bool foreshadow { true };
    // The vault behind a lock. Off, in the Descent archetype, what guards
    // the key guards the vault itself — a place with no door to bar.
    bool vaultLocked { true };
};

// Deterministic for (params): same seed -> same graph, bit for bit.
MissionGraph buildMissionGraph(const MissionParams& params);

// Reachability with key collection, honouring one-way and locked edges:
// true iff every node is reachable from the entrance AND the entrance is
// reachable back from the goal (the player can always get out — the cycle's
// promise). This is the invariant later stages re-assert after embedding.
bool isSolvable(const MissionGraph& graph);

// The shortest way from the entrance to the goal that honours locks and
// one-ways, as the nodes visited in order — detours to fetch keys included,
// so a node may appear twice. Empty if the goal cannot be reached.
vector<u32> criticalRoute(const MissionGraph& graph);

// Graphviz dump (`dot -Tpng`) — the debug view of stage D1.
str toDot(const MissionGraph& graph);

} // namespace dungeon
