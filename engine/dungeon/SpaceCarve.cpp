#include "engine/dungeon/SpaceCarve.hpp"

#include <algorithm>

#include "engine/core/Hash.hpp"

namespace dungeon {

namespace {

// A void may swell this far past its box and no further: the tunnel
// channels run one half-slot away.
constexpr f32 kVoidExpand = 1.0f;
// How far a void's air box is grown past its own cells, so the stations'
// pockets on its rim open into it.
constexpr f32 kVoidGrow = 1.5f;

// Station pockets and tunnels ride LOW on their floor plane: the shape must
// keep dipping under the plane by more than the wall noise, or the noise
// lifts its bottom above the plane and the flat floor breaks into bumps
// taller than the nav step. The flat disc left is r * sqrt(1 - lift^2).
constexpr f32 kLift = 0.45f;
// A shore: how far past the void's edge it leaves the station, how far it
// runs level, and its slope into the water.
constexpr f32 kShoreOut = 3.5f;
constexpr f32 kShoreLevel = 4.5f;
constexpr f32 kShoreSlope = 0.4f;
// Half the width a tunnel keeps clear of wall noise.
constexpr f32 kTunnelClear = 1.25f;

f32 distanceToSegmentXZ(const Vec3& p, const Vec3& a, const Vec3& b) {
    const Vec3 ab { b.x - a.x, 0.0f, b.z - a.z };
    const Vec3 ap { p.x - a.x, 0.0f, p.z - a.z };
    const f32 len2 = glm::dot(ab, ab);
    const f32 t =
        len2 > 1e-6f ? glm::clamp(glm::dot(ap, ab) / len2, 0.0f, 1.0f) : 0.0f;
    return glm::length(ap - ab * t);
}

void carveStation(const SpaceGraph& graph, u32 index,
                  const CarveParams& params, CarvePlan& plan) {
    const Station& station = graph.stations[index];
    const f32 halfHeight = params.roomHeight * 0.5f;
    if (params.built) {
        // A square room: its floor on the plane, its walls plumb.
        plan.shapes.push_back(carveBox(
            { station.floor.x, station.floor.y + halfHeight - 0.5f,
              station.floor.z },
            { station.radius, halfHeight + 0.5f, station.radius }, 0.0f,
            station.floor.y, 0.0f));
        return;
    }
    Shape pocket = carveEllipsoid(
        { station.floor.x, station.floor.y + halfHeight * kLift,
          station.floor.z },
        { station.radius, halfHeight, station.radius }, station.floor.y,
        params.noiseAmplitude);
    plan.shapes.push_back(pocket);
    if (params.concretions <= 0.0f) {
        return;
    }
    // Concretions: stalagmites off every way in and out of the station,
    // stalactites wherever — nobody walks the roof.
    vector<Vec3> ways;
    for (const Link& link : graph.links) {
        if (link.a == index) {
            ways.push_back(link.points[1]);
        }
        if (link.b == index) {
            ways.push_back(link.points[link.points.size() - 2]);
        }
    }
    const f32 roof = station.floor.y + halfHeight * (1.0f + kLift);
    const i32 tries = static_cast<i32>(params.concretions * 6.0f + 0.5f);
    for (i32 i = 0; i < tries; ++i) {
        const u32 h = core::hashU32(params.seed ^ (index * 0x9E3779B9u) ^
                                    (static_cast<u32>(i) * 0xC2B2AE35u));
        const Vec3 at {
            station.floor.x +
                (core::roll01(h, 1) * 2.0f - 1.0f) * station.radius * 0.8f,
            station.floor.y,
            station.floor.z +
                (core::roll01(h, 2) * 2.0f - 1.0f) * station.radius * 0.8f,
        };
        // No thinner than the mesh can draw: under a voxel across, a
        // concretion comes out as slivers.
        const f32 girth = 0.9f + core::roll01(h, 3) * 0.6f;
        const f32 length = 1.6f + core::roll01(h, 4) * 2.6f;
        if (i % 2 == 0) {
            plan.shapes.push_back(solidEllipsoid(
                { at.x, roof, at.z }, { girth, length, girth }, 0.15f));
            continue;
        }
        bool clear = glm::length(at - station.floor) > 2.5f;
        for (const Vec3& way : ways) {
            clear = clear && distanceToSegmentXZ(at, station.floor, way) >
                                 girth + 2.2f;
        }
        if (station.space >= 0) {
            clear = clear &&
                    distanceToSegmentXZ(
                        at, station.floor,
                        station.floor + station.mouth * station.radius * 2.0f) >
                        girth + 2.6f;
        }
        if (clear) {
            plan.shapes.push_back(solidEllipsoid(
                { at.x, station.floor.y - 0.2f, at.z },
                { girth, length, girth }, 0.15f));
        }
    }
}

void appendDeck(const vector<Vec3>& points, f32 radius, CarvePlan& plan);

void carveSpace(const SpaceGraph& graph, u32 index, const CarveParams& params,
                CarvePlan& plan) {
    const Space& space = graph.spaces[index];
    const Vec3 lo = space.boxMin - Vec3 { kVoidGrow, 3.0f, kVoidGrow };
    const Vec3 hi = space.boxMax + Vec3 { kVoidGrow, 0.0f, kVoidGrow };
    const Vec3 centre = (lo + hi) * 0.5f;
    const Vec3 half = (hi - lo) * 0.5f;
    Shape air = carveBox(centre, half,
                         params.built ? 0.0f : std::min(half.x, half.z) * 0.7f,
                         space.floorY, params.built ? 0.0f : params.voidNoise);
    air.expand = kVoidExpand;
    air.intrude = params.voidNoise;
    plan.shapes.push_back(air);

    // Each station's mouth: a flat throat from its pocket into the void.
    const f32 reach = graph.params.cellSpacing * 0.5f + 2.0f;
    for (const u32 s : space.stations) {
        const Station& station = graph.stations[s];
        if (params.built) {
            // A doorway the width of a corridor, room to hall.
            const Vec3 end = station.floor + station.mouth * reach;
            const Vec3 mid = (station.floor + end) * 0.5f;
            const f32 w = params.corridorWidth * 0.5f;
            const f32 h = params.corridorHeight * 0.5f;
            plan.shapes.push_back(carveBox(
                { mid.x, station.floor.y + h - 0.5f, mid.z },
                { std::abs(end.x - station.floor.x) * 0.5f + w, h + 0.5f,
                  std::abs(end.z - station.floor.z) * 0.5f + w },
                0.0f, station.floor.y, 0.0f));
            continue;
        }
        const Vec3 lift { 0.0f, 2.8f * kLift, 0.0f };
        Shape throat = carveCapsule(station.floor + lift,
                                    station.floor + station.mouth * reach + lift,
                                    2.8f, station.floor.y, station.floor.y,
                                    params.noiseAmplitude * 0.5f);
        plan.shapes.push_back(throat);
    }

    // A flooded void: a shore from the water up to each of its lowest
    // stations — whoever falls in swims to one and walks out. Out of the
    // station past the wall's relief, level a few meters along the void
    // (the bridge leaving the same landing must have parted from it), then
    // down into the water.
    if (space.flooded()) {
        for (const u32 s : space.stations) {
            const Station& station = graph.stations[s];
            if (station.floor.y > space.waterY + 1.0f) {
                continue;
            }
            // Along the void, on the side its bridges do not take: a
            // bridge running over the shore would wall it in.
            Vec3 along { station.mouth.z, 0.0f, -station.mouth.x };
            f32 crowding = 0.0f;
            for (const Link& link : graph.links) {
                if (link.via != LinkKind::Bridge ||
                    (link.a != s && link.b != s)) {
                    continue;
                }
                const Vec3& other =
                    graph.stations[link.a == s ? link.b : link.a].floor;
                crowding += glm::dot(along, other - station.floor);
            }
            if (crowding > 0.0f) {
                along = -along;
            }
            const Vec3 out =
                station.floor +
                station.mouth * (graph.params.cellSpacing * 0.5f + kShoreOut);
            const Vec3 level = out + along * kShoreLevel;
            const f32 drop = station.floor.y - space.floorY;
            Vec3 foot = level + along * (drop / kShoreSlope);
            foot.y = space.floorY;
            appendDeck({ station.floor, out, level, foot }, 2.2f, plan);
        }
    }

    // Stalactites under the void's roof: big ones, the void can take it.
    const i32 hanging = static_cast<i32>(params.concretions * 10.0f + 0.5f);
    for (i32 i = 0; i < hanging; ++i) {
        const u32 h = core::hashU32(params.seed ^ (index * 0x7FEB352Du) ^
                                    (static_cast<u32>(i) * 0x846CA68Bu));
        const f32 girth = 1.0f + core::roll01(h, 3) * 1.1f;
        const f32 length = 2.0f + core::roll01(h, 4) * 4.0f;
        plan.shapes.push_back(solidEllipsoid(
            { centre.x + (core::roll01(h, 1) * 2.0f - 1.0f) * half.x * 0.8f,
              space.boxMax.y + 0.5f,
              centre.z + (core::roll01(h, 2) * 2.0f - 1.0f) * half.z * 0.8f },
            { girth, length, girth }, 0.25f));
    }

    if (space.family != SpaceFamily::Chamber) {
        return;
    }
    // Benches stepping up a wall no station opens through: the widest at
    // the bottom, each higher one set back.
    if (params.chamberBenches > 0) {
        static constexpr f32 kSides[4][2] = {
            { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
        for (const auto& side : kSides) {
            const Vec3 out { side[0], 0.0f, side[1] };
            bool taken = false;
            for (const u32 s : space.stations) {
                // A station on this side has its mouth pointing back in.
                taken = taken ||
                        glm::dot(graph.stations[s].mouth, out) < -0.7f;
            }
            if (taken) {
                continue;
            }
            const f32 reachOut = std::abs(side[0]) > 0.5f ? half.x : half.z;
            const f32 width = (std::abs(side[0]) > 0.5f ? half.z : half.x) * 0.6f;
            for (i32 b = 0; b < params.chamberBenches; ++b) {
                const f32 depth = 3.0f + 3.0f * static_cast<f32>(
                                             params.chamberBenches - b);
                const f32 top = 2.0f * static_cast<f32>(b + 1);
                const Vec3 at = centre + out * (reachOut - depth * 0.5f);
                const Vec3 halfBox =
                    std::abs(side[0]) > 0.5f
                        ? Vec3 { depth * 0.5f + 2.0f, top * 0.5f + 1.0f, width }
                        : Vec3 { width, top * 0.5f + 1.0f, depth * 0.5f + 2.0f };
                plan.shapes.push_back(solidBox(
                    { at.x, space.floorY + top * 0.5f - 1.0f, at.z }, halfBox,
                    0.6f, 0.35f));
            }
            break; // one wall
        }
    }
    // Rock columns from floor to roof: a cavern that wide needs something
    // to stand in it. Kept clear of every line a member walks to another.
    const f32 inset = 10.0f;
    if (half.x <= inset || half.z <= inset) {
        return;
    }
    if (params.built) {
        // Columns in ranks, square, floor to roof; none in a line a
        // member walks to the middle of the hall.
        const f32 pitch = 7.0f;
        for (f32 x = centre.x - half.x + pitch; x < centre.x + half.x - 3.0f;
             x += pitch) {
            for (f32 z = centre.z - half.z + pitch;
                 z < centre.z + half.z - 3.0f; z += pitch) {
                const Vec3 at { x, space.floorY, z };
                bool clear = true;
                for (const u32 member : space.stations) {
                    clear = clear &&
                            distanceToSegmentXZ(at,
                                                graph.stations[member].floor,
                                                centre) > 2.4f;
                }
                if (clear) {
                    const f32 tall = (space.boxMax.y - space.floorY) * 0.5f;
                    plan.shapes.push_back(solidBox(
                        { x, space.floorY + tall, z },
                        { 0.6f, tall + 2.0f, 0.6f }, 0.0f, 0.0f));
                }
            }
        }
        return;
    }
    vector<Vec3> placed;
    for (i32 i = 0; i < params.chamberPillars; ++i) {
        const u32 h = core::hashU32(params.seed ^ (index * 0x9E3779B9u) ^
                                    (static_cast<u32>(i) * 0x85EBCA6Bu));
        const Vec3 at {
            centre.x + (core::roll01(h, 1) * 2.0f - 1.0f) * (half.x - inset),
            space.floorY,
            centre.z + (core::roll01(h, 2) * 2.0f - 1.0f) * (half.z - inset),
        };
        const f32 radius = 1.8f + core::roll01(h, 3) * 1.6f;
        bool clear = true;
        for (size_t a = 0; a < space.stations.size() && clear; ++a) {
            const Vec3& from = graph.stations[space.stations[a]].floor;
            clear = distanceToSegmentXZ(at, from, centre) > radius + 5.0f;
            for (size_t b = a + 1; b < space.stations.size() && clear; ++b) {
                clear = distanceToSegmentXZ(
                            at, from, graph.stations[space.stations[b]].floor) >
                        radius + 5.0f;
            }
        }
        for (const Vec3& other : placed) {
            clear = clear && glm::length(at - other) > 9.0f;
        }
        if (!clear) {
            continue;
        }
        placed.push_back(at);
        plan.shapes.push_back(
            solidCapsule({ at.x, space.floorY - 2.0f, at.z },
                         { at.x, space.boxMax.y + 2.0f, at.z }, radius, 0.9f));
    }
}

void carveTunnel(const Link& link, const CarveParams& params, u32& hopIndex,
                 CarvePlan& plan) {
    const f32 radius = params.tunnelRadius * edgeTraits(link.kind).radiusScale;
    const f32 lift = params.tunnelRadius * kLift;
    const Vec3 liftV { 0.0f, lift, 0.0f };
    for (size_t i = 1; i < link.points.size(); ++i) {
        const Vec3& a = link.points[i - 1];
        const Vec3& b = link.points[i];
        const bool sameFloor = link.cells[i - 1].floor == link.cells[i].floor;
        const Vec3 flat { b.x - a.x, 0.0f, b.z - a.z };
        const bool hasRun = glm::length(flat) > 0.001f;
        // Bend each FLAT hop at a laterally offset midpoint. Ramps stay
        // straight: their two hinged floor planes would crease at the bend
        // into a step. Shafts stay straight too.
        Vec3 mid = (a + b) * 0.5f;
        if (sameFloor && hasRun && !params.built) {
            const Vec3 side = glm::normalize(
                glm::cross(glm::normalize(flat), Vec3 { 0.0f, 1.0f, 0.0f }));
            const f32 t01 = core::roll01(params.seed, hopIndex);
            mid += side * params.corridorWobble * (2.0f * t01 - 1.0f);
        }
        ++hopIndex;
        if (params.built && sameFloor && hasRun) {
            // A square corridor between two cell centres.
            const f32 w =
                params.corridorWidth * 0.5f * edgeTraits(link.kind).radiusScale;
            const f32 h = params.corridorHeight * 0.5f;
            const Vec3 centre = (a + b) * 0.5f;
            const f32 floorY = std::min(a.y, b.y);
            plan.shapes.push_back(carveBox(
                { centre.x, floorY + h - 0.5f, centre.z },
                { std::abs(b.x - a.x) * 0.5f + w, h + 0.5f,
                  std::abs(b.z - a.z) * 0.5f + w },
                0.0f, floorY, 0.0f));
            continue;
        }
        const f32 midFloor = (a.y + b.y) * 0.5f;
        Shape first = carveCapsule(a + liftV, mid + liftV, radius, a.y,
                                   midFloor, params.noiseAmplitude);
        Shape second = carveCapsule(mid + liftV, b + liftV, radius, midFloor,
                                    b.y, params.noiseAmplitude);
        first.cutsBelow = second.cutsBelow = !sameFloor && hasRun;
        // The noise may not close a tunnel: whatever its radius, a walker's
        // width and height stay clear.
        first.intrude = second.intrude =
            std::clamp(radius - kTunnelClear, 0.0f, params.noiseAmplitude);
        plan.shapes.push_back(first);
        plan.shapes.push_back(second);
    }
}

// A walkable deck along a line of floor points: one beam per segment, its
// top following the points' heights. A level segment stops square where a
// sloped one takes over — its rounded end would overhang the slope in a
// step.
void appendDeck(const vector<Vec3>& points, f32 radius, CarvePlan& plan) {
    const Vec3 sink { 0.0f, -0.5f, 0.0f }; // the axis rides under the deck
    const auto level = [&](size_t i) {
        return points[i - 1].y == points[i].y;
    };
    const auto heading = [&](size_t i) {
        const Vec3 run { points[i].x - points[i - 1].x, 0.0f,
                         points[i].z - points[i - 1].z };
        const f32 length = glm::length(run);
        return length > 0.001f ? run / length : Vec3 { 0.0f };
    };
    for (size_t i = 1; i < points.size(); ++i) {
        Shape beam = solidBeam(points[i - 1] + sink, points[i] + sink, radius,
                               points[i - 1].y, points[i].y, 0.35f);
        if (level(i)) {
            if (i + 1 < points.size() && !level(i + 1)) {
                beam.clipped = true;
                beam.clipPoint = points[i];
                beam.clipNormal = heading(i + 1);
            } else if (i >= 2 && !level(i - 1)) {
                beam.clipped = true;
                beam.clipPoint = points[i - 1];
                beam.clipNormal = -heading(i - 1);
            }
        }
        plan.shapes.push_back(beam);
    }
}

void buildBridge(const Link& link, const CarveParams& params,
                 CarvePlan& plan) {
    // A dangerous crossing is a narrow one.
    appendDeck(link.points,
               params.bridgeRadius *
                   (link.kind == EdgeKind::Dangerous ? 0.6f : 1.0f),
               plan);
}

} // namespace

CarvePlan buildCarvePlan(const SpaceGraph& graph, const CarveParams& params) {
    CarvePlan plan;
    plan.seed = params.seed;
    plan.noiseWavelength = params.noiseWavelength;
    for (u32 s = 0; s < graph.stations.size(); ++s) {
        carveStation(graph, s, params, plan);
    }
    for (u32 s = 0; s < graph.spaces.size(); ++s) {
        carveSpace(graph, s, params, plan);
    }
    u32 hopIndex = 0;
    for (const Link& link : graph.links) {
        if (link.via == LinkKind::Tunnel) {
            carveTunnel(link, params, hopIndex, plan);
        } else if (link.via == LinkKind::Bridge) {
            buildBridge(link, params, plan);
        }
    }
    return plan;
}

} // namespace dungeon
