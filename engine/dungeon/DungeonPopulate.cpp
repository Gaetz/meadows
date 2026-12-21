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
    const DensityField& field;
    vector<i32> setpieceUses; // per params.populate.setpieces entry
};

// A slot of `role` fit for `intensity`: drawn by weight among the entries
// whose range holds it, among all of them when none does. 0 = empty pool.
u32 pickSlot(Context& ctx, SpawnRole role, f32 intensity) {
    const vector<SpawnEntry>& pool =
        ctx.params.populate.pools[static_cast<size_t>(role)];
    for (const bool ranged : { true, false }) {
        f32 total = 0.0f;
        for (const SpawnEntry& e : pool) {
            if (!ranged ||
                (intensity >= e.minIntensity && intensity <= e.maxIntensity)) {
                total += e.weight;
            }
        }
        if (total <= 0.0f) {
            continue;
        }
        f32 roll = static_cast<f32>(ctx.rng.unit()) * total;
        u32 last = 0;
        for (const SpawnEntry& e : pool) {
            if (ranged &&
                (intensity < e.minIntensity || intensity > e.maxIntensity)) {
                continue;
            }
            last = e.slot;
            roll -= e.weight;
            if (roll <= 0.0f) {
                return e.slot;
            }
        }
        return last;
    }
    return 0;
}

void push(Context& ctx, AnchorKind kind, const Vec3& position, f32 yawDeg,
          u32 slot, u32 lockId = 0, f32 width = 1.0f) {
    Anchor anchor;
    anchor.kind = kind;
    anchor.position = position;
    anchor.yawDeg = yawDeg;
    anchor.lockId = lockId;
    anchor.width = width;
    anchor.slot = slot;
    ctx.result.anchors.push_back(anchor);
}

// Links: a barrier across each Locked tunnel (the service exit's lever is
// returned as an override, keyed by lock id), a hostile on each Dangerous
// link.
vector<std::pair<u32, Vec3>> populateLinks(Context& ctx) {
    const SpaceGraph& space = ctx.result.space;
    const MissionGraph& mission = ctx.result.mission;
    // The service exit's lever overrides its Key station: it stands IN the
    // tunnel right behind the grille — pull, and you are at the gate.
    vector<std::pair<u32, Vec3>> leverOverrides;
    for (const Link& link : space.links) {
        const f32 intensity = std::max(mission.nodes[link.a].intensity,
                                       mission.nodes[link.b].intensity);
        if (edgeTraits(link.kind).barred && link.cells.size() >= 3) {
            const bool serviceExit =
                link.a == space.entrance || link.b == space.entrance;
            const BarrierCell cell = pickBarrierCell(link, space.entrance);
            push(ctx, AnchorKind::Barrier, link.points[cell.index],
                 yawBetween(link.points[cell.index - 1],
                            link.points[cell.index + 1]),
                 pickSlot(ctx, SpawnRole::Barrier, intensity), link.lockId,
                 cell.straight ? 1.0f : 1.6f);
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
                    push(ctx, AnchorKind::EnemySpawn, link.points[i], 0.0f,
                         pickSlot(ctx, SpawnRole::Enemy, intensity));
                    break;
                }
            }
        }
    }
    return leverOverrides;
}

// What a station is, for the set pieces: its named part of the place
// first, then what its node is, then how it sits in space.
bool matchesSite(SetpieceSite site, const MissionNode& node,
                 const Station& station, u32 degree) {
    switch (site) {
    case SetpieceSite::Any: return true;
    case SetpieceSite::DeadEnd:
        return node.kind == NodeKind::Room && degree <= 1;
    case SetpieceSite::Reward: return node.kind == NodeKind::Reward;
    case SetpieceSite::Obstacle: return node.kind == NodeKind::Obstacle;
    case SetpieceSite::Heart: return node.role == NodeRole::Heart;
    case SetpieceSite::Antechamber: return node.role == NodeRole::Antechamber;
    case SetpieceSite::Vault: return node.role == NodeRole::Vault;
    case SetpieceSite::Rim: return station.space >= 0;
    }
    return false;
}

