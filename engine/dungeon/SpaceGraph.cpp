#include "engine/dungeon/SpaceGraph.hpp"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

#include "engine/core/Rng.hpp"
#include "engine/terrain/Noise.hpp"

namespace dungeon {

namespace {

constexpr i32 kFree = -1;
// Plain two-way unlocked tunnels may cross each other (tunnels meeting is
// natural underground and cannot bypass a lock); locked, hidden and one-way
// tunnels stay exclusive so the D1 topology survives the carve.
constexpr i32 kCorridorShared = -2;
constexpr i32 kCorridorExclusive = -3;
// The air of a void and the rock kept clear around it: no tunnel, no
// station.
constexpr i32 kBlocked = -4;
// How far a bridge runs level along its span before it may slope.
constexpr f32 kBridgeFlat = 5.0f;
// How far under its lowest stations a flooded void's water stands.
constexpr f32 kWaterFreeboard = 0.6f;

struct Grid {
    i32 sx { 0 }, sz { 0 }, sf { 0 };
    vector<i32> cells; // kFree, kCorridor*, kBlocked, or a station index

    void init(const SpaceParams& p) {
        sx = p.gridX;
        sz = p.gridZ;
        sf = p.floors;
        cells.assign(static_cast<size_t>(sx * sz * sf), kFree);
    }
    bool inside(const GridPos& g) const {
        return g.x >= 0 && g.x < sx && g.z >= 0 && g.z < sz && g.floor >= 0 &&
               g.floor < sf;
    }
    i32 index(const GridPos& g) const {
        return (g.floor * sz + g.z) * sx + g.x;
    }
    i32& at(const GridPos& g) { return cells[static_cast<size_t>(index(g))]; }
    i32 at(const GridPos& g) const {
        return cells[static_cast<size_t>(index(g))];
    }
};

// Stations live on the even (x, z) sub-lattice — odd rows/columns stay free
// as tunnel channels — and NEVER on the outermost ring: a border station
// only has 2-3 of the 4 channels its degree may need.
bool stationSlot(const Grid& grid, const GridPos& g) {
    return g.x % 2 == 0 && g.z % 2 == 0 && g.x >= 2 && g.z >= 2 &&
           g.x <= grid.sx - 3 && g.z <= grid.sz - 3;
}

// --- Choosing the voids (mission level) ----------------------------------

i32 chasmRow(size_t member);
bool chasmStepIsDiagonal(size_t member);

// How many floors below the chain's first member a guest stands: one down
// when the gorge is deep enough to leave it above the floor, level with
// the first member otherwise.
i32 guestDrop(i32 deepest) {
    return deepest >= 2 ? 1 : 0;
}

// A void as decided on the mission graph, before any placement.
struct SpacePick {
    SpaceFamily family { SpaceFamily::Chasm };
    vector<u32> nodes; // chasm: in chain order, shallow end first
    vector<i32> drop;  // floors below the first member, per member
    i32 guest { -1 };  // a node shown across the void, not bridged to it
    bool flooded { false }; // water on its floor (a chasm only)
};

bool plainEdge(const MissionEdge& e) {
    return (e.kind == EdgeKind::Passage || e.kind == EdgeKind::Dangerous) &&
           !e.oneWay && e.lockId == 0;
}

// What a void connects beyond the mission's own edges.
void appendImplied(const SpacePick& pick, vector<MissionEdge>& out) {
    if (pick.family == SpaceFamily::Chamber) {
        // One open floor: every member reaches every other.
        for (size_t i = 0; i < pick.nodes.size(); ++i) {
            for (size_t j = i + 1; j < pick.nodes.size(); ++j) {
                out.push_back({ pick.nodes[i], pick.nodes[j],
                                EdgeKind::Passage, false, 0 });
            }
        }
        return;
    }
    // A chasm: stepping off any bank or bridge lands on the gorge floor,
    // level with its lowest members.
    i32 deepest = 0;
    for (const i32 d : pick.drop) {
        deepest = std::max(deepest, d);
    }
    for (size_t i = 0; i < pick.nodes.size(); ++i) {
        if (pick.drop[i] == deepest) {
            continue;
        }
        for (size_t j = 0; j < pick.nodes.size(); ++j) {
            if (pick.drop[j] == deepest) {
                out.push_back({ pick.nodes[i], pick.nodes[j],
                                EdgeKind::Passage, true, 0 });
            }
        }
    }
    // The guest stands above the gorge floor: it too can only jump —
    // unless the gorge has no depth, and then it simply walks in.
    if (pick.guest >= 0) {
        for (size_t j = 0; j < pick.nodes.size(); ++j) {
            if (pick.drop[j] == deepest) {
                out.push_back({ static_cast<u32>(pick.guest), pick.nodes[j],
                                EdgeKind::Passage,
                                guestDrop(deepest) < deepest, 0 });
            }
        }
    }
}

// Nodes reachable from the entrance without ever opening a lock.
vector<bool> keylessReach(const MissionGraph& g) {
    vector<bool> in(g.nodes.size(), false);
    vector<u32> queue { g.entrance };
    in[g.entrance] = true;
    for (size_t head = 0; head < queue.size(); ++head) {
        const u32 cur = queue[head];
        for (const MissionEdge& e : g.edges) {
            if (e.kind == EdgeKind::Locked) {
                continue;
            }
            u32 next = cur;
            if (e.a == cur) {
                next = e.b;
            } else if (e.b == cur && !e.oneWay) {
                next = e.a;
            }
            if (next != cur && !in[next]) {
                in[next] = true;
                queue.push_back(next);
            }
        }
    }
    return in;
}

// A set of voids is affordable when the mission, with everything they
// connect, still cannot strand the player and still hides behind its locks
// exactly what it hid before.
bool affordable(const MissionGraph& mission, const vector<SpacePick>& picks) {
    MissionGraph with = mission;
    for (const SpacePick& pick : picks) {
        appendImplied(pick, with.edges);
    }
    return isSolvable(with) && keylessReach(with) == keylessReach(mission);
}

vector<SpacePick> pickSpaces(const MissionGraph& mission,
                             const SpaceParams& params, core::Rng& rng) {
    vector<SpacePick> picks;
    const u32 count = static_cast<u32>(mission.nodes.size());
    if (params.spaces <= 0 || count < 3) {
        return picks;
    }
    // Mission depth from the entrance: a chasm descends as the mission
    // goes deeper.
    vector<i32> depth(count, -1);
    {
        vector<u32> queue { mission.entrance };
        depth[mission.entrance] = 0;
        for (size_t head = 0; head < queue.size(); ++head) {
            const u32 cur = queue[head];
            for (const MissionEdge& e : mission.edges) {
                const u32 other = e.a == cur ? e.b : (e.b == cur ? e.a : cur);
                if (other != cur && depth[other] < 0) {
                    depth[other] = depth[cur] + 1;
                    queue.push_back(other);
                }
            }
        }
    }
    const auto linked = [&mission](u32 a, u32 b) {
        for (const MissionEdge& e : mission.edges) {
            if ((e.a == a && e.b == b) || (e.a == b && e.b == a)) {
                return true;
            }
        }
        return false;
    };
    const auto plainlyLinked = [&mission](u32 a, u32 b) {
        for (const MissionEdge& e : mission.edges) {
            if (((e.a == a && e.b == b) || (e.a == b && e.b == a)) &&
                plainEdge(e)) {
                return true;
            }
        }
        return false;
    };

    vector<bool> taken(count, false);
    taken[mission.entrance] = true; // the entrance keeps its own bubble
    // The goal first — the heart of the place deserves the big space —
    // then the rest in a seeded order.
    vector<u32> starts;
    starts.push_back(mission.goal);
    for (u32 n = 0; n < count; ++n) {
        if (n != mission.goal && n != mission.entrance) {
            starts.push_back(n);
        }
    }
    for (size_t i = starts.size() - 1; i > 1; --i) {
        const size_t j =
            1 + static_cast<size_t>(rng.range(0, static_cast<i32>(i) - 1));
        std::swap(starts[i], starts[j]);
    }

    // A sight line wants a gorge of its own: its `from` end starts the
    // chain, its `to` end is the guest shown across. Those go first.
    vector<std::pair<u32, i32>> ordered; // start node, guest (-1 = none)
    if (params.sights) {
        for (const SightLine& sight : mission.sights) {
            if (sight.from != mission.entrance && !linked(sight.from, sight.to)) {
                ordered.push_back({ sight.from, static_cast<i32>(sight.to) });
            }
        }
    }
    for (const u32 start : starts) {
        ordered.push_back({ start, -1 });
    }

    for (const auto& [start, guest] : ordered) {
        if (static_cast<i32>(picks.size()) >= params.spaces) {
            break;
        }
        if (taken[start] || (guest >= 0 && taken[static_cast<size_t>(guest)])) {
            continue;
        }
        SpacePick pick;
        pick.family = guest < 0 && rng.chance(params.chamberShare)
                          ? SpaceFamily::Chamber
                          : SpaceFamily::Chasm;
        const i32 cap = pick.family == SpaceFamily::Chamber ? 4 : 6;
        const i32 want = std::min(
            cap, rng.range(params.spaceStationsMin, params.spaceStationsMax));
        pick.nodes.push_back(start);
        while (static_cast<i32>(pick.nodes.size()) < want) {
            // A chasm grows as a chain from either end, each newcomer
            // linked to its end alone; a chamber grows from any member,
            // every link among its members plain.
            vector<std::pair<u32, bool>> candidates; // node, joins the front
            for (u32 n = 0; n < count; ++n) {
                if (taken[n] || static_cast<i32>(n) == guest ||
                    std::find(pick.nodes.begin(), pick.nodes.end(), n) !=
                        pick.nodes.end()) {
                    continue;
                }
                if (pick.family == SpaceFamily::Chamber) {
                    bool joins = false;
                    bool clean = true;
                    for (const u32 m : pick.nodes) {
                        joins = joins || plainlyLinked(n, m);
                        clean = clean && (!linked(n, m) || plainlyLinked(n, m));
                    }
                    if (joins && clean) {
                        candidates.push_back({ n, false });
                    }
                    continue;
                }
                for (const bool front : { false, true }) {
                    const u32 end =
                        front ? pick.nodes.front() : pick.nodes.back();
                    // A gorge built for a view keeps its seeing end first
                    // and runs on into the place, never back to the door.
                    if (guest >= 0 && (front || depth[n] < depth[end])) {
                        continue;
                    }
                    if (!plainlyLinked(n, end)) {
                        continue;
                    }
                    bool induced = true;
                    for (const u32 m : pick.nodes) {
                        induced = induced && (m == end || !linked(n, m));
                    }
                    if (induced) {
                        candidates.push_back({ n, front });
                        break;
                    }
                }
            }
            if (candidates.empty()) {
                break;
            }
            const auto [node, front] = candidates[static_cast<size_t>(
                rng.range(0, static_cast<i32>(candidates.size()) - 1))];
            if (front) {
                pick.nodes.insert(pick.nodes.begin(), node);
            } else {
                pick.nodes.push_back(node);
            }
        }
        if (pick.nodes.size() < 2) {
            continue;
        }
        pick.drop.assign(pick.nodes.size(), 0);
        if (pick.family == SpaceFamily::Chasm) {
            // Shallow end first: the gorge descends as the mission goes
            // deeper. The goal, when it is a member, sits in the lower
            // half — the prize is down there.
            const auto goalAt = std::find(pick.nodes.begin(),
                                          pick.nodes.end(), mission.goal);
            const bool flip =
                guest >= 0 ? false
                : goalAt != pick.nodes.end()
                    ? 2 * (goalAt - pick.nodes.begin()) <
                          static_cast<std::ptrdiff_t>(pick.nodes.size()) - 1
                    : depth[pick.nodes.front()] > depth[pick.nodes.back()];
            if (flip) {
                std::reverse(pick.nodes.begin(), pick.nodes.end());
            }
            const i32 maxDrop = params.floors - 1;
            for (size_t i = 1; i < pick.nodes.size(); ++i) {
                const bool down = chasmStepIsDiagonal(i) &&
                                  pick.drop[i - 1] < maxDrop &&
                                  (i == 1 || rng.chance(0.75));
                pick.drop[i] = pick.drop[i - 1] + (down ? 1 : 0);
            }
        }
        pick.flooded = pick.family == SpaceFamily::Chasm &&
                       rng.chance(params.waterShare);
        // The guest only if no member is linked to it otherwise than by
        // a tunnel the lock rules: it is there to be seen, not reached.
        pick.guest = guest;
        picks.push_back(pick);
        if (!affordable(mission, picks)) {
            picks.back().guest = -1;
            if (!affordable(mission, picks)) {
                picks.pop_back();
                continue;
            }
        }
        for (const u32 n : pick.nodes) {
            taken[n] = true;
        }
        if (picks.back().guest >= 0) {
            taken[static_cast<size_t>(picks.back().guest)] = true;
        }
    }
    return picks;
}

// --- Placing a void on the grid ------------------------------------------

// A void laid out relative to an anchor: where its stations stand and which
// cells its air (and the rock kept clear around it) takes.
struct Layout {
    vector<GridPos> stations; // one per member, pick order
    vector<Vec3> mouths;      // unit XZ direction station -> void
    vector<GridPos> blocked;
    i32 extraFloorsUp { 0 }; // void floors above its highest station
};

// The row of a chasm's member along the gorge. Odd steps are DIAGONAL
// (two slots along, across the gorge), even steps straight across: only a
// diagonal bridge is long enough to step down a floor at a walkable slope.
i32 chasmRow(size_t member) {
    return 2 * static_cast<i32>((member + 1) / 2);
}

bool chasmStepIsDiagonal(size_t member) {
    return member % 2 == 1;
}

// `orient` 0..3: the chasm's axis (Z or X) and which bank comes first; the
// chamber's rotation of members round its four sides.
Layout layoutOf(const SpacePick& pick, const GridPos& anchor, i32 orient) {
    Layout out;
    i32 deepest = 0;
    for (const i32 d : pick.drop) {
        deepest = std::max(deepest, d);
    }
    if (pick.family == SpaceFamily::Chamber) {
        // Void x, z in [anchor + 1, anchor + 3]; one station at the middle
        // of each side, all on the cavern floor.
        static constexpr i32 kSides[4][2] = {
            { 0, 2 }, { 4, 2 }, { 2, 0 }, { 2, 4 } };
        for (size_t i = 0; i < pick.nodes.size(); ++i) {
            const auto& side =
                kSides[(i + static_cast<size_t>(orient)) % 4];
            out.stations.push_back(
                { anchor.x + side[0], anchor.z + side[1], anchor.floor });
            out.mouths.push_back(
                glm::normalize(Vec3 { static_cast<f32>(2 - side[0]), 0.0f,
                                      static_cast<f32>(2 - side[1]) }));
        }
        out.extraFloorsUp = anchor.floor > 0 ? 1 : 0;
        for (i32 f = anchor.floor - out.extraFloorsUp - 1; f <= anchor.floor;
             ++f) {
            for (i32 dz = 1; dz <= 3; ++dz) {
                for (i32 dx = 1; dx <= 3; ++dx) {
                    out.blocked.push_back(
                        { anchor.x + dx, anchor.z + dz, f });
                }
            }
        }
        return out;
    }
    // Chasm: a one-slot-wide gorge. Members alternate between its banks;
    // every odd step also moves two slots along it, so a diagonal bridge
    // is followed by a straight one (chasmRow).
    const bool alongX = (orient & 1) != 0;
    const bool flip = (orient & 2) != 0;
    const i32 lastRow = chasmRow(pick.nodes.size() - 1);
    const auto cell = [&](i32 across, i32 along, i32 floor) {
        return alongX ? GridPos { anchor.x + along, anchor.z + across, floor }
                      : GridPos { anchor.x + across, anchor.z + along, floor };
    };
    // A guest takes the head of the gorge: two slots before the first
    // member, on the bank across from it — the first thing seen from it,
    // with no bridge in between. The members move two slots down.
    const i32 shift = pick.guest >= 0 ? 2 : 0;
    for (size_t i = 0; i < pick.nodes.size(); ++i) {
        const bool far = ((i % 2) != 0) != flip;
        const i32 row = chasmRow(i) + shift;
        out.stations.push_back(
            cell(far ? 2 : 0, row, anchor.floor + pick.drop[i]));
        const f32 toward = far ? -1.0f : 1.0f;
        out.mouths.push_back(alongX ? Vec3 { 0.0f, 0.0f, toward }
                                    : Vec3 { toward, 0.0f, 0.0f });
    }
    if (pick.guest >= 0) {
        out.stations.push_back(
            cell(flip ? 0 : 2, 0, anchor.floor + guestDrop(deepest)));
        const f32 toward = flip ? 1.0f : -1.0f;
        out.mouths.push_back(alongX ? Vec3 { 0.0f, 0.0f, toward }
                                    : Vec3 { toward, 0.0f, 0.0f });
    }
    // A flooded gorge runs a slot further at each end: the shores up from
    // the water need the room.
    const i32 slack = pick.flooded ? 2 : 1;
    for (i32 f = anchor.floor - 1; f <= anchor.floor + deepest; ++f) {
        for (i32 along = -slack; along <= lastRow + shift + slack; ++along) {
            out.blocked.push_back(cell(1, along, f));
        }
    }
    return out;
}

// Every station on a free station slot, every void cell free. Cells above
// floor 0 do not exist and cost nothing; any other cell outside the grid
// fails the fit.
bool fits(const Grid& grid, const Layout& layout) {
    for (const GridPos& g : layout.stations) {
        if (!grid.inside(g) || !stationSlot(grid, g) || grid.at(g) != kFree) {
            return false;
        }
    }
    for (const GridPos& g : layout.blocked) {
        if (g.floor < 0) {
            continue;
        }
        if (!grid.inside(g) || grid.at(g) != kFree) {
            return false;
        }
    }
    return true;
}

// Deterministic expanding search for a void's anchor: rings of even slots
// round `near`, floors nearest `wantFloor` first, the four orientations in
// a seeded order.
bool placeSpace(const Grid& grid, const SpacePick& pick, const GridPos& near,
                i32 wantFloor, i32 firstOrient, GridPos& anchor,
                Layout& layout) {
    i32 deepest = 0;
    for (const i32 d : pick.drop) {
        deepest = std::max(deepest, d);
    }
    const i32 maxTop = grid.sf - 1 - deepest;
    if (maxTop < 0) {
        return false;
    }
    const i32 nearX = near.x & ~1;
    const i32 nearZ = near.z & ~1;
    for (i32 ring = 0; ring < grid.sx + grid.sz; ring += 2) {
        for (i32 df = 0; df <= 2 * grid.sf; ++df) {
            const i32 floor =
                wantFloor + (df % 2 == 1 ? -(df + 1) / 2 : df / 2);
            if (floor < 0 || floor > maxTop) {
                continue;
            }
            for (i32 dz = -ring; dz <= ring; dz += 2) {
                for (i32 dx = -ring; dx <= ring; dx += 2) {
                    if (std::max(std::abs(dx), std::abs(dz)) != ring) {
                        continue;
                    }
                    for (i32 o = 0; o < 4; ++o) {
                        const GridPos at { nearX + dx, nearZ + dz, floor };
                        const Layout candidate =
                            layoutOf(pick, at, (firstOrient + o) % 4);
                        if (fits(grid, candidate)) {
                            anchor = at;
                            layout = candidate;
                            return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

// Nearest free station slot to `anchor` from `minRing` outward, preferring
// `wantFloor`, scanning rings in a fixed order so the same seed replays.
// Later embedding attempts raise minRing: packed clusters starve the
// tunnel channels, and a bigger grid alone never loosens a nearest-slot
// cluster.
bool findFreeSlot(const Grid& grid, const GridPos& anchor, i32 wantFloor,
                  i32 minRing, GridPos& out) {
    for (i32 ring = minRing; ring < grid.sx + grid.sz; ++ring) {
        for (i32 df = 0; df < grid.sf; ++df) {
            // 0, -1, +1, -2, +2... around the wanted floor.
            const i32 floor =
                wantFloor + (df % 2 == 1 ? -(df + 1) / 2 : df / 2);
            if (floor < 0 || floor >= grid.sf) {
                continue;
            }
            for (i32 dz = -ring; dz <= ring; ++dz) {
                for (i32 dx = -ring; dx <= ring; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dz)) != ring) {
                        continue;
                    }
                    const GridPos g { anchor.x + dx, anchor.z + dz, floor };
                    if (grid.inside(g) && stationSlot(grid, g) &&
                        grid.at(g) == kFree) {
                        out = g;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

// --- Routing the tunnels --------------------------------------------------

// Routes a tunnel from station `a` to station `b` through FREE cells only.
// Moves: flat XZ steps, ramp steps (XZ + floor, walkable both ways), pure
// vertical drops on one-way edges, and ladders where the layout has them. Cheapest path, an already
// dug shareable tunnel costing less than fresh rock so plain tunnels merge;
// ties break on the cell index, so the route replays.
bool routeTunnel(Grid& grid, i32 a, i32 b, bool allowDrop, bool allowLadder,
                 bool shareable, vector<GridPos>& outPath) {
    constexpr i32 kUnvisited = -1;
    constexpr i32 kFlat = 10;
    constexpr i32 kReuse = 7;
    constexpr i32 kRamp = 16;
    constexpr i32 kDrop = 12;
    constexpr i32 kLadder = 14;
    const size_t total = grid.cells.size();
    vector<i32> prev(total, kUnvisited);
    vector<i32> cost(total, 0);
    std::set<std::pair<i32, i32>> open; // (cost, cell index): a total order
    const auto posOf = [&grid](i32 index) {
        return GridPos { index % grid.sx, (index / grid.sx) % grid.sz,
                         index / (grid.sx * grid.sz) };
    };
    for (i32 i = 0; i < static_cast<i32>(total); ++i) {
        if (grid.cells[static_cast<size_t>(i)] == a) {
            prev[static_cast<size_t>(i)] = i;
            open.insert({ 0, i });
        }
    }
    // Steps as {dx, dz, dfloor}, floor indices growing DOWNWARD: four flat
    // moves, eight ramps (XZ + one floor either way), one pure drop.
    static constexpr i32 kSteps[][3] = {
        { 1, 0, 0 },  { -1, 0, 0 },  { 0, 1, 0 },   { 0, -1, 0 },
        { 1, 0, 1 },  { -1, 0, 1 },  { 0, 1, 1 },   { 0, -1, 1 },
        { 1, 0, -1 }, { -1, 0, -1 }, { 0, 1, -1 },  { 0, -1, -1 },
        { 0, 0, 1 },  // straight down: a drop or a ladder, gated below
        { 0, 0, -1 }, // straight up: a ladder
    };
    const auto traversable = [&](const GridPos& g) {
        if (!grid.inside(g)) {
            return false;
        }
        const i32 occupant = grid.at(g);
        return occupant == kFree || occupant == a || occupant == b ||
               (shareable && occupant == kCorridorShared);
    };
    // Floor-changing hops never share: their tube crosses the vertical
    // prism of both columns mid-air, so any other tunnel through those
    // cells ends up pierced from above.
    const auto traversableStrict = [&](const GridPos& g) {
        if (!grid.inside(g)) {
            return false;
        }
        const i32 occupant = grid.at(g);
        return occupant == kFree || occupant == a || occupant == b;
    };
    i32 found = kUnvisited;
    vector<bool> closed(total, false);
    while (!open.empty() && found == kUnvisited) {
        const auto [curCost, curIndex] = *open.begin();
        open.erase(open.begin());
        if (closed[static_cast<size_t>(curIndex)]) {
            continue;
        }
        closed[static_cast<size_t>(curIndex)] = true;
        const GridPos cur = posOf(curIndex);
        if (grid.at(cur) == b) {
            found = curIndex;
            break;
        }
        for (const auto& s : kSteps) {
            const bool drop = s[0] == 0 && s[1] == 0;
            // A drop opens in a tunnel's floor, never in a station's: the
            // middle of a station is where its content stands. Landing in
            // one from above is the one-way point.
            const GridPos next { cur.x + s[0], cur.z + s[1],
                                 cur.floor + s[2] };
            if (drop) {
                if (!grid.inside(next) || grid.at(cur) >= 0) {
                    continue;
                }
                // Down a one-way: a drop, wherever it lands. Either way on
                // a two-way: a ladder, tunnel to tunnel.
                const bool falls = allowDrop && s[2] > 0;
                const bool climbs = allowLadder && grid.at(next) < 0;
                if (!falls && !climbs) {
                    continue;
                }
            }
            if (!grid.inside(next) ||
                !(s[2] != 0 ? traversableStrict(next) : traversable(next))) {
                continue;
            }
            const i32 nextIndex = grid.index(next);
            if (closed[static_cast<size_t>(nextIndex)]) {
                continue;
            }
            if (s[2] != 0 && !drop) {
                // Ramps run between CHANNEL cells only: a station's air
                // swallows the end of a ramp landing on its slot, leaving
                // the last stretch hovering over its floor. Stations are
                // always entered flat. Vertical drops may still land in
                // one: falling in is the one-way point.
                if (grid.at(cur) >= 0 || grid.at(next) >= 0) {
                    continue;
                }
                const GridPos prismA { cur.x, cur.z, next.floor };
                const GridPos prismB { next.x, next.z, cur.floor };
                if (!traversableStrict(prismA) ||
                    !traversableStrict(prismB)) {
                    continue;
                }
                // The commonest self-crossings, refused on the spot: a
                // ramp doubling back over or under the cell it came from,
                // and a hairpin — a ramp straight back over the ramp it
                // follows, whose floor would close the first one's head
                // room. The rest is caught on the final path below.
                const i32 before = prev[static_cast<size_t>(curIndex)];
                if (grid.index(prismB) == before) {
                    continue;
                }
                const GridPos came = posOf(before);
                if (came.floor != cur.floor && came.x == next.x &&
                    came.z == next.z) {
                    continue;
                }
            }
            const i32 step = drop ? (allowDrop ? kDrop : kLadder)
                             : s[2] != 0 ? kRamp
                             : grid.at(next) == kCorridorShared ? kReuse
                                                                : kFlat;
            const i32 nextCost = curCost + step;
            if (prev[static_cast<size_t>(nextIndex)] != kUnvisited &&
                cost[static_cast<size_t>(nextIndex)] <= nextCost) {
                continue;
            }
            prev[static_cast<size_t>(nextIndex)] = curIndex;
            cost[static_cast<size_t>(nextIndex)] = nextCost;
            open.insert({ nextCost, nextIndex });
        }
    }
    if (found == kUnvisited) {
        return false;
    }
    vector<GridPos> path;
    for (i32 cur = found;; cur = prev[static_cast<size_t>(cur)]) {
        path.push_back(posOf(cur));
        if (prev[static_cast<size_t>(cur)] == cur) {
            break;
        }
    }
    std::reverse(path.begin(), path.end());
    vector<GridPos> rampPrisms;
    // Self-crossing check on the FINAL path only (checking during the
    // search would sterilize it): no cell of this path may sit in the
    // vertical prism of one of its own ramp hops — the ramp would pierce
    // its own tunnel's ceiling and turn the edge one-way.
    for (size_t i = 1; i < path.size(); ++i) {
        const GridPos& p = path[i - 1];
        const GridPos& q = path[i];
        if (p.floor == q.floor || (p.x == q.x && p.z == q.z)) {
            continue;
        }
        const GridPos prisms[] = { { p.x, p.z, q.floor },
                                   { q.x, q.z, p.floor } };
        for (const GridPos& prism : prisms) {
            for (const GridPos& g : path) {
                if (g == prism) {
                    return false;
                }
            }
            // Nor may two ramps of the path share a prism cell: one would
            // run over the other.
            for (const GridPos& taken : rampPrisms) {
                if (taken == prism) {
                    return false;
                }
            }
        }
        rampPrisms.insert(rampPrisms.end(), prisms, prisms + 2);
    }
    const auto claim = [&](const GridPos& g, bool exclusive) {
        i32& cell = grid.at(g);
        if (cell == kFree || (exclusive && cell == kCorridorShared)) {
            cell = exclusive || !shareable ? kCorridorExclusive
                                           : kCorridorShared;
        }
    };
    // Floor-changing hops first: their pair AND vertical prism go exclusive
    // even on a shareable edge. Flat cells then take the edge's own class.
    for (size_t i = 1; i < path.size(); ++i) {
        const GridPos& p = path[i - 1];
        const GridPos& q = path[i];
        if (p.floor == q.floor) {
            continue;
        }
        claim(p, true);
        claim(q, true);
        if (p.x != q.x || p.z != q.z) {
            claim({ p.x, p.z, q.floor }, true);
            claim({ q.x, q.z, p.floor }, true);
        }
    }
    for (const GridPos& g : path) {
        claim(g, false);
    }
    outPath = std::move(path);
    return true;
}

f32 heightJitter(const SpaceParams& params, i32 x, i32 z) {
    // Low-frequency value noise: neighbouring slots stay correlated, so
    // the offsets read as gentle terrain, not as steps.
    return params.slotHeightJitter *
           (2.0f * render::noise::value(params.seed,
                                        static_cast<f32>(x) * 0.37f,
                                        static_cast<f32>(z) * 0.37f) -
            1.0f);
}

bool tryEmbed(const MissionGraph& mission, const SpaceParams& params,
              u32 attempt, SpaceGraph& out) {
    core::Rng rng(params.seed + attempt * 7919u);
    Grid grid;
    grid.init(params);

    const u32 nodeCount = static_cast<u32>(mission.nodes.size());
    // Later attempts try fewer voids: a mission too tight for two may
    // still take one, and a bubble-only layout always remains.
    SpaceParams picking = params;
    picking.spaces =
        std::max(0, params.spaces - static_cast<i32>(attempt / 32));
    const vector<SpacePick> picks = pickSpaces(mission, picking, rng);
    vector<i32> pickOf(nodeCount, -1);
    for (size_t p = 0; p < picks.size(); ++p) {
        for (const u32 n : picks[p].nodes) {
            pickOf[n] = static_cast<i32>(p);
        }
        if (picks[p].guest >= 0) {
            pickOf[static_cast<size_t>(picks[p].guest)] = static_cast<i32>(p);
        }
    }

    // Placement follows the mission graph breadth-first from the entrance,
    // each node landing near its already-placed parent; a void is placed
    // whole when its first member comes up.
    vector<u32> order;
    vector<u32> parent(nodeCount, 0);
    {
        vector<bool> seen(nodeCount, false);
        order.push_back(mission.entrance);
        seen[mission.entrance] = true;
        for (size_t head = 0; head < order.size(); ++head) {
            const u32 cur = order[head];
            for (const MissionEdge& e : mission.edges) {
                const u32 other = e.a == cur ? e.b : (e.b == cur ? e.a : cur);
                if (other != cur && !seen[other]) {
                    seen[other] = true;
                    parent[other] = cur;
                    order.push_back(other);
                }
            }
        }
        if (order.size() != nodeCount) {
            return false; // disconnected mission graph: nothing to embed
        }
    }

    out = SpaceGraph {};
    out.params = params;
    out.stations.resize(nodeCount);
    out.spaces.resize(picks.size());
    out.entrance = mission.entrance;
    out.goal = mission.goal;
    vector<bool> placed(nodeCount, false);
    const i32 spread = std::min(3, static_cast<i32>(attempt) / 6);
    // The far end of the grid on the deepest floor: where the goal goes,
    // before anything else clusters round the entrance.
    const GridPos farCorner { (params.gridX - 3) & ~1, (params.gridZ / 2) & ~1,
                              params.floors - 1 };

    const auto setStation = [&](u32 node, const GridPos& slot) {
        Station& station = out.stations[node];
        station.missionNode = node;
        station.pos = slot;
        station.floor = slotCenter(params, slot);
        station.radius = params.roomRadiusMin +
                         static_cast<f32>(rng.unit()) *
                             (params.roomRadiusMax - params.roomRadiusMin);
        grid.at(slot) = static_cast<i32>(node);
        placed[node] = true;
    };

    for (const u32 node : order) {
        if (placed[node]) {
            continue;
        }
        if (pickOf[node] >= 0) {
            const size_t p = static_cast<size_t>(pickOf[node]);
            const SpacePick& pick = picks[p];
            const bool holdsGoal =
                static_cast<i32>(mission.goal) == pick.guest ||
                std::find(pick.nodes.begin(), pick.nodes.end(),
                          mission.goal) != pick.nodes.end();
            const GridPos near =
                holdsGoal ? farCorner : out.stations[parent[node]].pos;
            GridPos anchor;
            Layout layout;
            if (!placeSpace(grid, pick, near, near.floor, rng.range(0, 3),
                            anchor, layout)) {
                return false;
            }
            Space& space = out.spaces[p];
            space.family = pick.family;
            space.stations = pick.nodes;
            if (pick.guest >= 0) {
                space.stations.push_back(static_cast<u32>(pick.guest));
                space.guest = pick.guest;
            }
            for (const GridPos& g : layout.blocked) {
                if (g.floor >= 0) {
                    grid.at(g) = kBlocked;
                }
            }
            // One height offset for the whole void: its stations share
            // floor planes with it and with each other.
            const f32 jitter = heightJitter(params, anchor.x, anchor.z);
            f32 lowest = 1e9f;
            f32 highest = -1e9f;
            for (size_t i = 0; i < space.stations.size(); ++i) {
                setStation(space.stations[i], layout.stations[i]);
                Station& station = out.stations[space.stations[i]];
                station.space = static_cast<i32>(p);
                station.mouth = layout.mouths[i];
                station.floor.y = -static_cast<f32>(station.pos.floor) *
                                      params.floorSpacing +
                                  jitter;
                lowest = std::min(lowest, station.floor.y);
                highest = std::max(highest, station.floor.y);
            }
            // The air box: the void's own cells, at every floor it spans.
            space.boxMin = Vec3 { 1e9f };
            space.boxMax = Vec3 { -1e9f };
            const f32 half = params.cellSpacing * 0.5f;
            for (const GridPos& g : layout.blocked) {
                const Vec3 c = slotCenter(params, { g.x, g.z, 0 });
                space.boxMin = glm::min(space.boxMin,
                                        Vec3 { c.x - half, 0.0f, c.z - half });
                space.boxMax = glm::max(space.boxMax,
                                        Vec3 { c.x + half, 0.0f, c.z + half });
            }
            space.floorY = lowest;
            if (pick.flooded) {
                // The surface stays a step under the lowest stations.
                space.waterY = lowest - kWaterFreeboard;
                space.floorY = space.waterY - params.waterDepth;
            }
            space.boxMin.y = space.floorY;
            space.boxMax.y = highest + params.spaceHeadroom +
                             static_cast<f32>(layout.extraFloorsUp) *
                                 params.floorSpacing;
            continue;
        }
        GridPos slot;
        if (node == mission.entrance) {
            // Floor 0, one slot in from the border: the outside door is a
            // marker teleport, so nothing needs the grid edge itself.
            slot = { 2, (params.gridZ / 2) & ~1, 0 };
            if (!grid.inside(slot) || grid.at(slot) != kFree) {
                return false; // grid too small to hold even the entrance
            }
            // The border-side channel stays tunnel-free: the exit door to
            // the overworld stands against that wall.
            grid.at({ slot.x - 1, slot.z, 0 }) = kCorridorExclusive;
        } else if (node == mission.goal) {
            if (!findFreeSlot(grid, farCorner, farCorner.floor, 0, slot)) {
                return false;
            }
        } else {
            const Station& from = out.stations[parent[node]];
            i32 wantFloor = from.pos.floor;
            if (params.floors > 1 && rng.chance(0.35)) {
                wantFloor += rng.chance(0.7) ? 1 : -1; // bias downward
                wantFloor = std::clamp(wantFloor, 0, params.floors - 1);
            }
            const i32 minRing = 1 + rng.range(0, spread);
            if (!findFreeSlot(grid, from.pos, wantFloor, minRing, slot)) {
                return false;
            }
        }
        setStation(node, slot);
    }

    for (const SpacePick& pick : picks) {
        appendImplied(pick, out.implied);
        for (const SightLine& sight : mission.sights) {
            if (static_cast<i32>(sight.to) == pick.guest &&
                std::find(pick.nodes.begin(), pick.nodes.end(), sight.from) !=
                    pick.nodes.end()) {
                out.sights.push_back(sight);
            }
        }
    }

    // Exclusive tunnels first: a locked, hidden or one-way tunnel cannot
    // cross anything, so it takes its way before the plain ones — which may
    // share cells — fill the channels round the stations.
    vector<u32> routing;
    for (const bool exclusive : { true, false }) {
        for (u32 i = 0; i < mission.edges.size(); ++i) {
            const MissionEdge& e = mission.edges[i];
            const bool shareable =
                !e.oneWay && e.lockId == 0 && edgeTraits(e.kind).shareable;
            if (shareable != exclusive) {
                routing.push_back(i);
            }
        }
    }
    out.links.resize(mission.edges.size());
    for (const u32 edgeIndex : routing) {
        const MissionEdge& e = mission.edges[edgeIndex];
        Link link;
        link.a = e.a;
        link.b = e.b;
        link.kind = e.kind;
        link.oneWay = e.oneWay;
        link.lockId = e.lockId;
        const Station& from = out.stations[e.a];
        const Station& to = out.stations[e.b];
        const bool sameVoid =
            from.space >= 0 && from.space == to.space &&
            out.spaces[static_cast<size_t>(from.space)].guest !=
                static_cast<i32>(e.a) &&
            out.spaces[static_cast<size_t>(from.space)].guest !=
                static_cast<i32>(e.b);
        if (sameVoid && plainEdge(e)) {
            const Space& space = out.spaces[static_cast<size_t>(from.space)];
            link.via = space.family == SpaceFamily::Chamber ? LinkKind::Open
                                                            : LinkKind::Bridge;
            if (link.via == LinkKind::Bridge) {
                // Flat from each station to the void's edge and a little
                // way out along the span, the slope between: a deck that
                // started sloping inside a station's pocket would part
                // from its floor in a step, and one that sloped from the
                // void's edge would dive under the other bridge leaving
                // the same landing before the two decks have parted.
                const f32 lead = params.cellSpacing * 0.5f + 0.5f;
                const Vec3 edgeA = from.floor + from.mouth * lead;
                const Vec3 edgeB = to.floor + to.mouth * lead;
                const Vec3 run { edgeB.x - edgeA.x, 0.0f, edgeB.z - edgeA.z };
                const f32 length = glm::length(run);
                const f32 flat = std::min(kBridgeFlat, length * 0.25f);
                const Vec3 along = length > 0.001f ? run / length : run;
                link.points = { from.floor, edgeA, edgeA + along * flat,
                                edgeB - along * flat, edgeB, to.floor };
            } else {
                // Across the open floor by the middle of the chamber: the
                // straight line between two of its sides cuts a corner
                // the rounded walls have kept.
                const Vec3 mid = (space.boxMin + space.boxMax) * 0.5f;
                link.points = { from.floor,
                                { mid.x, space.floorY, mid.z }, to.floor };
            }
            out.links[edgeIndex] = std::move(link);
            continue;
        }
        const bool shareable =
            !e.oneWay && e.lockId == 0 && edgeTraits(e.kind).shareable;
        if (!routeTunnel(grid, static_cast<i32>(e.a), static_cast<i32>(e.b),
                         e.oneWay, !e.oneWay && params.ladders, shareable,
                         link.cells)) {
            return false;
        }
        link.via = LinkKind::Tunnel;
        for (size_t i = 0; i < link.cells.size(); ++i) {
            const bool first = i == 0;
            const bool last = i + 1 == link.cells.size();
            link.points.push_back(first  ? from.floor
                                  : last ? to.floor
                                         : slotCenter(params, link.cells[i]));
        }
        out.links[edgeIndex] = std::move(link);
    }
    return true;
}

} // namespace

SpaceGraph buildSpaceGraph(const MissionGraph& mission,
                           const SpaceParams& params) {
    SpaceGraph graph;
    for (i32 attempt = 0; attempt < params.attempts; ++attempt) {
        // Congested missions get a growing grid every 6 failed attempts
        // (deterministic schedule): embedding then succeeds by construction
        // instead of failing seed by seed. graph.params carries the grid
        // actually used, so later stages follow.
        SpaceParams grown = params;
        grown.gridX += 2 * (attempt / 6);
        grown.gridZ += 2 * (attempt / 6);
        if (tryEmbed(mission, grown, static_cast<u32>(attempt), graph)) {
            return graph;
        }
    }
    graph = SpaceGraph {};
    graph.params = params;
    return graph; // empty: caller retunes (bigger grid, fewer nodes)
}

Vec3 slotCenter(const SpaceParams& params, const GridPos& pos) {
    return { (static_cast<f32>(pos.x) + 0.5f) * params.cellSpacing,
             -static_cast<f32>(pos.floor) * params.floorSpacing +
                 heightJitter(params, pos.x, pos.z),
             (static_cast<f32>(pos.z) + 0.5f) * params.cellSpacing };
}

void sightEnds(const SpaceGraph& graph, const SightLine& sight, Vec3& eye,
               Vec3& target) {
    const Station& from = graph.stations[sight.from];
    const Station& to = graph.stations[sight.to];
    const f32 lead = graph.params.cellSpacing * 0.5f;
    eye = from.floor + from.mouth * lead + Vec3 { 0.0f, 1.6f, 0.0f };
    target = to.floor + to.mouth * (lead - 1.5f) + Vec3 { 0.0f, 1.4f, 0.0f };
}

bool isSolvable(const MissionGraph& mission, const SpaceGraph& graph) {
    if (graph.stations.empty() ||
        graph.stations.size() != mission.nodes.size()) {
        return false;
    }
    // Stations are indexed by mission node: the embedding as a mission
    // graph is the mission's nodes with the links and the implied edges.
    MissionGraph proxy;
    proxy.nodes = mission.nodes;
    for (const Link& link : graph.links) {
        proxy.edges.push_back(
            { link.a, link.b, link.kind, link.oneWay, link.lockId });
    }
    proxy.edges.insert(proxy.edges.end(), graph.implied.begin(),
                       graph.implied.end());
    proxy.entrance = graph.entrance;
    proxy.goal = graph.goal;
    return isSolvable(proxy);
}

str toAscii(const SpaceGraph& graph) {
    const SpaceParams& p = graph.params;
    str out;
    for (i32 f = 0; f < p.floors; ++f) {
        out += "floor " + std::to_string(f) + "\n";
        for (i32 z = 0; z < p.gridZ; ++z) {
            for (i32 x = 0; x < p.gridX; ++x) {
                char c = '.';
                const Vec3 centre = slotCenter(p, { x, z, f });
                for (const Space& space : graph.spaces) {
                    if (centre.x > space.boxMin.x && centre.x < space.boxMax.x &&
                        centre.z > space.boxMin.z && centre.z < space.boxMax.z &&
                        centre.y > space.boxMin.y - 0.5f * p.floorSpacing &&
                        centre.y < space.boxMax.y) {
                        c = '~';
                    }
                }
                for (const Link& link : graph.links) {
                    for (const GridPos& g : link.cells) {
                        if (g.x == x && g.z == z && g.floor == f) {
                            c = '#';
                        }
                    }
                }
                for (u32 s = 0; s < graph.stations.size(); ++s) {
                    const Station& station = graph.stations[s];
                    if (station.pos.x != x || station.pos.z != z ||
                        station.pos.floor != f) {
                        continue;
                    }
                    c = s == graph.entrance ? 'E'
                        : s == graph.goal   ? 'G'
                                            : 'o';
                }
                out += c;
            }
            out += '\n';
        }
        out += '\n';
    }
    return out;
}

} // namespace dungeon
