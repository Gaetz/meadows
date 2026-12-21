#include "engine/dungeon/DungeonStages.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dungeon {

namespace {

// A link is checked inside a band this wide round its own line, and this
// tall round its own floor: wide enough for a tunnel's bends, too narrow to
// borrow a neighbouring passage.
constexpr f32 kLinkHalfWidth = 4.0f;
constexpr f32 kLinkHalfHeight = 2.5f;
constexpr f32 kSnapRange = 2.5f;
constexpr u32 kNone = ~0u;

// The nav grid as a graph of levels: who walks to whom, who falls where.
struct Walk {
    const NavGrid& grid;
    vector<u32> columnOfLevel;
    // Ladders as pairs of levels (foot, top), joined both ways.
    vector<std::pair<u32, u32>> portals;

    explicit Walk(const NavGrid& g) : grid(g), columnOfLevel(g.levels.size()) {
        const u32 columns = grid.width * grid.depth;
        for (u32 c = 0; c < columns; ++c) {
            for (u32 l = grid.firstLevel[c]; l < grid.firstLevel[c + 1]; ++l) {
                columnOfLevel[l] = c;
            }
        }
    }

    Vec3 centre(u32 level) const {
        const u32 column = columnOfLevel[level];
        return { grid.originX +
                     (static_cast<f32>(column % grid.width) + 0.5f) *
                         grid.cellSize,
                 grid.levels[level].floorY,
                 grid.originZ +
                     (static_cast<f32>(column / grid.width) + 0.5f) *
                         grid.cellSize };
    }

    // The level nearest p's height in p's column, kNone past kSnapRange.
    u32 snap(const Vec3& p) const {
        const u32 column = grid.columnOf(p.x, p.z);
        if (column == ~0u) {
            return kNone;
        }
        u32 best = kNone;
        f32 bestDelta = kSnapRange;
        for (u32 l = grid.firstLevel[column]; l < grid.firstLevel[column + 1];
             ++l) {
            const f32 delta = std::abs(grid.levels[l].floorY - p.y);
            if (delta < bestDelta) {
                bestDelta = delta;
                best = l;
            }
        }
        return best;
    }