// One set piece for the station, or none: by weight among those that fit
// its site and intensity and have uses left. A piece asking for a named
// site beats the ones that fit anywhere.
const Setpiece* drawSetpiece(Context& ctx, const MissionNode& node,
                             const Station& station, u32 degree) {
    const vector<Setpiece>& pieces = ctx.params.populate.setpieces;
    for (const bool named : { true, false }) {
        f32 total = 0.0f;
        const auto fits = [&](size_t i) {
            const Setpiece& piece = pieces[i];
            return (piece.site != SetpieceSite::Any) == named &&
                   ctx.setpieceUses[i] < piece.maxPerDungeon &&
                   node.intensity >= piece.minIntensity &&
                   node.intensity <= piece.maxIntensity &&
                   matchesSite(piece.site, node, station, degree);
        };
        for (size_t i = 0; i < pieces.size(); ++i) {
            total += fits(i) ? pieces[i].weight : 0.0f;
        }
        if (total <= 0.0f) {
            continue;
        }
        // The named places are always dressed; a plain one by chance.
        if (!named && !ctx.rng.chance(ctx.params.populate.setpieceChance)) {
            return nullptr;
        }
        f32 roll = static_cast<f32>(ctx.rng.unit()) * total;
        for (size_t i = 0; i < pieces.size(); ++i) {
            if (!fits(i)) {
                continue;
            }
            roll -= pieces[i].weight;
            if (roll <= 0.0f || i + 1 == pieces.size()) {
                ++ctx.setpieceUses[i];
                return &pieces[i];
            }
        }
    }
    return nullptr;
}

// The floor point of a station's wall in direction `dir`, half a meter
// short of the rock.
Vec3 atWall(const DensityField& field, const Vec3& floor, const Vec3& dir) {
    const Vec3 chest = floor + Vec3 { 0.0f, 1.2f, 0.0f };
    f32 out = 0.0f;
    while (out < 14.0f && field.sample(chest + dir * (out + 0.25f)) < 0.0f) {
        out += 0.25f;
    }
    return floor + dir * std::max(0.0f, out - 0.5f);
}

