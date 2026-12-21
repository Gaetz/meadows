#include "engine/dungeon/MissionGraph.hpp"

#include "engine/core/Rng.hpp"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

namespace dungeon {

namespace {

u32 addNode(MissionGraph& g, NodeKind kind, u8 depth, CyclePattern pattern,
            u32 lockId = 0) {
    g.nodes.push_back({ lockId, kind, depth, pattern });
    return static_cast<u32>(g.nodes.size() - 1);
}

void addEdge(MissionGraph& g, u32 a, u32 b, EdgeKind kind = EdgeKind::Passage,
             bool oneWay = false, u32 lockId = 0) {
    g.edges.push_back({ a, b, kind, oneWay, lockId });
}

// A chain of filler rooms from -> r1 -> ... -> rn -> to. Every edge carries
// `kind`; `oneWayAt` puts a one-way on that hop (-1 = none).
void addArc(MissionGraph& g, u32 from, u32 to, i32 rooms, u8 depth,
            CyclePattern pattern, EdgeKind kind = EdgeKind::Passage,
            i32 oneWayAt = -1) {
    u32 prev = from;
    for (i32 i = 0; i < rooms; ++i) {
        const u32 room = addNode(g, NodeKind::Room, depth, pattern);
        addEdge(g, prev, room, kind, oneWayAt == i);
        prev = room;
    }
    addEdge(g, prev, to, kind, oneWayAt == rooms);
}

struct BuildContext {
    core::Rng rng;
    u32 nextLockId { 0 };
};

i32 arcRooms(BuildContext& ctx, const MissionParams& p) {
    return ctx.rng.range(p.arcRoomsMin, p.arcRoomsMax);
}

// How many edges a cycle of `pattern` hangs on its `from` node.
i32 fanout(CyclePattern pattern) {
    return pattern == CyclePattern::TwoKeys ? 3 : 2;
}

// Builds one cycle of `pattern` between two EXISTING nodes. Every pattern
// keeps the cycle promise: `from` and `to` joined two ways, so the player
// can always come back — which is what isSolvable()'s exit check verifies.
void buildCycle(MissionGraph& g, BuildContext& ctx, const MissionParams& p,
                u32 from, u32 to, CyclePattern pattern, u8 depth) {
    const i32 shortArc = p.arcRoomsMin;
    switch (pattern) {
    case CyclePattern::TwoAlternativePaths: {
        addArc(g, from, to, shortArc, depth, pattern);
        addArc(g, from, to, arcRooms(ctx, p) + 1, depth, pattern);
        break;
    }
    case CyclePattern::SimpleLockKey: {
        // `to` sits solely behind the lock; the long arc ends on the key,
        // one step from the lock room (see the lock early, open it right
        // after finding the key).
        const u32 lockId = ++ctx.nextLockId;
        const u32 lockRoom = addNode(g, NodeKind::Room, depth, pattern);
        addArc(g, from, lockRoom, shortArc, depth, pattern);
        addEdge(g, lockRoom, to, EdgeKind::Locked, false, lockId);
        const u32 key = addNode(g, NodeKind::Key, depth, pattern, lockId);
        addArc(g, from, key, arcRooms(ctx, p), depth, pattern);
        addEdge(g, key, lockRoom); // the shortcut back to the lock
        break;
    }
    case CyclePattern::HiddenShortcut: {
        // Long visible route; a short secret path rewards search and
        // speeds up replays.
        addArc(g, from, to, arcRooms(ctx, p) + 1, depth, pattern);
        addArc(g, from, to, 1, depth, pattern, EdgeKind::Hidden);
        break;
    }
    case CyclePattern::DangerousRoute: {
        addArc(g, from, to, shortArc, depth, pattern, EdgeKind::Dangerous);
        addArc(g, from, to, arcRooms(ctx, p) + 1, depth, pattern);
        break;
    }
    case CyclePattern::BlockedRetreat: {
        // The way in closes behind the player (one-way on the first hop);
        // the second arc is the guaranteed way back out.
        addArc(g, from, to, arcRooms(ctx, p), depth, pattern,
               EdgeKind::Passage, 0);
        addArc(g, to, from, arcRooms(ctx, p), depth, pattern);
        break;
    }
    case CyclePattern::LockedShortcut: {
        // The short arc is barred at its far end; the key lies midway down
        // the long arc. First visit the long way, every later one short.
        const u32 lockId = ++ctx.nextLockId;
        const u32 gate = addNode(g, NodeKind::Room, depth, pattern);
        addArc(g, from, gate, shortArc - 1 > 0 ? shortArc - 1 : 0, depth,
               pattern);
        addEdge(g, gate, to, EdgeKind::Locked, false, lockId);
        const u32 key = addNode(g, NodeKind::Key, depth, pattern, lockId);
        addArc(g, from, key, arcRooms(ctx, p), depth, pattern);
        addArc(g, key, to, 1, depth, pattern);
        break;
    }
    case CyclePattern::TwoKeys: {
        // Two locks in series before `to`; one key at the end of each of
        // two arcs. The first key's arc closes back on the first lock.
        const u32 first = ++ctx.nextLockId;
        const u32 second = ++ctx.nextLockId;
        const u32 outer = addNode(g, NodeKind::Room, depth, pattern);
        const u32 inner = addNode(g, NodeKind::Room, depth, pattern);
        addArc(g, from, outer, shortArc, depth, pattern);
        addEdge(g, outer, inner, EdgeKind::Locked, false, first);
        addEdge(g, inner, to, EdgeKind::Locked, false, second);
        const u32 keyA = addNode(g, NodeKind::Key, depth, pattern, first);
        addArc(g, from, keyA, arcRooms(ctx, p), depth, pattern);
        addEdge(g, keyA, outer);
        const u32 keyB = addNode(g, NodeKind::Key, depth, pattern, second);
        addArc(g, from, keyB, arcRooms(ctx, p), depth, pattern);
        break;
    }
    case CyclePattern::GuardedShortcut: {
        // The short arc runs through whatever guards it; the long one is
        // free. Fight through, or walk round.
        const u32 guard = addNode(g, NodeKind::Obstacle, depth, pattern);
        addEdge(g, from, guard);
        addEdge(g, guard, to);
        addArc(g, from, to, arcRooms(ctx, p) + 1, depth, pattern);
        break;
    }
    case CyclePattern::Gambit: {
        // Two plain arcs, and off the long one a hazardous spur ending on
        // a reward: optional, tempting, in sight of the safe way.
        addArc(g, from, to, shortArc, depth, pattern);
        const u32 fork = addNode(g, NodeKind::Room, depth, pattern);
        addArc(g, from, fork, arcRooms(ctx, p), depth, pattern);
        addEdge(g, fork, to);
        const u32 prize = addNode(g, NodeKind::Reward, depth, pattern);
        addEdge(g, fork, prize, EdgeKind::Dangerous);
        break;
    }
    case CyclePattern::AlteredReturn: {
        // A one-way in the MIDDLE of the first arc: the rooms before it
        // stay a pocket of `from`, the way back from `to` is the other arc.
        const i32 rooms = arcRooms(ctx, p) + 1;
        addArc(g, from, to, rooms, depth, pattern, EdgeKind::Passage,
               rooms / 2 + 1 > rooms ? rooms : rooms / 2 + 1);
        addArc(g, to, from, arcRooms(ctx, p), depth, pattern);
        break;
    }
    }
}

CyclePattern drawPattern(BuildContext& ctx, const MissionParams& p) {
    if (p.patterns.empty()) {
        return CyclePattern::TwoAlternativePaths;
    }
    const i32 i = ctx.rng.range(0, static_cast<i32>(p.patterns.size()) - 1);
    return p.patterns[static_cast<size_t>(i)];
}

vector<u32> degrees(const MissionGraph& g) {
    vector<u32> degree(g.nodes.size(), 0);
    for (const MissionEdge& e : g.edges) {
        ++degree[e.a];
        ++degree[e.b];
    }
    return degree;
}

u32 addRole(MissionGraph& g, NodeKind kind, NodeRole role) {
    const u32 n = addNode(g, kind, 0, CyclePattern::TwoAlternativePaths);
    g.nodes[n].role = role;
    return n;
}

// The door, the approach, the antechamber: common to every archetype.
u32 buildApproach(MissionGraph& g, const MissionParams& p) {
    g.entrance = addRole(g, NodeKind::Entrance, NodeRole::None);
    u32 prev = g.entrance;
    for (i32 i = 0; i < p.approachRooms; ++i) {
        const u32 room = addRole(g, NodeKind::Room, NodeRole::Approach);
        addEdge(g, prev, room);
        prev = room;
    }
    const u32 antechamber = addRole(g, NodeKind::Room, NodeRole::Antechamber);
    addEdge(g, prev, antechamber);
    return antechamber;
}

// A key behind whatever guards it, hung off `host`.
void addGuardedKey(MissionGraph& g, u32 host, u32 lockId) {
    const u32 guard =
        addNode(g, NodeKind::Obstacle, 0, CyclePattern::SimpleLockKey);
    const u32 key =
        addNode(g, NodeKind::Key, 0, CyclePattern::SimpleLockKey, lockId);
    addEdge(g, host, guard);
    addEdge(g, guard, key);
}

void buildSkeleton(MissionGraph& g, BuildContext& ctx,
                   const MissionParams& p) {
    const u32 antechamber = buildApproach(g, p);
    const u32 heart = addRole(g, NodeKind::Room, NodeRole::Heart);
    g.goal = addRole(g, NodeKind::Goal, NodeRole::Vault);
    switch (p.archetype) {
    case Archetype::Descent: {
        buildCycle(g, ctx, p, antechamber, heart, drawPattern(ctx, p), 0);
        if (p.vaultLocked) {
            const u32 lockId = ++ctx.nextLockId;
            addEdge(g, heart, g.goal, EdgeKind::Locked, false, lockId);
            addGuardedKey(g, heart, lockId);
        } else {
            const u32 guard = addNode(g, NodeKind::Obstacle, 0,
                                      CyclePattern::GuardedShortcut);
            addEdge(g, heart, guard);
            addEdge(g, guard, g.goal);
        }
        break;
    }
    case Archetype::Hub: {
        // Two wings off the heart, a key at the end of each; two gates in
        // series before the vault.
        addEdge(g, antechamber, heart);
        const u32 first = ++ctx.nextLockId;
        const u32 second = ++ctx.nextLockId;
        const u32 between =
            addNode(g, NodeKind::Room, 0, CyclePattern::TwoKeys);
        addEdge(g, heart, between, EdgeKind::Locked, false, first);
        addEdge(g, between, g.goal, EdgeKind::Locked, false, second);
        for (const u32 lockId : { first, second }) {
            const u32 wing =
                addNode(g, NodeKind::Room, 0, CyclePattern::TwoKeys);
            addEdge(g, heart, wing);
            const u32 key = addNode(g, NodeKind::Key, 0,
                                    CyclePattern::TwoKeys, lockId);
            buildCycle(g, ctx, p, wing, key, drawPattern(ctx, p), 1);
        }
        break;
    }
    case Archetype::Gauntlet: {
        // One way in, an obstacle between every two rooms; the key hides
        // off the middle of it.
        u32 prev = antechamber;
        u32 middle = antechamber;
        const i32 stretch = 2 + arcRooms(ctx, p);
        for (i32 i = 0; i < stretch; ++i) {
            const u32 trap = addNode(g, NodeKind::Obstacle, 0,
                                     CyclePattern::GuardedShortcut);
            const u32 room =
                addNode(g, NodeKind::Room, 0, CyclePattern::GuardedShortcut);
            addEdge(g, prev, trap);
            addEdge(g, trap, room);
            prev = room;
            middle = i == stretch / 2 ? room : middle;
        }
        addEdge(g, prev, heart);
        const u32 lockId = ++ctx.nextLockId;
        addEdge(g, heart, g.goal, EdgeKind::Locked, false, lockId);
        const u32 key = addNode(g, NodeKind::Key, 0,
                                CyclePattern::HiddenShortcut, lockId);
        addEdge(g, middle, key, EdgeKind::Hidden);
        break;
    }
    }
    if (p.foreshadow) {
        g.sights.push_back({ antechamber, g.goal });
    }
}

// Nesting: a plain edge becomes a cycle between its two ends. The space
// grid serves four tunnels per station at most, so an end may only take
// the extra edges while it stays within that.
void nestCycles(MissionGraph& g, BuildContext& ctx, const MissionParams& p) {
    for (i32 i = 0; i < p.nestedCycles; ++i) {
        const CyclePattern pattern = drawPattern(ctx, p);
        const vector<u32> degree = degrees(g);
        vector<u32> candidates;
        for (u32 e = 0; e < g.edges.size(); ++e) {
            const MissionEdge& edge = g.edges[e];
            const u8 depth = std::max(g.nodes[edge.a].depth,
                                      g.nodes[edge.b].depth);
            if (edge.kind == EdgeKind::Passage && !edge.oneWay &&
                edge.lockId == 0 && depth < p.maxDepth &&
                edge.a != g.entrance && edge.b != g.entrance &&
                degree[edge.a] - 1 + static_cast<u32>(fanout(pattern)) <= 4 &&
                degree[edge.b] + 1 <= 4) {
                candidates.push_back(e);
            }
        }
        if (candidates.empty()) {
            continue;
        }
        const u32 pick = candidates[static_cast<size_t>(
            ctx.rng.range(0, static_cast<i32>(candidates.size()) - 1))];
        const MissionEdge edge = g.edges[pick];
        const u8 depth = static_cast<u8>(
            std::max(g.nodes[edge.a].depth, g.nodes[edge.b].depth) + 1);
        g.edges.erase(g.edges.begin() + pick);
        buildCycle(g, ctx, p, edge.a, edge.b, pattern, depth);
    }
}

// Dead ends: one or two rooms off a quiet room, closing on a reward. Some
// are secret. What dead ends are for.
void addSideBranches(MissionGraph& g, BuildContext& ctx,
                     const MissionParams& p) {
    for (i32 i = 0; i < p.sideBranches; ++i) {
        const vector<u32> degree = degrees(g);
        vector<u32> hosts;
        for (u32 n = 0; n < g.nodes.size(); ++n) {
            if (g.nodes[n].kind == NodeKind::Room && degree[n] <= 2 &&
                g.nodes[n].role != NodeRole::Antechamber) {
                hosts.push_back(n);
            }
        }
        if (hosts.empty()) {
            break;
        }
        const u32 host = hosts[static_cast<size_t>(
            ctx.rng.range(0, static_cast<i32>(hosts.size()) - 1))];
        const u8 depth = g.nodes[host].depth;
        const CyclePattern pattern = g.nodes[host].pattern;
        const EdgeKind kind =
            ctx.rng.chance(0.3) ? EdgeKind::Hidden : EdgeKind::Passage;
        const u32 reward = addNode(g, NodeKind::Reward, depth, pattern);
        addArc(g, host, reward, ctx.rng.range(0, 1), depth, pattern, kind);
    }
}

// Intensity: a ramp along the critical route that eases back after each
// lock opened; a node off the route takes a little less than the route
// node it hangs from.
void assignIntensity(MissionGraph& g) {
    const vector<u32> route = criticalRoute(g);
    vector<bool> rated(g.nodes.size(), false);
    if (route.size() > 1) {
        f32 level = 0.0f;
        const f32 climb = 1.2f / static_cast<f32>(route.size() - 1);
        for (size_t i = 0; i < route.size(); ++i) {
            const u32 n = route[i];
            if (i > 0) {
                level += climb;
                for (const MissionEdge& e : g.edges) {
                    const bool hop = (e.a == route[i - 1] && e.b == n) ||
                                     (e.b == route[i - 1] && e.a == n);
                    if (hop && e.kind == EdgeKind::Locked) {
                        level -= 0.2f; // a breath after the gate
                    }
                }
            }
            if (!rated[n]) {
                rated[n] = true;
                g.nodes[n].intensity = level < 0.0f ? 0.0f : level;
            }
        }
    }
    // Everything else, breadth-first from what is already rated.
    bool grew = true;
    while (grew) {
        grew = false;
        for (const MissionEdge& e : g.edges) {
            for (const auto& [known, fresh] :
                 { std::pair { e.a, e.b }, std::pair { e.b, e.a } }) {
                if (rated[known] && !rated[fresh]) {
                    rated[fresh] = true;
                    g.nodes[fresh].intensity = g.nodes[known].intensity * 0.85f;
                    grew = true;
                }
            }
        }
    }
    f32 peak = 0.0f;
    for (const MissionNode& node : g.nodes) {
        peak = node.intensity > peak ? node.intensity : peak;
    }
    for (MissionNode& node : g.nodes) {
        node.intensity = peak > 0.0f ? node.intensity / peak : 0.0f;
    }
    g.nodes[g.entrance].intensity = 0.0f;
    g.nodes[g.goal].intensity = 1.0f;
}

const char* nodeLabel(NodeKind k) {
    switch (k) {
    case NodeKind::Entrance: return "entrance";
    case NodeKind::Goal: return "goal";
    case NodeKind::Room: return "room";
    case NodeKind::Key: return "key";
    case NodeKind::Reward: return "reward";
    case NodeKind::Obstacle: return "obstacle";
    }
    return "?";
}

u64 keyBit(const MissionGraph& g, u32 node) {
    return g.nodes[node].kind == NodeKind::Key && g.nodes[node].lockId < 64
               ? 1ull << g.nodes[node].lockId
               : 0ull;
}

} // namespace

namespace {

MissionGraph buildOnce(const MissionParams& params, u32 seed) {
    MissionGraph g;
    BuildContext ctx { core::Rng { seed }, 0 };

    buildSkeleton(g, ctx, params);
    nestCycles(g, ctx, params);
    addSideBranches(g, ctx, params);

    // The service exit: goal -> key -> locked tunnel -> entrance. The lever
    // is only reachable through the goal, so the shortcut opens from
    // behind; the barrier shows from the entrance side.
    if (params.serviceExit) {
        const u32 lockId = ++ctx.nextLockId;
        const u32 exitKey = addNode(g, NodeKind::Key, 0,
                                    CyclePattern::SimpleLockKey, lockId);
        addEdge(g, g.goal, exitKey);
        addEdge(g, exitKey, g.entrance, EdgeKind::Locked, false, lockId);
    }
    assignIntensity(g);
    return g;
}

} // namespace

MissionGraph buildMissionGraph(const MissionParams& params) {
    // Every pattern keeps the cycle promise on its own; a nesting of them
    // may not (a one-way inside a locked pocket). The invariant decides:
    // an unsolvable draw is redrawn on the next seed of a fixed schedule.
    for (u32 attempt = 0; attempt < 16; ++attempt) {
        MissionGraph g = buildOnce(params, params.seed + attempt * 0x9E3779B9u);
        if (isSolvable(g)) {
            return g;
        }
    }
    MissionParams plain = params;
    plain.patterns = { CyclePattern::TwoAlternativePaths };
    plain.nestedCycles = 0;
    return buildOnce(plain, params.seed);
}

vector<u32> criticalRoute(const MissionGraph& g) {
    if (g.nodes.empty()) {
        return {};
    }
    // Breadth-first over play states (node, keys held), the state space
    // isSolvable walks; the first state on the goal ends the route.
    struct State {
        u32 node;
        u64 keys;
        i32 parent;
    };
    std::set<std::pair<u32, u64>> seen;
    vector<State> queue;
    const auto push = [&](u32 node, u64 keys, i32 parent) {
        keys |= keyBit(g, node);
        if (seen.insert({ node, keys }).second) {
            queue.push_back({ node, keys, parent });
        }
    };
    push(g.entrance, 0, -1);
    for (size_t head = 0; head < queue.size(); ++head) {
        const State s = queue[head];
        if (s.node == g.goal) {
            vector<u32> route;
            for (i32 at = static_cast<i32>(head); at >= 0;
                 at = queue[static_cast<size_t>(at)].parent) {
                route.push_back(queue[static_cast<size_t>(at)].node);
            }
            return { route.rbegin(), route.rend() };
        }
        for (const MissionEdge& e : g.edges) {
            if (e.kind == EdgeKind::Locked &&
                (e.lockId >= 64 || (s.keys & (1ull << e.lockId)) == 0)) {
                continue;
            }
            if (e.a == s.node) {
                push(e.b, s.keys, static_cast<i32>(head));
            }
            if (e.b == s.node && !e.oneWay) {
                push(e.a, s.keys, static_cast<i32>(head));
            }
        }
    }
    return {};
}

bool isSolvable(const MissionGraph& g) {
    if (g.nodes.empty()) {
        return false;
    }
    // Keys as a bitmask (lock ids are sequential and few).
    u32 maxLock = 0;
    for (const MissionEdge& e : g.edges) {
        maxLock = e.lockId > maxLock ? e.lockId : maxLock;
    }
    if (maxLock >= 63) {
        return false; // beyond any sane dungeon; refuse loudly
    }
    const auto keyBit = [&g](u32 node) -> u64 {
        return g.nodes[node].kind == NodeKind::Key
                   ? 1ull << g.nodes[node].lockId
                   : 0ull;
    };

    // Reachable set from (start, keys), collecting keys en route.
    const auto explore = [&g, &keyBit](u32 start, u64 startKeys) {
        vector<bool> in(g.nodes.size(), false);
        u64 keys = startKeys | keyBit(start);
        in[start] = true;
        bool grew = true;
        while (grew) {
            grew = false;
            for (const MissionEdge& e : g.edges) {
                if (e.kind == EdgeKind::Locked &&
                    (keys & (1ull << e.lockId)) == 0) {
                    continue;
                }
                const auto visit = [&](u32 n) {
                    if (!in[n]) {
                        in[n] = true;
                        keys |= keyBit(n);
                        grew = true;
                    }
                };
                if (in[e.a]) {
                    visit(e.b);
                }
                if (!e.oneWay && in[e.b]) {
                    visit(e.a);
                }
            }
        }
        return in;
    };

    // Everything must be reachable from the entrance.
    const vector<bool> fromEntrance = explore(g.entrance, 0);
    for (u32 n = 0; n < g.nodes.size(); ++n) {
        if (!fromEntrance[n]) {
            return false;
        }
    }

    // No-stranding over PLAY STATES (node, keys held): a player behind a
    // lock necessarily holds its key, and a player dropped by a one-way
    // may hold nothing — both must always have a way back to the
    // entrance. Key sets grow monotonically, so the state space is tiny.
    std::set<std::pair<u32, u64>> seen;
    vector<std::pair<u32, u64>> queue;
    const auto push = [&](u32 node, u64 keys) {
        keys |= keyBit(node);
        if (seen.insert({ node, keys }).second) {
            queue.push_back({ node, keys });
        }
    };
    push(g.entrance, 0);
    for (size_t head = 0; head < queue.size(); ++head) {
        const auto [node, keys] = queue[head];
        for (const MissionEdge& e : g.edges) {
            if (e.kind == EdgeKind::Locked &&
                (keys & (1ull << e.lockId)) == 0) {
                continue;
            }
            if (e.a == node) {
                push(e.b, keys);
            }
            if (e.b == node && !e.oneWay) {
                push(e.a, keys);
            }
        }
    }
    for (const auto& [node, keys] : seen) {
        if (!explore(node, keys)[g.entrance]) {
            return false;
        }
    }
    return true;
}

str toDot(const MissionGraph& g) {
    str out = "digraph mission {\n  rankdir=LR;\n";
    for (u32 n = 0; n < g.nodes.size(); ++n) {
        const MissionNode& node = g.nodes[n];
        out += "  n" + std::to_string(n) + " [label=\"" +
               nodeLabel(node.kind) + " " + std::to_string(n);
        if (node.lockId != 0) {
            out += " (lock " + std::to_string(node.lockId) + ")";
        }
        out += "\"";
        if (node.kind == NodeKind::Entrance || node.kind == NodeKind::Goal) {
            out += " shape=doublecircle";
        } else if (node.kind == NodeKind::Key ||
                   node.kind == NodeKind::Reward) {
            out += " shape=diamond";
        }
        out += "];\n";
    }
    for (const MissionEdge& e : g.edges) {
        out += "  n" + std::to_string(e.a) + " -> n" + std::to_string(e.b);
        str attrs;
        if (!e.oneWay) {
            attrs += " dir=both";
        }
        const EdgeKindTraits& traits = edgeTraits(e.kind);
        attrs += traits.dotStyle;
        if (traits.barred) {
            attrs += " label=\"lock " + std::to_string(e.lockId) + "\"";
        }
        if (!attrs.empty()) {
            out += " [" + attrs.substr(1) + "]";
        }
        out += ";\n";
    }
    for (const SightLine& sight : g.sights) {
        out += "  n" + std::to_string(sight.from) + " -> n" +
               std::to_string(sight.to) + " [style=dotted label=\"sees\"];\n";
    }
    out += "}\n";
    return out;
}

} // namespace dungeon
