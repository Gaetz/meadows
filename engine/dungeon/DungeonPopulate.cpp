#include "engine/dungeon/DungeonStages.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "engine/core/DetMath.hpp"

namespace dungeon {

namespace {

using Anchor = DungeonBakeResult::Anchor;

f32 yawBetween(const Vec3& from, const Vec3& to) {
    return glm::degrees(dmath::atan2(to.x - from.x, to.z - from.z));
}

// An anchor must stand where the nav grid baked a floor: tunnel bends and
// wall noise erode the nominal floors, and a prop placed outside them is
// buried in rock. Y stays the analytic floor plane (exact); the grid is the
// validity oracle. Actors additionally demand a wall-CLEAR column: a
// walkable cell 10 cm from the rock stands a spawned capsule half inside
// the wall.
bool walkable(const NavGrid& grid, const Vec3& p) {
    const u32 column = grid.columnOf(p.x, p.z);
    if (column == ~0u) {
        return false;
    }
    u32 begin = 0;
    u32 end = 0;
    grid.columnLevels(column, begin, end);
    for (u32 l = begin; l < end; ++l) {
        if (std::abs(grid.levels[l].floorY - p.y) <= kNavFloorSnap) {
            return true;
        }
    }
    return false;
}

bool standable(const NavGrid& grid, const Vec3& p) {
    if (!walkable(grid, p)) {
        return false;
    }
    const u32 column = grid.columnOf(p.x, p.z);
    const i32 ix = static_cast<i32>(column % grid.width);
    const i32 iz = static_cast<i32>(column / grid.width);
    return !grid.wallAdjacent(ix, iz, p.y);
}

// A spot predicate on the nav grid: `walkable` for props, `standable` for
// actors.
using FitsFn = bool (*)(const NavGrid& grid, const Vec3& p);

struct Context {
    DungeonBakeResult& result;
    const DungeonParams& params;
    core::Rng& rng;
};

// Links: a barrier across each Locked tunnel (the service exit's lever is
// returned as an override, keyed by lock id), an enemy on each Dangerous
// link.
vector<std::pair<u32, Vec3>> populateLinks(Context& ctx) {
    const SpaceGraph& space = ctx.result.space;
    // The service exit's lever overrides its Key station: it stands IN the
    // tunnel right behind the grille — pull, and you are at the gate.
    vector<std::pair<u32, Vec3>> leverOverrides;
    for (const Link& link : space.links) {
        if (edgeTraits(link.kind).barred && link.cells.size() >= 3) {
            const bool serviceExit =
                link.a == space.entrance || link.b == space.entrance;
            const BarrierCell cell = pickBarrierCell(link, space.entrance);
            ctx.result.anchors.push_back(
                { AnchorKind::Barrier, link.points[cell.index],
                  yawBetween(link.points[cell.index - 1],
                             link.points[cell.index + 1]),
                  link.lockId, cell.straight ? 1.0f : 1.6f });
            if (serviceExit) {
                // The tunnel cell on the NON-entrance side of the grille.
                const size_t last = link.cells.size() - 2;
                const size_t leverIdx =
                    link.a == space.entrance
                        ? std::min(cell.index + 1, last)
                        : (cell.index > 1 ? cell.index - 1 : cell.index);
                leverOverrides.push_back(
                    { link.lockId, link.points[leverIdx] });
            }
        }
        if (edgeTraits(link.kind).spawnsEnemy) {
            // The standable point of the link nearest its middle.
            const size_t count = link.points.size();
            const size_t mid = count / 2;
            for (size_t off = 0; off < count; ++off) {
                const size_t i =
                    off % 2 == 0 ? mid + off / 2 : mid - (off + 1) / 2;
                if (i >= count) {
                    continue;
                }
                if (standable(ctx.result.navGrid, link.points[i])) {
                    ctx.result.anchors.push_back({ AnchorKind::EnemySpawn,
                                                   link.points[i], 0.0f, 0 });
                    break;
                }
            }
        }
    }
    return leverOverrides;
}

// Stations by mission NodeKind: the lever in each Key station (unless a
// tunnel override claimed it), ore veins in Reward stations and dead ends,
// patrol points plus rolled enemies / bonus veins in plain ones. The only
// pass that draws from rng.
void populateStations(Context& ctx,
                      const vector<std::pair<u32, Vec3>>& leverOverrides) {
    const SpaceGraph& space = ctx.result.space;
    const NavGrid& grid = ctx.result.navGrid;
    core::Rng& rng = ctx.rng;

    // Degree-1 stations are the dead ends the place was dug FOR.
    vector<u32> degree(space.stations.size(), 0);
    for (const Link& link : space.links) {
        ++degree[link.a];
        ++degree[link.b];
    }

    const MissionGraph& mission = ctx.result.mission;
    for (u32 s = 0; s < space.stations.size(); ++s) {
        const Station& station = space.stations[s];
        const MissionNode& node = mission.nodes[station.missionNode];
        const Vec3 floor = station.floor;
        // A deterministic scatter offset keeps props off the exact centre
        // (where the player walks in looking); redrawn until the spot
        // passes `fits`, the validated centre as the fallback.
        const auto scatter = [&](FitsFn fits) {
            for (int attempt = 0; attempt < 8; ++attempt) {
                const Vec3 p =
                    floor +
                    Vec3 { static_cast<f32>(rng.unit() - 0.5) * station.radius,
                           0.0f,
                           static_cast<f32>(rng.unit() - 0.5) *
                               station.radius };
                if (fits(grid, p)) {
                    return p;
                }
            }
            return floor;
        };
        if (node.kind == NodeKind::Key) {
            Vec3 leverPos = floor;
            for (const auto& [lockId, pos] : leverOverrides) {
                if (lockId == node.lockId) {
                    leverPos = pos;
                    break; // lock ids are unique
                }
            }
            ctx.result.anchors.push_back(
                { AnchorKind::Lever, leverPos, 0.0f, node.lockId });
            continue;
        }
        if (node.kind == NodeKind::Reward) {
            ctx.result.anchors.push_back(
                { AnchorKind::OreVein, scatter(walkable), 0.0f, 0 });
            continue;
        }
        if (node.kind != NodeKind::Room) {
            continue;
        }
        ctx.result.anchors.push_back(
            { AnchorKind::PatrolPoint, floor, 0.0f, 0 });
        if (degree[s] <= 1 ||
            rng.chance(ctx.params.bonusVeinChancePerRoom)) {
            ctx.result.anchors.push_back(
                { AnchorKind::OreVein, scatter(walkable), 0.0f, 0 });
        }
        if (rng.chance(ctx.params.enemyChancePerRoom)) {
            ctx.result.anchors.push_back(
                { AnchorKind::EnemySpawn, scatter(standable),
                  static_cast<f32>(rng.range(0, 359)), 0 });
        }
    }
}

// The goal: the prize chest facing the way in, its guardian, and the flavor
// NPC beside the first ore vein.
void populateGoal(Context& ctx) {
    const SpaceGraph& space = ctx.result.space;
    const NavGrid& grid = ctx.result.navGrid;
    const Vec3 goalFloor = space.stations[space.goal].floor;
    const Vec3 entranceFloor = space.stations[space.entrance].floor;
    ctx.result.anchors.push_back({ AnchorKind::Chest, goalFloor,
                                   yawBetween(goalFloor, entranceFloor), 0 });
    // The guardian stands a step in front of the prize, facing the way in.
    const Vec3 guardPost = goalFloor + Vec3 { 2.0f, 0.0f, 2.0f };
    ctx.result.anchors.push_back(
        { AnchorKind::EnemySpawn,
          standable(grid, guardPost) ? guardPost : goalFloor,
          yawBetween(goalFloor, entranceFloor), 0 });
    if (const auto* firstVein = ctx.result.firstOf(AnchorKind::OreVein)) {
        const Vec3 vein = firstVein->position; // copied: the push reallocates
        const Vec3 beside = vein + Vec3 { 1.5f, 0.0f, -1.5f };
        ctx.result.anchors.push_back(
            { AnchorKind::NpcSpawn, standable(grid, beside) ? beside : vein,
              0.0f, 0 });
    }
}

// Marches from `from` (already at torch height) along `wallDir` until rock,
// and hangs a torch just short of it. No torch when the start is in rock or
// no wall comes within reach.
void hangTorch(DungeonBakeResult& result, const DensityField& field,
               const Vec3& from, const Vec3& wallDir) {
    constexpr f32 kReach = 8.0f;
    if (field.sample(from) >= 0.0f) {
        return;
    }
    f32 out = 0.0f;
    while (out < kReach && field.sample(from + wallDir * out) < 0.0f) {
        out += 0.2f;
    }
    if (out >= kReach) {
        return; // open air on that side: no wall to hang from
    }
    result.torches.push_back({ from + wallDir * (out - 0.4f), -wallDir });
}

} // namespace

BarrierCell pickBarrierCell(const Link& link, u32 entrance) {
    // The barrier stands on a tunnel CELL centre: cell centres are the
    // joints the bends never displace, so the gate is always inside the
    // carved tube. Prefer a cell with flat hops on both sides (a gate at a
    // ramp mouth gapes over the slope) — nearest the ENTRANCE mouth when
    // the lock touches the entrance (the service exit: the grille shows
    // from the entrance station), nearest the middle otherwise.
    const vector<GridPos>& cells = link.cells;
    const bool serviceExit = link.a == entrance || link.b == entrance;
    const size_t last = cells.size() - 2;
    const size_t target =
        !serviceExit         ? cells.size() / 2
        : link.a == entrance ? 1
                             : last;
    const auto straightAt = [&](size_t i) {
        return cells[i].x - cells[i - 1].x == cells[i + 1].x - cells[i].x &&
               cells[i].z - cells[i - 1].z == cells[i + 1].z - cells[i].z;
    };
    // Nearest flat cell to the target, straight cells beating turns (a gate
    // on a turn must span the junction's diagonal). The service exit keeps
    // distance first — its grille must stay at the entrance mouth; the
    // widened prop covers a diagonal.
    size_t best = target;
    size_t bestDistance = cells.size();
    bool bestStraight = false;
    for (size_t i = 1; i <= last; ++i) {
        if (cells[i - 1].floor != cells[i].floor ||
            cells[i].floor != cells[i + 1].floor) {
            continue;
        }
        const size_t distance = i > target ? i - target : target - i;
        const bool straight = straightAt(i);
        const bool better =
            serviceExit
                ? std::pair { distance, !straight } <
                      std::pair { bestDistance, !bestStraight }
                : std::pair { !straight, distance } <
                      std::pair { !bestStraight, bestDistance };
        if (better) {
            bestDistance = distance;
            bestStraight = straight;
            best = i;
        }
    }
    return { best, bestStraight };
}

void populateAnchors(DungeonBakeResult& result, const DungeonParams& params,
                     core::Rng& rng) {
    Context ctx { result, params, rng };
    const vector<std::pair<u32, Vec3>> leverOverrides = populateLinks(ctx);
    populateStations(ctx, leverOverrides);
    populateGoal(ctx);
}

void placeTorches(DungeonBakeResult& result, const DungeonParams& params,
                  const DensityField& field) {
    const SpaceGraph& space = result.space;
    const Vec3 up { 0.0f, 1.0f, 0.0f };
    const Vec3 torchHeight { 0.0f, 1.8f, 0.0f };

    // Lit tunnels: march the line, alternate walls every torchSpacing
    // meters. Unlit kinds (hidden passages) stay dark on purpose.
    u32 torchIndex = 0;
    for (const Link& link : space.links) {
        if (link.via != LinkKind::Tunnel || !edgeTraits(link.kind).lit) {
            continue;
        }
        f32 distanceLeft = params.torchSpacing * 0.5f;
        for (size_t i = 1; i < link.points.size(); ++i) {
            const Vec3& a = link.points[i - 1];
            const Vec3 seg = link.points[i] - a;
            const f32 len = glm::length(seg);
            if (len < 0.001f) {
                continue;
            }
            const Vec3 dir = seg / len;
            if (std::abs(dir.y) > 0.7f) {
                continue; // no torches down a shaft
            }
            f32 travelled = 0.0f;
            while (travelled + distanceLeft < len) {
                travelled += distanceLeft;
                distanceLeft = params.torchSpacing;
                const Vec3 side = glm::normalize(glm::cross(dir, up));
                hangTorch(result, field, a + dir * travelled + torchHeight,
                          (torchIndex++ % 2 == 0) ? side : -side);
            }
            distanceLeft -= len - travelled;
        }
    }

    // A station that opens on a void carries a torch on each cheek of its
    // mouth: from across the void, the lights mark where the ways are.
    for (const Station& station : space.stations) {
        if (station.space < 0) {
            continue;
        }
        const Vec3 side = glm::normalize(glm::cross(station.mouth, up));
        const Vec3 from = station.floor + torchHeight +
                          station.mouth * (station.radius * 0.5f);
        hangTorch(result, field, from, side);
        hangTorch(result, field, from, -side);
    }
}

} // namespace dungeon