// Stations: the lock's lever, what dead ends and rewards keep, hostiles by
// intensity, a set piece where one fits, patrol points.
void populateStations(Context& ctx,
                      const vector<std::pair<u32, Vec3>>& leverOverrides) {
    const SpaceGraph& space = ctx.result.space;
    const NavGrid& grid = ctx.result.navGrid;
    const MissionGraph& mission = ctx.result.mission;
    core::Rng& rng = ctx.rng;

    // The first link of a station is its way in: the mission lists a
    // node's edges in the order the place was built toward it.
    vector<u32> degree(space.stations.size(), 0);
    vector<Vec3> wayIn(space.stations.size(), Vec3 { 0.0f });
    for (const Link& link : space.links) {
        const Vec3 fromA = link.points[1] - link.points[0];
        const Vec3 fromB = link.points[link.points.size() - 2] -
                           link.points.back();
        if (degree[link.a]++ == 0) {
            wayIn[link.a] = fromA;
        }
        if (degree[link.b]++ == 0) {
            wayIn[link.b] = fromB;
        }
    }

    for (u32 s = 0; s < space.stations.size(); ++s) {
        const Station& station = space.stations[s];
        const MissionNode& node = mission.nodes[station.missionNode];
        const Vec3 floor = station.floor;
        Vec3 inward { wayIn[s].x, 0.0f, wayIn[s].z };
        inward = glm::length(inward) > 0.01f ? glm::normalize(inward)
                                             : Vec3 { 1.0f, 0.0f, 0.0f };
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
        const auto place = [&](FeaturePlace where, FitsFn fits) {
            const auto usable = [&](const Vec3& p) {
                return fits(grid, p) ? p : scatter(fits);
            };
            switch (where) {
            case FeaturePlace::Centre: return floor;
            case FeaturePlace::Scatter: return scatter(fits);
            case FeaturePlace::Wall: {
                const f32 turn =
                    static_cast<f32>(rng.unit()) * 6.2831853f;
                return usable(atWall(ctx.field, floor,
                                     { dmath::cos(turn), 0.0f,
                                       dmath::sin(turn) }));
            }
            case FeaturePlace::WayIn:
                return usable(floor + inward * (station.radius * 0.45f));
            case FeaturePlace::FarEnd:
                return usable(atWall(ctx.field, floor, -inward));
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
            push(ctx, AnchorKind::Lever, leverPos, 0.0f,
                 pickSlot(ctx, SpawnRole::Lever, node.intensity), node.lockId);
            continue;
        }
        if (node.kind == NodeKind::Entrance || node.kind == NodeKind::Goal) {
            continue; // the door, and the goal pass below
        }

        if (const Setpiece* piece = drawSetpiece(ctx, node, station, degree[s])) {
            for (const SetpieceFeature& feature : piece->features) {
                const i32 count = rng.range(feature.countMin, feature.countMax);
                for (i32 i = 0; i < count; ++i) {
                    const Vec3 at = place(feature.place,
                                          feature.actor ? standable : walkable);
                    push(ctx,
                         feature.actor ? AnchorKind::EnemySpawn
                                       : AnchorKind::Prop,
                         at, yawBetween(at, floor), feature.slot);
                }
            }
        }

        if (node.kind == NodeKind::Reward ||
            (node.kind == NodeKind::Room &&
             (degree[s] <= 1 ||
              rng.chance(ctx.params.populate.bonusResourceChance)))) {
            push(ctx, AnchorKind::Resource, scatter(walkable), 0.0f,
                 pickSlot(ctx, SpawnRole::Resource, node.intensity));
        }
        if (node.kind == NodeKind::Reward) {
            continue;
        }
        if (node.kind == NodeKind::Room) {
            push(ctx, AnchorKind::PatrolPoint, floor, 0.0f, 0);
        }
        // Hostiles: an obstacle is held by a guardian, with a second
        // behind it deep in the place; a plain station takes what its
        // intensity allows.
        i32 hostiles = 0;
        if (node.kind == NodeKind::Obstacle) {
            push(ctx, AnchorKind::EnemySpawn, scatter(standable),
                 yawBetween(floor, floor - inward),
                 pickSlot(ctx, SpawnRole::Guardian, node.intensity));
            hostiles = node.intensity > 0.5f ? 1 : 0;
        } else {
            hostiles = std::min(
                3, static_cast<i32>(node.intensity *
                                        ctx.params.populate.enemiesPerStation +
                                    static_cast<f32>(rng.unit())));
        }
        for (i32 i = 0; i < hostiles; ++i) {
            push(ctx, AnchorKind::EnemySpawn, scatter(standable),
                 static_cast<f32>(rng.range(0, 359)),
                 pickSlot(ctx, SpawnRole::Enemy, node.intensity));
        }
    }
}

// The goal: the prize chest facing the way in, its guardian, and the flavor
// character beside the first resource.
void populateGoal(Context& ctx) {
    const SpaceGraph& space = ctx.result.space;
    const NavGrid& grid = ctx.result.navGrid;
    const Vec3 goalFloor = space.stations[space.goal].floor;
    const Vec3 entranceFloor = space.stations[space.entrance].floor;
    push(ctx, AnchorKind::Chest, goalFloor,
         yawBetween(goalFloor, entranceFloor),
         pickSlot(ctx, SpawnRole::Chest, 1.0f));
    // The guardian stands a step in front of the prize, facing the way in.
    const Vec3 guardPost = goalFloor + Vec3 { 2.0f, 0.0f, 2.0f };
    push(ctx, AnchorKind::EnemySpawn,
         standable(grid, guardPost) ? guardPost : goalFloor,
         yawBetween(goalFloor, entranceFloor),
         pickSlot(ctx, SpawnRole::Guardian, 1.0f));
    if (const auto* first = ctx.result.firstOf(AnchorKind::Resource)) {
        const Vec3 at = first->position; // copied: the push reallocates
        const Vec3 beside = at + Vec3 { 1.5f, 0.0f, -1.5f };
        push(ctx, AnchorKind::NpcSpawn, standable(grid, beside) ? beside : at,
             0.0f, pickSlot(ctx, SpawnRole::Npc, 0.0f));
    }
}

// Still water on the floor of the flooded voids: one box each, its top the
// surface.
void populateWater(Context& ctx) {
    for (const Space& space : ctx.result.space.spaces) {
        if (!space.flooded()) {
            continue;
        }
        Anchor water;
        water.kind = AnchorKind::Water;
        const f32 depth = space.waterY - space.floorY;
        // A meter past the air box each way: the walls are noised.
        water.halfExtents = { (space.boxMax.x - space.boxMin.x) * 0.5f + 2.5f,
                              depth * 0.5f + 0.5f,
                              (space.boxMax.z - space.boxMin.z) * 0.5f + 2.5f };
        water.position = { (space.boxMin.x + space.boxMax.x) * 0.5f,
                           space.waterY - water.halfExtents.y,
                           (space.boxMin.z + space.boxMax.z) * 0.5f };
        ctx.result.anchors.push_back(water);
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
                     core::Rng& rng, const DensityField& field) {
    Context ctx { result, params, rng, field,
                  vector<i32>(params.populate.setpieces.size(), 0) };
    const vector<std::pair<u32, Vec3>> leverOverrides = populateLinks(ctx);
    populateStations(ctx, leverOverrides);
    populateGoal(ctx);
    populateWater(ctx);
}

void placeTorches(DungeonBakeResult& result, const DungeonParams& params,
                  const DensityField& field) {
    if (params.torchSpacing <= 0.0f) {
        return; // a place nobody lit
    }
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
