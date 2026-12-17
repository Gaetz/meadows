#include "engine/rock/Rock.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"
#include "engine/rock/Solid.hpp"

namespace rock {

namespace {

using core::hashU32;
using core::HashRng;
using namespace solid;

// Everything below is built in BED SPACE: x along the strike, y along the
// bedding normal, z down the dip. A bed is then an upright prism and a
// joint a near-vertical plane; one rotation about x (the dip) takes the
// finished solids to the rock's local frame.

constexpr i32 kMaxBeds = 8;
constexpr i32 kMaxCorners = 3;
constexpr i32 kMaxHullFacets = 16;
constexpr f32 kQuarterTurn = core::kTau * 0.25f;

f32 radians(f32 degrees) { return degrees * (core::kTau / 360.0f); }


// --- The plan: every draw of a rock, made once, whatever the detail ---

struct ObliquePlan {
    i32 corner { 0 }; // between joint `corner` and the next
    f32 turn { 0.0f };
    f32 share { 0.0f }; // of the way from the corner to the centre
    f32 lean { 0.0f };
};

struct SplitPlan {
    bool split { false };
    i32 axis { 0 };       // 0 = across the strike, 1 = across the dip
    f32 offset { 0.0f };  // from the bed's centre, share of its extent
    f32 turn { 0.0f };
    f32 drop { 0.0f };    // the lowered half, share of the thickness
    i32 lowSide { 0 };
};

struct WearRoll {
    f32 pick;
    f32 depth;
};

struct BedPlan {
    f32 bottom { 0.0f }; // levels along the bedding normal, the stack's
    f32 top { 0.0f };    // top at 0
    f32 centreA { 0.0f };
    f32 centreC { 0.0f };
    f32 halfA { 0.0f };
    f32 halfC { 0.0f };
    f32 twist { 0.0f };
    f32 jitter[4] {};
    f32 lean[4] {};
    i32 obliqueCount { 0 };
    ObliquePlan obliques[kMaxCorners];
    SplitPlan split;
    vector<WearRoll> wear[2]; // one set per half of a split bed
    f32 tint[2] { 1.0f, 1.0f };
};

struct RockPlan {
    vector<BedPlan> beds; // from the bottom up
    vector<Plane> hull;   // in bed space
    f32 cosDip { 1.0f };
    f32 sinDip { 0.0f };
    f32 lift { 0.0f }; // added to every level: the crest at `height`
};

RockPlan planRock(const RockParams& params) {
    RockPlan plan;
    HashRng rng { hashU32(params.seed ^ 0x6b43a9b5u) };
    const f32 dip = radians(glm::clamp(params.dipDeg, 0.0f, 60.0f));
    plan.cosDip = dmath::cos(dip);
    plan.sinDip = dmath::sin(dip);
    const i32 count = glm::clamp(params.beds, 1, kMaxBeds);
    const f32 height = glm::max(params.height, 0.02f);
    const f32 stack = height / plan.cosDip;

    f32 weights[kMaxBeds];
    f32 weightSum = 0.0f;
    for (i32 k = 0; k < count; ++k) {
        weights[k] = 1.0f + 0.5f * glm::clamp(params.bedVariation, 0.0f, 1.0f) *
                                rng.spread();
        weightSum += weights[k];
    }

    f32 halfA = glm::max(params.radius, 0.02f);
    // The plan extent across the strike, laid back along the dip.
    f32 halfC = halfA / glm::max(params.elongation, 0.2f) / plan.cosDip;
    f32 centreA = 0.0f;
    f32 centreC = 0.0f;
    f32 level = -stack;
    const i32 obliques = glm::clamp(params.corners, 0, kMaxCorners);
    const i32 wearCuts = glm::clamp(params.wearCuts, 0, 24);
    const f32 jitter = radians(params.jointJitterDeg);
    const f32 lean = dmath::tan(radians(glm::clamp(params.jointLeanDeg,
                                                   0.0f, 30.0f)));
    plan.beds.resize(static_cast<size_t>(count));
    for (i32 k = 0; k < count; ++k) {
        BedPlan& bed = plan.beds[static_cast<size_t>(k)];
        const f32 thickness = stack * weights[k] / weightSum;
        bed.bottom = level;
        bed.top = level + thickness;
        level = bed.top;
        if (k > 0) {
            const f32 lostA = params.setback * (0.4f + 0.6f * rng.next());
            const f32 lostC = params.setback * (0.4f + 0.6f * rng.next());
            const f32 nextA = halfA * (1.0f - glm::clamp(lostA, 0.0f, 0.8f));
            const f32 nextC = halfC * (1.0f - glm::clamp(lostC, 0.0f, 0.8f));
            centreA += (halfA - nextA) * rng.spread() * 0.8f;
            // The scarp is the up-dip end (-z): the lost ground goes to
            // the back, so the scarp's faces stay near flush.
            const f32 bias = glm::clamp(params.scarpBias, 0.0f, 1.0f) *
                             (0.5f + 0.5f * rng.next());
            centreC -= (halfC - nextC) * bias;
            const f32 jutRoll = rng.next();
            const f32 jutShare = rng.next();
            if (jutRoll < 0.35f && params.overhang > 0.0f) {
                centreC -= params.overhang * thickness * jutShare;
            }
            halfA = nextA;
            halfC = nextC;
        }
        bed.centreA = centreA;
        bed.centreC = centreC;
        bed.halfA = halfA;
        bed.halfC = halfC;
        bed.twist = jitter * 0.6f * rng.spread();
        for (i32 j = 0; j < 4; ++j) {
            bed.jitter[j] = jitter * rng.spread();
            bed.lean[j] = lean * rng.spread();
        }
        bed.obliqueCount = obliques;
        for (i32 o = 0; o < obliques; ++o) {
            ObliquePlan& cut = bed.obliques[o];
            cut.corner = glm::min(static_cast<i32>(rng.next() * 4.0f), 3);
            cut.turn = radians(15.0f) * rng.spread();
            cut.share = 0.15f + 0.25f * rng.next();
            cut.lean = lean * rng.spread();
        }
        bed.split.split = rng.next() < params.splitChance;
        bed.split.axis = rng.next() < 0.5f ? 0 : 1;
        bed.split.offset = 0.35f * rng.spread();
        bed.split.turn = radians(12.0f) * rng.spread();
        bed.split.drop = 0.08f + 0.22f * rng.next();
        bed.split.lowSide = rng.next() < 0.5f ? 0 : 1;
        for (i32 half = 0; half < 2; ++half) {
            bed.wear[half].resize(static_cast<size_t>(wearCuts));
            for (WearRoll& roll : bed.wear[half]) {
                roll.pick = rng.next();
                roll.depth = rng.next();
            }
            bed.tint[half] = 0.9f + 0.1f * rng.next();
        }
    }
    // The crest: the highest point of any bed's top, at its up-dip edge.
    f32 crest = -1.0e9f;
    for (const BedPlan& bed : plan.beds) {
        crest = glm::max(crest, bed.top * plan.cosDip -
                                    (bed.centreC - bed.halfC) * plan.sinDip);
    }
    plan.lift = (height - crest) / plan.cosDip;

    // The hull: facets spread round the compass, each leaning in toward
    // the top and tangent to a dome over the rock (an ellipsoid's
    // support distance), drawn in the rock's frame — the weather knows
    // the vertical, not the bedding — then taken to bed space.
    const i32 facets = glm::clamp(params.hullFacets, 0, kMaxHullFacets);
    const f32 domeA = 1.05f * glm::max(params.radius, 0.02f);
    const f32 domeC = domeA / glm::max(params.elongation, 0.2f);
    const f32 domeH = 1.1f * height;
    plan.hull.reserve(static_cast<size_t>(facets));
    for (i32 i = 0; i < facets; ++i) {
        const f32 azimuth = (static_cast<f32>(i) + 0.5f + 0.7f * rng.spread()) /
                            static_cast<f32>(facets) * core::kTau;
        const f32 elevation = radians(12.0f + 55.0f * rng.next());
        const f32 flat = dmath::cos(elevation);
        const Vec3 n { flat * dmath::cos(azimuth), dmath::sin(elevation),
                       flat * dmath::sin(azimuth) };
        const f32 reach =
            std::sqrt(n.x * n.x * domeA * domeA + n.y * n.y * domeH * domeH +
                      n.z * n.z * domeC * domeC) *
            glm::max(params.hullTightness, 0.2f) * (0.82f + 0.18f * rng.next());
        plan.hull.push_back(
            { { n.x, n.y * plan.cosDip + n.z * plan.sinDip,
                -n.y * plan.sinDip + n.z * plan.cosDip },
              reach });
    }
    return plan;
}

// --- From the plan to solids ----------------------------------------

struct Detail {
    bool obliques;
    bool splits;
    i32 wearDivisor; // 0 = no weathering
    // The far level: the whole stack as ONE block under a hull of at
    // most `hullCap` facets — the silhouette without the ledges.
    bool merged;
    i32 hullCap;
};

Detail detailOf(u32 level) {
    switch (glm::min(level, 2u)) {
    case 0:
        return { false, false, 0, true, 6 };
    case 1:
        return { true, false, 3, false, kMaxHullFacets };
    default:
        return { true, true, 1, false, kMaxHullFacets };
    }
}

// A unit vector at `angle` in the bed plane, tipped by `lean` along the
// bedding normal.
Vec3 jointNormal(f32 angle, f32 lean) {
    return glm::normalize(Vec3 { dmath::cos(angle), lean, dmath::sin(angle) });
}

// The height above the ground of a bed-space point.
f32 heightOf(const RockPlan& plan, const Vec3& p) {
    return p.y * plan.cosDip - p.z * plan.sinDip;
}

// How a block may weather. A bed that carries another only loses the
// edges between its sides (cuts square to the bedding), so its top stays
// whole under its load; the crowning bed is struck from above as well.
// Neither is ever cut from below.
enum class Wear : u8 { Carrying, Crown };

// Strikes corners off a solid: each cut takes the corner one roll picks,
// across the line from the solid's middle to it. Only what stands above
// the ground weathers. The planes cut go to `cuts`.
void wearSolid(Solid& solid, const RockPlan& plan, const vector<WearRoll>& rolls,
               i32 count, f32 reach, Wear wear, vector<Plane>& cuts) {
    for (i32 i = 0; i < count; ++i) {
        vector<Vec3> all;
        for (const Face& face : solid.faces) {
            for (const Vec3& p : face.ring) {
                const bool known =
                    std::any_of(all.begin(), all.end(),
                                [&](const Vec3& q) { return samePoint(p, q); });
                if (!known) {
                    all.push_back(p);
                }
            }
        }
        if (all.size() < 4) {
            return;
        }
        Vec3 centre { 0.0f };
        for (const Vec3& p : all) {
            centre += p;
        }
        centre /= static_cast<f32>(all.size());
        vector<Vec3> above;
        for (const Vec3& p : all) {
            if (heightOf(plan, p) > 0.0f) {
                above.push_back(p);
            }
        }
        if (above.empty()) {
            return;
        }
        // det-ok: lexicographic over x, y, z — a total order
        std::sort(above.begin(), above.end(), [](const Vec3& a, const Vec3& b) {
            if (a.x != b.x) {
                return a.x < b.x;
            }
            if (a.y != b.y) {
                return a.y < b.y;
            }
            return a.z < b.z;
        });
        const WearRoll& roll = rolls[static_cast<size_t>(i)];
        const size_t picked =
            glm::min(static_cast<size_t>(roll.pick *
                                         static_cast<f32>(above.size())),
                     above.size() - 1);
        const Vec3 corner = above[picked];
        const Vec3 out = corner - centre;
        const f32 length = glm::length(out);
        if (length < kWeld) {
            continue;
        }
        Vec3 n = out / length;
        switch (wear) {
        case Wear::Carrying:
            n.y = 0.0f;
            break;
        case Wear::Crown:
            n.y = glm::max(n.y, 0.3f);
            break;
        }
        const f32 flat = glm::length(n);
        if (flat < 0.05f) {
            continue;
        }
        n /= flat;
        const f32 depth = reach * (0.35f + 0.65f * roll.depth);
        const Plane cut { n, glm::dot(n, corner) - depth };
        clip(solid, cut, FaceKind::Cut, true);
        cuts.push_back(cut);
    }
}

vector<Solid> buildSolids(const RockParams& params, const RockPlan& plan,
                          const Detail& detail) {
    vector<Solid> solids;
    const f32 reachOut = 8.0f * (params.radius + params.height) + 4.0f;
    const f32 rootDepth = glm::max(params.rootDepth, 0.0f);
    const Plane root { { 0.0f, -plan.cosDip, plan.sinDip }, rootDepth };
    // The hull's facets this level keeps, spread evenly over the plan's.
    const i32 planned = static_cast<i32>(plan.hull.size());
    const i32 facets = glm::min(planned, detail.hullCap);
    const size_t bedCount = detail.merged ? 1 : plan.beds.size();
    // The rule of SUPPORT: a bed never reaches past the bed that carries
    // it by more than a slight overhang. Every plane that bounds a bed
    // sideways is handed to the bed above, pushed out by that overhang.
    vector<Plane> support;
    vector<Plane> sides;
    for (size_t k = 0; k < bedCount; ++k) {
        sides.clear();
        const BedPlan& bed = plan.beds[k];
        const f32 thickness = bed.top - bed.bottom;
        // Merged, the lowest bed's joints carry up to the stack's top.
        const f32 top =
            (detail.merged ? plan.beds.back().top : bed.top) + plan.lift;
        // The lowest bed carries the root; the others bite a little into
        // the bed below so no two faces lie in one plane.
        const f32 bottom =
            k == 0 ? bed.bottom + plan.lift - reachOut
                   : bed.bottom + plan.lift - 0.03f * thickness;
        const f32 mid = 0.5f * (bed.top + bed.bottom) + plan.lift;
        Solid block = makeBox({ -reachOut, bottom, -reachOut },
                              { reachOut, top, reachOut });
        // The two families of joints: 0 and 2 across the strike, 1 and 3
        // across the dip.
        const f32 signA[4] = { 1.0f, 0.0f, -1.0f, 0.0f };
        const f32 signC[4] = { 0.0f, 1.0f, 0.0f, -1.0f };
        for (i32 j = 0; j < 4; ++j) {
            const Vec3 n = jointNormal(static_cast<f32>(j) * kQuarterTurn +
                                           bed.twist + bed.jitter[j],
                                       bed.lean[j]);
            const Vec3 point { bed.centreA + signA[j] * bed.halfA, mid,
                               bed.centreC + signC[j] * bed.halfC };
            sides.push_back({ n, glm::dot(n, point) });
        }
        if (detail.obliques) {
            const f32 cornerA[4] = { 1.0f, -1.0f, -1.0f, 1.0f };
            const f32 cornerC[4] = { 1.0f, 1.0f, -1.0f, -1.0f };
            for (i32 o = 0; o < bed.obliqueCount; ++o) {
                const ObliquePlan& cut = bed.obliques[o];
                const Vec3 n = jointNormal(
                    (static_cast<f32>(cut.corner) + 0.5f) * kQuarterTurn +
                        bed.twist + cut.turn,
                    cut.lean);
                const f32 keep = 1.0f - cut.share;
                const Vec3 point {
                    bed.centreA + cornerA[cut.corner] * bed.halfA * keep, mid,
                    bed.centreC + cornerC[cut.corner] * bed.halfC * keep
                };
                sides.push_back({ n, glm::dot(n, point) });
            }
        }
        for (const Plane& side : sides) {
            clip(block, side, FaceKind::Side, true);
        }
        const f32 jut = glm::max(params.overhang, 0.0f) * thickness;
        for (const Plane& below : support) {
            clip(block, { below.n, below.d + jut }, FaceKind::Side, true);
        }
        for (i32 f = 0; f < facets; ++f) {
            clip(block, plan.hull[static_cast<size_t>(f * planned / facets)],
                 FaceKind::Cut, true);
        }
        Solid halves[2];
        i32 halfCount = 1;
        if (detail.splits && bed.split.split) {
            const f32 angle = static_cast<f32>(bed.split.axis) * kQuarterTurn +
                              bed.twist + bed.split.turn;
            const Vec3 n = jointNormal(angle, 0.0f);
            const f32 extent = bed.split.axis == 0 ? bed.halfA : bed.halfC;
            const Vec3 point {
                bed.centreA + (bed.split.axis == 0 ? bed.split.offset * extent
                                                   : 0.0f),
                mid,
                bed.centreC + (bed.split.axis == 1 ? bed.split.offset * extent
                                                   : 0.0f)
            };
            const f32 d = glm::dot(n, point);
            const f32 gap = 0.02f * thickness;
            halves[0] = block;
            halves[1] = std::move(block);
            clip(halves[0], { n, d - gap }, FaceKind::Side, true);
            clip(halves[1], { -n, -d - gap }, FaceKind::Side, true);
            // Only the crowning bed's half settles: under another bed
            // the drop would leave that bed over a void.
            if (k + 1 == bedCount) {
                clip(halves[bed.split.lowSide],
                     { { 0.0f, 1.0f, 0.0f },
                       top - bed.split.drop * thickness },
                     FaceKind::Top, true);
            }
            halfCount = 2;
        } else {
            halves[0] = std::move(block);
        }
        const f32 reach =
            params.wear * glm::min(thickness,
                                   2.0f * glm::min(bed.halfA, bed.halfC));
        for (i32 h = 0; h < halfCount; ++h) {
            Solid& solid = halves[h];
            clip(solid, root, FaceKind::Bottom, false);
            if (detail.wearDivisor > 0) {
                const i32 cuts =
                    (static_cast<i32>(bed.wear[h].size()) +
                     detail.wearDivisor - 1) /
                    detail.wearDivisor;
                // A split bed's cuts belong to one half each: handed up
                // they would slice the bed above through its middle.
                vector<Plane> spare;
                wearSolid(solid, plan, bed.wear[h], cuts, reach,
                          k + 1 == bedCount ? Wear::Crown : Wear::Carrying,
                          halfCount == 1 ? sides : spare);
            }
            weldSolid(solid);
            if (!isClosedEnough(solid)) {
                continue;
            }
            solid.tint = bed.tint[h];
            solids.push_back(std::move(solid));
        }
        // What bounds this bed bounds the next, with all it inherited.
        support.insert(support.end(), sides.begin(), sides.end());
    }
    return solids;
}

// --- From solids to a mesh ------------------------------------------


} // namespace

RockType baseType(RockShape shape) {
    RockType type;
    switch (shape) {
    case RockShape::Outcrop:
    case RockShape::Count:
        break; // the defaults
    case RockShape::Slab:
        type.radiusMin = 3.6f;
        type.radiusMax = 4.4f;
        type.elongationMin = 1.2f;
        type.elongationMax = 1.8f;
        type.heightMin = 1.4f;
        type.heightMax = 2.6f;
        type.rootDepth = 3.5f;
        type.dipMin = 10.0f;
        type.dipMax = 24.0f;
        type.bedsMin = 1;
        type.bedsMax = 3;
        type.bedVariation = 0.5f;
        type.setbackMin = 0.06f;
        type.setbackMax = 0.16f;
        type.splitChance = 0.5f;
        type.wearCutsMin = 2;
        type.wearCutsMax = 4;
        type.wearMin = 0.12f;
        type.wearMax = 0.20f;
        type.hullFacetsMin = 4;
        type.hullFacetsMax = 6;
        type.hullTightnessMin = 1.0f;
        type.hullTightnessMax = 1.2f;
        break;
    case RockShape::Boulder:
        type.radiusMin = 0.6f;
        type.radiusMax = 0.8f;
        type.elongationMin = 1.0f;
        type.elongationMax = 1.4f;
        type.heightMin = 0.65f;
        type.heightMax = 1.0f;
        type.rootDepth = 0.3f;
        type.dipMin = 0.0f;
        type.dipMax = 25.0f;
        type.bedsMin = 1;
        type.bedsMax = 2;
        type.bedVariation = 0.5f;
        type.setbackMin = 0.10f;
        type.setbackMax = 0.25f;
        type.scarpBias = 0.3f;
        type.overhang = 0.0f;
        type.splitChance = 0.0f;
        type.jointJitterDeg = 16.0f;
        type.jointLeanDeg = 12.0f;
        type.corners = 2;
        type.wearCutsMin = 4;
        type.wearCutsMax = 7;
        type.wearMin = 0.25f;
        type.wearMax = 0.38f;
        type.hullFacetsMin = 7;
        type.hullFacetsMax = 10;
        type.hullTightnessMin = 0.85f;
        type.hullTightnessMax = 1.0f;
        break;
    case RockShape::Pebble:
        type.radiusMin = 0.45f;
        type.radiusMax = 0.55f;
        type.elongationMin = 1.0f;
        type.elongationMax = 1.5f;
        type.heightMin = 0.35f;
        type.heightMax = 0.55f;
        type.rootDepth = 0.1f;
        type.dipMin = 0.0f;
        type.dipMax = 20.0f;
        type.bedsMin = 1;
        type.bedsMax = 1;
        type.overhang = 0.0f;
        type.splitChance = 0.0f;
        type.jointJitterDeg = 18.0f;
        type.jointLeanDeg = 12.0f;
        type.corners = 0;
        type.wearCutsMin = 0;
        type.wearCutsMax = 0;
        type.wearMin = 0.30f;
        type.wearMax = 0.40f;
        type.hullFacetsMin = 3;
        type.hullFacetsMax = 4;
        type.hullTightnessMin = 0.85f;
        type.hullTightnessMax = 1.0f;
        break;
    }
    return type;
}

const char* shapeName(RockShape shape) {
    switch (shape) {
    case RockShape::Outcrop:
        return "outcrop";
    case RockShape::Slab:
        return "slab";
    case RockShape::Boulder:
        return "boulder";
    case RockShape::Pebble:
        return "pebble";
    case RockShape::Count:
        break;
    }
    return "";
}

RockParams paramsFor(const RockType& type, u32 seed) {
    const u32 h = hashU32(seed ^ 0x2f1b9d47u);
    const auto range = [&](u32 k, f32 lo, f32 hi) {
        return lo + (hi - lo) * core::roll01(h, k);
    };
    const auto count = [&](u32 k, i32 lo, i32 hi) {
        const i32 span = glm::max(hi - lo, 0) + 1;
        return lo + glm::min(static_cast<i32>(core::roll01(h, k) *
                                              static_cast<f32>(span)),
                             span - 1);
    };
    RockParams params;
    params.seed = seed;
    params.radius = range(0, type.radiusMin, type.radiusMax);
    params.elongation = range(1, type.elongationMin, type.elongationMax);
    params.height = range(2, type.heightMin, type.heightMax);
    params.rootDepth = type.rootDepth;
    params.dipDeg = range(3, type.dipMin, type.dipMax);
    params.beds = count(4, type.bedsMin, type.bedsMax);
    params.bedVariation = type.bedVariation;
    params.setback = range(5, type.setbackMin, type.setbackMax);
    params.scarpBias = type.scarpBias;
    params.overhang = type.overhang;
    params.splitChance = type.splitChance;
    params.jointJitterDeg = type.jointJitterDeg;
    params.jointLeanDeg = type.jointLeanDeg;
    params.corners = type.corners;
    params.wearCuts = count(6, type.wearCutsMin, type.wearCutsMax);
    params.wear = range(7, type.wearMin, type.wearMax);
    params.hullFacets = count(8, type.hullFacetsMin, type.hullFacetsMax);
    params.hullTightness =
        range(9, type.hullTightnessMin, type.hullTightnessMax);
    return params;
}

render::MeshData bakeRock(const RockParams& params, u32 detail) {
    const RockPlan plan = planRock(params);
    const vector<Solid> solids = buildSolids(params, plan, detailOf(detail));
    render::MeshData mesh;
    for (const Solid& solid : solids) {
        appendSolid(mesh, solid, plan.cosDip, plan.sinDip);
    }
    return mesh;
}

RockBounds boundsOf(const render::MeshData& mesh) {
    RockBounds bounds;
    for (const render::MeshVertex& v : mesh.vertices) {
        bounds.radius = glm::max(
            bounds.radius,
            std::sqrt(v.position.x * v.position.x +
                      v.position.z * v.position.z));
        bounds.height = glm::max(bounds.height, v.position.y);
        bounds.depth = glm::max(bounds.depth, -v.position.y);
    }
    return bounds;
}

} // namespace rock
