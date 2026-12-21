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

void carveStation(const Station& station, const CarveParams& params,
                  CarvePlan& plan) {
    const f32 halfHeight = params.roomHeight * 0.5f;
    Shape pocket = carveEllipsoid(
        { station.floor.x, station.floor.y + halfHeight * kLift,
          station.floor.z },
        { station.radius, halfHeight, station.radius }, station.floor.y,
        params.noiseAmplitude);
    plan.shapes.push_back(pocket);
}

void carveSpace(const SpaceGraph& graph, u32 index, const CarveParams& params,
                CarvePlan& plan) {
    const Space& space = graph.spaces[index];
    const Vec3 lo = space.boxMin - Vec3 { kVoidGrow, 3.0f, kVoidGrow };
    const Vec3 hi = space.boxMax + Vec3 { kVoidGrow, 0.0f, kVoidGrow };
    const Vec3 centre = (lo + hi) * 0.5f;
    const Vec3 half = (hi - lo) * 0.5f;
    Shape air = carveBox(centre, half, std::min(half.x, half.z) * 0.7f,
                         space.floorY, params.voidNoise);
    air.expand = kVoidExpand;
    air.intrude = params.voidNoise;
    plan.shapes.push_back(air);

    // Each station's mouth: a flat throat from its pocket into the void.
    const f32 reach = graph.params.cellSpacing * 0.5f + 2.0f;
    for (const u32 s : space.stations) {
        const Station& station = graph.stations[s];
        const Vec3 lift { 0.0f, 2.8f * kLift, 0.0f };
        Shape throat = carveCapsule(station.floor + lift,
                                    station.floor + station.mouth * reach + lift,
                                    2.8f, station.floor.y, station.floor.y,
                                    params.noiseAmplitude * 0.5f);
        plan.shapes.push_back(throat);
    }

    // A flooded void: a shore from the water up to each of its lowest
    // stations, along the wall toward the middle of the void — whoever
    // falls in swims to one and walks out.
    if (space.flooded()) {
        for (const u32 s : space.stations) {
            const Station& station = graph.stations[s];
            if (station.floor.y > space.waterY + 1.0f) {
                continue;
            }
            const Vec3 toMiddle { centre.x - station.floor.x, 0.0f,
                                  centre.z - station.floor.z };
            Vec3 along = toMiddle - station.mouth * glm::dot(toMiddle, station.mouth);
            const f32 span = glm::length(along);
            along = span > 0.5f ? along / span
                                : Vec3 { station.mouth.z, 0.0f,
                                         -station.mouth.x };
            const Vec3 top = station.floor + station.mouth * (reach - 2.5f);
            const f32 drop = station.floor.y - space.floorY;
            const Vec3 foot = top + along * (drop / 0.4f);
            const Vec3 sink { 0.0f, -0.5f, 0.0f };
            plan.shapes.push_back(solidBeam(top + sink,
                                            { foot.x, space.floorY - 0.5f,
                                              foot.z },
                                            2.2f, station.floor.y,
                                            space.floorY, 0.3f));
        }
    }

    if (space.family != SpaceFamily::Chamber) {
        return;
    }
    // Rock columns from floor to roof: a cavern that wide needs something
    // to stand in it. Kept clear of every line a member walks to another.
    const f32 inset = 10.0f;
    if (half.x <= inset || half.z <= inset) {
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
        if (sameFloor && hasRun) {
            const Vec3 side = glm::normalize(
                glm::cross(glm::normalize(flat), Vec3 { 0.0f, 1.0f, 0.0f }));
            const f32 t01 = core::roll01(params.seed, hopIndex);
            mid += side * params.corridorWobble * (2.0f * t01 - 1.0f);
        }
        ++hopIndex;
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

void buildBridge(const Link& link, const CarveParams& params,
                 CarvePlan& plan) {
    // A dangerous crossing is a narrow one.
    const f32 radius = params.bridgeRadius *
                       (link.kind == EdgeKind::Dangerous ? 0.6f : 1.0f);
    const Vec3 sink { 0.0f, -0.5f, 0.0f }; // the axis rides under the deck
    // points: station, void edge, end of the level run, start of the
    // level run, void edge, station — only the middle segment slopes. The
    // level parts stop square where the slope begins, or their rounded
    // ends would overhang it in a step.
    const size_t slope = link.points.size() / 2;
    const Vec3 run { link.points[slope].x - link.points[slope - 1].x, 0.0f,
                     link.points[slope].z - link.points[slope - 1].z };
    const f32 runLength = glm::length(run);
    const Vec3 along = runLength > 0.001f ? run / runLength : Vec3 { 0.0f };
    for (size_t i = 1; i < link.points.size(); ++i) {
        Shape beam =
            solidBeam(link.points[i - 1] + sink, link.points[i] + sink,
                      radius, link.points[i - 1].y, link.points[i].y, 0.35f);
        if (i != slope && runLength > 0.001f &&
            (i == slope - 1 || i == slope + 1)) {
            beam.clipped = true;
            beam.clipPoint =
                i < slope ? link.points[slope - 1] : link.points[slope];
            beam.clipNormal = i < slope ? along : -along;
        }
        plan.shapes.push_back(beam);
    }
}

} // namespace

CarvePlan buildCarvePlan(const SpaceGraph& graph, const CarveParams& params) {
    CarvePlan plan;
    plan.seed = params.seed;
    plan.noiseWavelength = params.noiseWavelength;
    for (const Station& station : graph.stations) {
        carveStation(station, params, plan);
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
