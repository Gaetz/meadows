#include "engine/dungeon/DungeonMetrics.hpp"

#include <algorithm>
#include <cstdio>
#include <set>
#include <utility>

namespace dungeon {

namespace {

constexpr f32 kEyeHeight = 1.6f;
constexpr f32 kSightReach = 120.0f;
constexpr f32 kTallClearance = 6.0f;
// A deck thicker than this is a rock floor between two galleries, not a
// bridge or a balcony.
constexpr f32 kDeckThickness = 3.0f;
constexpr u32 kSightSamples = 256;

// Free distance from `eye` along `dir` (unit, horizontal). Steps by the
// field's own distance bound less its margin, never under a quarter meter.
f32 freeDistance(const DensityFn& density, const Vec3& eye, const Vec3& dir,
                 f32 margin) {
    f32 t = 0.0f;
    while (t < kSightReach) {
        const f32 d = density(eye + dir * t);
        if (d >= 0.0f) {
            break;
        }
        t += std::max(0.25f, -d - margin);
    }
    return std::min(t, kSightReach);
}

} // namespace

DungeonMetrics measureMission(const MissionGraph& g) {
    DungeonMetrics m;
    m.nodes = static_cast<u32>(g.nodes.size());
    m.edges = static_cast<u32>(g.edges.size());
    if (g.nodes.empty()) {
        return m;
    }
    m.cycles = m.edges + 1 > m.nodes ? m.edges + 1 - m.nodes : 0;

    vector<u32> degree(g.nodes.size(), 0);
    for (const MissionEdge& e : g.edges) {
        ++degree[e.a];
        ++degree[e.b];
        m.locks += e.kind == EdgeKind::Locked ? 1 : 0;
    }
    for (u32 n = 0; n < g.nodes.size(); ++n) {
        m.decisions += degree[n] >= 3 ? 1 : 0;
        m.deadEnds +=
            degree[n] == 1 && n != g.entrance && n != g.goal ? 1 : 0;
    }

    // Breadth-first over play states (node, keys held), the same state
    // space isSolvable walks: the first time the goal comes out is the
    // critical path.
    const auto keyBit = [&g](u32 node) -> u64 {
        return g.nodes[node].kind == NodeKind::Key && g.nodes[node].lockId < 64
                   ? 1ull << g.nodes[node].lockId
                   : 0ull;
    };
    struct State {
        u32 node;
        u64 keys;
        u32 steps;
    };
    std::set<std::pair<u32, u64>> seen;
    vector<State> queue;
    const auto push = [&](u32 node, u64 keys, u32 steps) {
        keys |= keyBit(node);
        if (seen.insert({ node, keys }).second) {
            queue.push_back({ node, keys, steps });
        }
    };
    push(g.entrance, 0, 0);
    for (size_t head = 0; head < queue.size(); ++head) {
        const State s = queue[head];
        if (s.node == g.goal) {
            m.criticalPath = s.steps;
            break;
        }
        for (const MissionEdge& e : g.edges) {
            if (e.kind == EdgeKind::Locked &&
                (e.lockId >= 64 || (s.keys & (1ull << e.lockId)) == 0)) {
                continue;
            }
            if (e.a == s.node) {
                push(e.b, s.keys, s.steps + 1);
            }
            if (e.b == s.node && !e.oneWay) {
                push(e.a, s.keys, s.steps + 1);
            }
        }
    }
    return m;
}

void measureSpace(DungeonMetrics& m, const NavGrid& grid,
                  const DensityFn& density, f32 margin) {
    m.walkableCells = static_cast<u32>(grid.levels.size());
    if (grid.empty()) {
        return;
    }
    // Eight fixed headings (no trigonometry: the readings replay on every
    // platform).
    constexpr f32 kDiag = 0.70710678f;
    const Vec3 headings[] = {
        { 1.0f, 0.0f, 0.0f },   { kDiag, 0.0f, kDiag },
        { 0.0f, 0.0f, 1.0f },   { -kDiag, 0.0f, kDiag },
        { -1.0f, 0.0f, 0.0f },  { -kDiag, 0.0f, -kDiag },
        { 0.0f, 0.0f, -1.0f },  { kDiag, 0.0f, -kDiag },
    };
    const u32 stride =
        std::max<u32>(1, m.walkableCells / kSightSamples);

    vector<f32> sights;
    u32 tall = 0;
    for (u32 iz = 0; iz < grid.depth; ++iz) {
        for (u32 ix = 0; ix < grid.width; ++ix) {
            const u32 column = iz * grid.width + ix;
            u32 begin = 0;
            u32 end = 0;
            grid.columnLevels(column, begin, end);
            for (u32 l = begin; l < end; ++l) {
                const NavGrid::Level& level = grid.levels[l];
                m.clearanceMax = std::max(m.clearanceMax, level.clearance);
                tall += level.clearance >= kTallClearance ? 1 : 0;
                // The floor below in this column, when its air reaches up
                // to the underside of this one.
                if (l > begin) {
                    const NavGrid::Level& below = grid.levels[l - 1];
                    const f32 deck =
                        level.floorY - (below.floorY + below.clearance);
                    m.overlookCells += deck <= kDeckThickness ? 1 : 0;
                }
                if (l % stride != 0) {
                    continue;
                }
                const Vec3 eye {
                    grid.originX +
                        (static_cast<f32>(ix) + 0.5f) * grid.cellSize,
                    level.floorY + kEyeHeight,
                    grid.originZ +
                        (static_cast<f32>(iz) + 0.5f) * grid.cellSize,
                };
                for (const Vec3& heading : headings) {
                    sights.push_back(
                        freeDistance(density, eye, heading, margin));
                }
            }
        }
    }
    m.tallShare = static_cast<f32>(tall) / static_cast<f32>(m.walkableCells);
    if (!sights.empty()) {
        f64 sum = 0.0;
        for (const f32 s : sights) {
            sum += s;
        }
        m.sightMean = static_cast<f32>(sum / static_cast<f64>(sights.size()));
        std::sort(sights.begin(), sights.end());
        m.sightP90 = sights[(sights.size() * 9) / 10];
    }
}

str toText(const DungeonMetrics& m) {
    char line[512];
    std::snprintf(
        line, sizeof(line),
        "nodes %u, edges %u, cycles %u, locks %u, decisions %u, "
        "dead ends %u, critical path %u\n"
        "walkable %u, sight mean %.1f m / p90 %.1f m, clearance max %.1f m, "
        "tall %.0f %%, overlooks %u, spaces %u, bridges %u, triangles %u",
        m.nodes, m.edges, m.cycles, m.locks, m.decisions, m.deadEnds,
        m.criticalPath, m.walkableCells, static_cast<f64>(m.sightMean),
        static_cast<f64>(m.sightP90), static_cast<f64>(m.clearanceMax),
        static_cast<f64>(m.tallShare * 100.0f), m.overlookCells, m.spaces,
        m.bridges, m.triangles);
    return line;
}

str sectionAscii(const DensityFn& density, const Vec3& a, const Vec3& b,
                 f32 yMin, f32 yMax, f32 step) {
    str out;
    const Vec3 flat { b.x - a.x, 0.0f, b.z - a.z };
    const f32 length = glm::length(flat);
    if (length < step || yMax <= yMin || step <= 0.0f) {
        return out;
    }
    const Vec3 dir = flat / length;
    const i32 columns = static_cast<i32>(length / step) + 1;
    const i32 rows = static_cast<i32>((yMax - yMin) / step) + 1;
    out.reserve(static_cast<size_t>((columns + 1) * rows));
    for (i32 row = rows - 1; row >= 0; --row) {
        const f32 y = yMin + static_cast<f32>(row) * step;
        for (i32 c = 0; c < columns; ++c) {
            const Vec3 p { a.x + dir.x * static_cast<f32>(c) * step, y,
                           a.z + dir.z * static_cast<f32>(c) * step };
            out += density(p) < 0.0f ? ' ' : '#';
        }
        out += '\n';
    }
    return out;
}

} // namespace dungeon