    // Calls visit(neighbour level, fell) for every level one move away:
    // the four neighbouring columns, a step up or down at most — and, with
    // `falls`, the floor a walker lands on when stepping off an edge (the
    // highest floor below whose air reaches up past the edge).
    template <typename Visit>
    void neighbours(u32 level, bool falls, Visit&& visit) const {
        const u32 column = columnOfLevel[level];
        const i32 ix = static_cast<i32>(column % grid.width);
        const i32 iz = static_cast<i32>(column / grid.width);
        const f32 y = grid.levels[level].floorY;
        for (const auto& [low, high] : portals) {
            if (low == level) {
                visit(high, false);
            } else if (high == level) {
                visit(low, false);
            }
        }
        static constexpr i32 kSteps[4][2] = {
            { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
        for (const auto& s : kSteps) {
            const i32 nx = ix + s[0];
            const i32 nz = iz + s[1];
            if (nx < 0 || nz < 0 || nx >= static_cast<i32>(grid.width) ||
                nz >= static_cast<i32>(grid.depth)) {
                continue;
            }
            const u32 next =
                static_cast<u32>(nz) * grid.width + static_cast<u32>(nx);
            u32 landing = kNone;
            for (u32 l = grid.firstLevel[next]; l < grid.firstLevel[next + 1];
                 ++l) {
                const NavGrid::Level& other = grid.levels[l];
                if (std::abs(other.floorY - y) <= kNavStep) {
                    visit(l, false);
                } else if (falls && other.floorY < y &&
                           other.floorY + other.clearance >= y + 1.0f) {
                    landing = l; // levels sort upward: the last is highest
                }
            }
            if (landing != kNone) {
                visit(landing, true);
            }
        }
    }
};

// Distance from p to the link's line in XZ, and the floor height the line
// has there. Vertical segments (a drop) accept any height between their
// ends.
bool insideBand(const Link& link, const Vec3& p) {
    for (size_t i = 1; i < link.points.size(); ++i) {
        const Vec3& a = link.points[i - 1];
        const Vec3& b = link.points[i];
        const f32 abx = b.x - a.x;
        const f32 abz = b.z - a.z;
        const f32 len2 = abx * abx + abz * abz;
        const f32 t = len2 > 1e-4f
                          ? std::clamp(((p.x - a.x) * abx + (p.z - a.z) * abz) /
                                           len2,
                                       0.0f, 1.0f)
                          : 0.0f;
        const f32 dx = p.x - (a.x + abx * t);
        const f32 dz = p.z - (a.z + abz * t);
        if (dx * dx + dz * dz > kLinkHalfWidth * kLinkHalfWidth) {
            continue;
        }
        const f32 lo = len2 > 1e-4f ? a.y + (b.y - a.y) * t : std::min(a.y, b.y);
        const f32 hi = len2 > 1e-4f ? lo : std::max(a.y, b.y);
        if (p.y >= lo - kLinkHalfHeight && p.y <= hi + kLinkHalfHeight) {
            return true;
        }
    }
    return false;
}

// Walks the link along its own line: a flood confined to the band round
// it, from its first point to its last.
bool linkWalkable(const Walk& walk, const Link& link) {
    if (link.points.size() < 2) {
        return false;
    }
    const u32 start = walk.snap(link.points.front());
    if (start == kNone) {
        return false;
    }
    const Vec3& end = link.points.back();
    vector<bool> seen(walk.grid.levels.size(), false);
    vector<u32> queue { start };
    seen[start] = true;
    for (size_t head = 0; head < queue.size(); ++head) {
        const u32 level = queue[head];
        const Vec3 at = walk.centre(level);
        const f32 dx = at.x - end.x;
        const f32 dz = at.z - end.z;
        if (dx * dx + dz * dz <= 4.0f &&
            std::abs(at.y - end.y) <= kNavFloorSnap + 0.3f) {
            return true;
        }
        walk.neighbours(level, link.oneWay, [&](u32 next, bool) {
            if (!seen[next] && insideBand(link, walk.centre(next))) {
                seen[next] = true;
                queue.push_back(next);
            }
        });
    }
    return false;
}

} // namespace

u32 clearSights(const SpaceGraph& space, const DensityField& field) {
    u32 clear = 0;
    for (const SightLine& sight : space.sights) {
        Vec3 eye;
        Vec3 target;
        sightEnds(space, sight, eye, target);
        const Vec3 line = target - eye;
        const f32 length = glm::length(line);
        bool open = length > 0.001f;
        for (f32 t = 0.0f; open && t <= length; t += 0.5f) {
            open = field.sample(eye + line * (t / length)) < 0.0f;
        }
        clear += open ? 1 : 0;
    }
    return clear;
}

bool navValidates(const SpaceGraph& space, const NavGrid& grid,
                  const Vec3& entrancePos, const vector<Ladder>& ladders) {
    if (grid.empty()) {
        return false;
    }
    Walk walk(grid);
    for (const Ladder& ladder : ladders) {
        const u32 low = walk.snap(ladder.foot + Vec3 { 0.0f, 0.3f, 0.0f });
        const u32 high = walk.snap(ladderTop(ladder) + Vec3 { 0.0f, 0.3f, 0.0f });
        if (low == kNone || high == kNone) {
            return false; // a ladder with no floor at one end
        }
        walk.portals.push_back({ low, high });
    }
    const u32 levelCount = static_cast<u32>(grid.levels.size());

    // Walk components: the sets of levels joined by plain steps.
    vector<u32> component(levelCount, kNone);
    u32 componentCount = 0;
    vector<u32> queue;
    for (u32 seed = 0; seed < levelCount; ++seed) {
        if (component[seed] != kNone) {
            continue;
        }
        component[seed] = componentCount;
        queue.assign(1, seed);
        for (size_t head = 0; head < queue.size(); ++head) {
            walk.neighbours(queue[head], false, [&](u32 next, bool) {
                if (component[next] == kNone) {
                    component[next] = componentCount;
                    queue.push_back(next);
                }
            });
        }
        ++componentCount;
    }
    // Falls between components, both directions of the list.
    vector<vector<u32>> fallsTo(componentCount);
    vector<vector<u32>> fallsFrom(componentCount);
    for (u32 level = 0; level < levelCount; ++level) {
        walk.neighbours(level, true, [&](u32 next, bool fell) {
            const u32 from = component[level];
            const u32 to = component[next];
            if (fell && from != to &&
                std::find(fallsTo[from].begin(), fallsTo[from].end(), to) ==
                    fallsTo[from].end()) {
                fallsTo[from].push_back(to);
                fallsFrom[to].push_back(from);
            }
        });
    }
    const auto reach = [&](u32 start, const vector<vector<u32>>& edges) {
        vector<bool> in(componentCount, false);
        vector<u32> pending { start };
        in[start] = true;
        for (size_t head = 0; head < pending.size(); ++head) {
            for (const u32 next : edges[pending[head]]) {
                if (!in[next]) {
                    in[next] = true;
                    pending.push_back(next);
                }
            }
        }
        return in;
    };

    const u32 entranceLevel = walk.snap(entrancePos);
    if (entranceLevel == kNone) {
        return false;
    }
    const u32 home = component[entranceLevel];
    const vector<bool> forward = reach(home, fallsTo);
    const vector<bool> back = reach(home, fallsFrom);

    for (const Station& station : space.stations) {
        const u32 level = walk.snap(station.floor + Vec3 { 0.0f, 0.3f, 0.0f });
        if (level == kNone || !forward[component[level]]) {
            return false;
        }
    }
    for (u32 c = 0; c < componentCount; ++c) {
        if (forward[c] && !back[c]) {
            return false; // a pit: reachable, no way home
        }
    }
    for (const Link& link : space.links) {
        if (!linkWalkable(walk, link)) {
            return false;
        }
    }
    return true;
}

} // namespace dungeon
