#include "engine/core/DetMath.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/terrain/generation/Settlements.hpp"
#include "engine/terrain/generation/PathRouting.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

#include <glm/glm.hpp>

#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/terrain/generation/FloodHeap.hpp"
#include "engine/terrain/generation/GridOps.hpp"

namespace render::terraingen::pathing {

namespace {


// The walker's costs, hand-tuned, in meters of flat walk. A step at
// the path's grade costs twice its length; past it the price climbs
// steeply (a step half as steep again costs ten times its length), so
// the route takes a slope in switchbacks rather than straight up.
// Ground over 30 degrees is a bench to cut; a course is entered at its
// tier's price (a brook is stepped over, a rivière wants its ford, a
// fleuve one of its own — off them it is a bridge to build, dear enough
// that a path walks kilometers to a ford) and walked in at its tier's
// drag; a lake or the sea is swum.
constexpr f32 kCliffSlope = 0.5774f;
constexpr f32 kCliffMul = 4.0f;
// What a bridge costs: a fleuve entered off its fords, a lake entered
// from the dry (no shortcut across a course), a wall the profile
// cannot hold.
constexpr f32 kBridgeCost = 10000.0f;
constexpr f32 kFordEnter = 30.0f;
constexpr f32 kFleuveFordEnter = 60.0f;
// A fleuve is forded where it runs quiet, wide open and shallow on its
// own (FinalizeParams::fleuveFord*; the walker prices the way down to
// it). A ford caps the carve, it never fills a bed: a fleuve in its
// gorge or under a lake has none. Only the fords a path walks are cut
// (TileBake).
// Per WaterClass: the price of entering it and the drag of a meter in
// it (a lake's is swimming).
struct WaterPrice {
    f32 enter;
    f32 drag;
};
constexpr WaterPrice kWaterPrice[] = {
    { 0.0f, 1.0f },          // Dry
    { 20.0f, 2.0f },         // Brook
    { 400.0f, 8.0f },        // Riviere
    { kBridgeCost, 40.0f },  // Fleuve
    { kBridgeCost, 40.0f },  // Still
};
static_assert(std::size(kWaterPrice) == static_cast<size_t>(WaterClass::Still) + 1);
constexpr const WaterPrice& priceOf(WaterClass w) {
    return kWaterPrice[static_cast<size_t>(w)];
}

// The sixteen moves of the route: the eight neighbours and the eight
// knight moves — headings 22.5 degrees apart, so a traverse can hold a
// grade on any slope (eight headings left 45 degree steps: no gentle
// line across most hillsides).
constexpr i32 kMoves[16][2] = {
    { 1, 0 },  { -1, 0 }, { 0, 1 },  { 0, -1 }, { 1, 1 },  { 1, -1 },
    { -1, 1 }, { -1, -1 }, { 2, 1 }, { 2, -1 }, { -2, 1 }, { -2, -1 },
    { 1, 2 },  { 1, -2 }, { -1, 2 }, { -1, -2 },
};

// The part of a move's price its grade leaves alone, as one byte: the
// bridge it needs, the cliff it climbs, the water it enters (its drag)
// and how (its entry price), and whether it walks a laid path. A route
// search reads it once per move of its window (routeCells).
enum MoveBits : u8 {
    kMoveBridge = 1u << 0,
    kMoveCliff = 1u << 1,
    kMoveDragShift = 2, // 3 bits: the WaterClass whose drag it pays
    kMoveEnterShift = 5, // 2 bits: an Enter
    kMoveLaid = 1u << 7,
};
enum class Enter : u8 { None, Water, Ford, FleuveFord };
u8 moveCodeOf(const RouteField& f, const Walker& walker, u32 from, u32 to, f32 run) {
    bool cliff = f.cliff[to] != 0;
    bool bridge = false;
    // The fine ground under the move: what its relief leaves once the
    // profile has climbed all it may is the bench's to cut and fill.
    // Past its bounds it is a bench to cut deep; past the deepest cut
    // the profile cannot hold — a wall across the path —, a bridge to
    // build, priced as a fleuve off its fords: the route walks
    // kilometers round it and still links what nothing else joins.
    if (!f.low.empty() && walker.steepMax > 0.0f) {
        const f32 left = glm::max(f.high[from], f.high[to]) -
                         glm::min(f.low[from], f.low[to]) - walker.steepMax * run;
        cliff = cliff || left > 2.0f * walker.cutMax;
        bridge = left > glm::max(walker.cutMax, f.steepCutMax) + walker.cutMax;
    }
    using enum WaterClass;
    const WaterClass w = f.water[to];
    const WaterClass before = f.water[from];
    WaterClass drag = Dry;
    Enter enter = Enter::None;
    switch (w) {
    case Dry:
        break;
    case Still:
        drag = Still;
        enter = before == Dry ? Enter::Water : Enter::None;
        break;
    case Brook:
    case Riviere:
    case Fleuve: {
        // A fleuve on its ford is waded like a rivière.
        const bool fleuveFord = w == Fleuve && f.fleuveFord[to] != 0;
        drag = fleuveFord ? Riviere : w;
        // A fleuve is entered at its price from a brook's band too.
        if (before == Dry || (w == Fleuve && before < Fleuve)) {
            enter = fleuveFord                    ? Enter::FleuveFord
                    : (w == Riviere && f.ford[to]) ? Enter::Ford
                                                   : Enter::Water;
        }
        break;
    }
    }
    return static_cast<u8>((bridge ? kMoveBridge : 0u) | (cliff ? kMoveCliff : 0u) |
                           (static_cast<u32>(drag) << kMoveDragShift) |
                           (static_cast<u32>(enter) << kMoveEnterShift));
}

// What a move's code adds to its price and multiplies the grade's price
// by. The factor is a power of two times at most one drag that is not,
// so the grade's price times it rounds once, as when the factors were
// applied one after the other.
struct FixedPrice {
    f32 add;
    f32 factor;
};
static_assert(kCliffMul == 4.0f, "a power of two: FixedPrice::factor rounds once");
FixedPrice fixedPriceOfCode(u8 code) {
    FixedPrice price { 0.0f, 1.0f };
    if (code & kMoveBridge) {
        price.add += kBridgeCost;
    }
    if (code & kMoveCliff) {
        price.factor *= kCliffMul;
    }
    const auto drag = static_cast<WaterClass>((code >> kMoveDragShift) & 7u);
    if (drag != WaterClass::Dry) {
        price.factor *= priceOf(drag).drag;
    }
    switch (static_cast<Enter>((code >> kMoveEnterShift) & 3u)) {
    case Enter::None:
        break;
    case Enter::Water:
        price.add += priceOf(drag).enter;
        break;
    case Enter::Ford:
        price.add += kFordEnter;
        break;
    case Enter::FleuveFord:
        price.add += kFleuveFordEnter;
        break;
    }
    return price;
}
// Every code's price, the laid bit aside.
const std::array<FixedPrice, 128>& fixedPrices() {
    static const std::array<FixedPrice, 128> table = [] {
        std::array<FixedPrice, 128> out {};
        for (u32 code = 0; code < out.size(); ++code) {
            out[code] = fixedPriceOfCode(static_cast<u8>(code));
        }
        return out;
    }();
    return table;
}

// The price of a meter walked at `grade` (the grade the route holds
// there, routeCells), before the fixed factor.
f32 gradePriceOf(const Walker& walker, f32 grade) {
    const f32 gradeMax = walker.gradeMax;
    f32 mul = 1.0f + (grade / gradeMax) * (grade / gradeMax);
    if (grade > gradeMax) {
        const f32 over = (grade - gradeMax) / (walker.overGrade * gradeMax);
        mul = 2.0f + 2.0f * over + 8.0f * over * over;
    }
    return mul;
}

// The price of a move of `run` meters walked at `grade`, its code `code`.
f32 moveCost(u8 code, const Walker& walker, f32 run, f32 grade) {
    const FixedPrice& fixed = fixedPrices()[code & ~kMoveLaid];
    return fixed.add + run * (gradePriceOf(walker, grade) * fixed.factor);
}

// Whether the cell (row, c) is one of the goal's.
bool reached(const RouteField& f, const RouteGoal& goal, i32 row, i32 c) {
    switch (goal.kind) {
    case RouteGoal::Kind::Disk:
        return glm::max(dmath::hypot(f.x(static_cast<u32>(c)) - goal.at.x,
                                     f.z(static_cast<u32>(row)) - goal.at.y) -
                            goal.radius,
                        0.0f) <= 0.0f;
    case RouteGoal::Kind::Map:
        return (*goal.map)[static_cast<size_t>(row) * f.n + static_cast<size_t>(c)] <= 0.0f;
    }
    return false;
}

} // namespace

f32 movePrice(const RouteField& f, const Walker& walker, u32 from, u32 to, f32 run,
              f32 grade) {
    return moveCost(moveCodeOf(f, walker, from, to, run), walker, run, grade);
}

RouteField routeField(const GridSpec& window, const vector<f32>& ground,
                      const HydrologyResult& hydro, f32 seaLevel, f32 minX,
                      f32 minZ, f32 size, const FinalizeParams& params) {
    RouteField f;
    f.steepCutMax = params.steepCutMax;
    f.rectX = minX;
    f.rectZ = minZ;
    f.rectSize = size;
    const u32 stride = glm::max(
        1u, static_cast<u32>(std::lround(kRouteTexel / window.texelSize)));
    f.n = (window.n - 1) / stride + 1;
    f.texelSize = window.texelSize * static_cast<f32>(stride);
    f.originX = window.originX;
    f.originZ = window.originZ;
    const size_t cells = static_cast<size_t>(f.n) * f.n;
    f.h.resize(cells);
    f.water.assign(cells, WaterClass::Dry);
    f.ford.assign(cells, 0);
    f.fleuveFord.assign(cells, 0);
    f.surface.assign(cells, kUnset);
    f.brook.assign(cells, 0);
    vector<f32> brookAway(cells, kUnset);
    for (u32 r = 0; r < f.n; ++r) {
        for (u32 c = 0; c < f.n; ++c) {
            f.h[static_cast<size_t>(r) * f.n + c] =
                ground[static_cast<size_t>(r * stride) * window.n + c * stride];
        }
    }
    f.smooth = f.h;
    for (u32 r = 1; r + 1 < f.n; ++r) {
        for (u32 c = 1; c + 1 < f.n; ++c) {
            f32 sum = 0.0f;
            for (i32 dr = -1; dr <= 1; ++dr) {
                for (i32 dc = -1; dc <= 1; ++dc) {
                    sum += f.h[static_cast<size_t>(static_cast<i32>(r) + dr) * f.n +
                               static_cast<size_t>(static_cast<i32>(c) + dc)];
                }
            }
            f.smooth[static_cast<size_t>(r) * f.n + c] = sum / 9.0f;
        }
    }
    f.cliff.assign(cells, 0);
    for (u32 r = 1; r + 1 < f.n; ++r) {
        for (u32 c = 1; c + 1 < f.n; ++c) {
            const size_t i = static_cast<size_t>(r) * f.n + c;
            const f32 hx = f.smooth[i + 1] - f.smooth[i - 1];
            const f32 hz = f.smooth[i + f.n] - f.smooth[i - f.n];
            f.cliff[i] =
                std::sqrt(hx * hx + hz * hz) / (2.0f * f.texelSize) > kCliffSlope;
        }
    }
    // Still water: the sea, and the lakes through their bounds first
    // (lakeCovering walks every lake).
    for (u32 r = 0; r < f.n; ++r) {
        for (u32 c = 0; c < f.n; ++c) {
            const size_t i = static_cast<size_t>(r) * f.n + c;
            if (f.h[i] < seaLevel + kSeaShore) {
                f.water[i] = WaterClass::Still;
            }
        }
    }
    for (const Lake& lake : hydro.lakes) {
        f.forCells(f.cellRange(lake.minX, lake.minZ, lake.maxX, lake.maxZ),
                   [&](u32 c, u32 r, size_t i) {
                       if (lake.covers(f.x(c), f.z(r))) {
                           f.water[i] = WaterClass::Still;
                           f.surface[i] = glm::min(f.surface[i], lake.level);
                       }
                   });
    }
    // Raises the cells within `radius` of (x, z) to `v`: each keeps the
    // highest value stamped on it (for the water, its class's rank: a
    // lake stays a lake under its course).
    const auto stamp = [&](auto& grid, f32 x, f32 z, f32 radius, auto v) {
        f.forCells(f.cellRange(x - radius, z - radius, x + radius, z + radius),
                   [&](u32 c, u32 r, size_t i) {
                       if (dmath::hypot(f.x(c) - x, f.z(r) - z) <= radius) {
                           auto& cell = grid[i];
                           cell = cell > v ? cell : v;
                       }
                   });
    };
    // A course is stamped every kStampStep along its segments, over a
    // band of kWetBand half-width at least: no move slips through a
    // brook. A course under kCourseHalfMin is no water to cross; a
    // segment past kCourseGap is a gap in the course, not water.
    constexpr f32 kWetBand = 12.0f;
    constexpr f32 kStampStep = 8.0f;
    constexpr f32 kCourseHalfMin = 0.5f;
    constexpr f32 kCourseGap = 200.0f;
    // A rivière's ford serves the cells within kRiviereFordRadius.
    constexpr f32 kRiviereFordRadius = 24.0f;
    for (const River& river : hydro.rivers) {
        for (size_t k = 0; k + 1 < river.points.size(); ++k) {
            const RiverPoint& p = river.points[k];
            const RiverPoint& q = river.points[k + 1];
            const f32 len = dmath::hypot(q.x - p.x, q.z - p.z);
            if (p.halfWidth < kCourseHalfMin || q.halfWidth < kCourseHalfMin ||
                len > kCourseGap) {
                continue;
            }
            const bool brook = p.tier == 0;
            if (brook) {
                f.brooks.push_back({ { p.x, p.z }, { q.x, q.z }, p.surface, q.surface,
                                     p.halfWidth, q.halfWidth });
            }
            const u32 steps = glm::max(1u, static_cast<u32>(len / kStampStep));
            for (u32 s = 0; s <= steps; ++s) {
                const f32 t = static_cast<f32>(s) / static_cast<f32>(steps);
                const f32 x = glm::mix(p.x, q.x, t), z = glm::mix(p.z, q.z, t);
                const f32 radius =
                    glm::max(glm::mix(p.halfWidth, q.halfWidth, t), kWetBand);
                if (brook) {
                    const f32 reach = radius + f.texelSize;
                    f.forCells(f.cellRange(x - reach, z - reach, x + reach, z + reach),
                               [&](u32 c, u32 r, size_t i) {
                                   const f32 d = dmath::hypot(f.x(c) - x, f.z(r) - z);
                                   if (d < brookAway[i]) {
                                       brookAway[i] = d;
                                       f.brook[i] = static_cast<u32>(f.brooks.size());
                                   }
                               });
                }
                stamp(f.water, x, z, radius, waterOfTier(p.tier));
                const f32 level = glm::mix(p.surface, q.surface, t);
                f.forCells(f.cellRange(x - radius, z - radius, x + radius, z + radius),
                           [&](u32 c, u32 r, size_t i) {
                               if (dmath::hypot(f.x(c) - x, f.z(r) - z) <= radius) {
                                   f.surface[i] = glm::min(f.surface[i], level);
                               }
                           });
            }
        }
        for (const Vec2& spot : river.fords) {
            stamp(f.ford, spot.x, spot.y, kRiviereFordRadius, u8 { 1 });
        }
    }
    // The fleuves' fords, once every course is stamped.
    // A fleuve's section is read for a ford between kSectionMin (a
    // shorter one has no slope to read) and kSectionGap (a longer one
    // is a gap in the course).
    constexpr f32 kSectionMin = 1.0f;
    constexpr f32 kSectionGap = 400.0f;
    u32 sections = 0, quiet = 0, shallow = 0;
    for (const River& river : hydro.rivers) {
        struct Site {
            Vec3 at { 0.0f };
            Vec2 across { 0.0f };
            f32 half { 0.0f };
            f32 bank { kUnset };
        };
        // The walker's ford: the full-cap core of the bed's.
        Site best;
        i32 stretch = -1;
        const auto keep = [&] {
            if (isUnset(best.bank) || f.fleuveFords.size() >= 0xfffeu) {
                return;
            }
            f.fleuveFords.push_back(best.at);
            const u16 id = static_cast<u16>(f.fleuveFords.size());
            const f32 reach = best.half + 2.0f * f.texelSize;
            const f32 band = fordCoreRadius(params, 2, best.half);
            for (f32 s = -reach; s <= reach; s += 0.5f * f.texelSize) {
                const f32 x = best.at.x + best.across.x * s;
                const f32 z = best.at.z + best.across.y * s;
                stamp(f.ford, x, z, band, u8 { 1 });
                stamp(f.fleuveFord, x, z, band, id);
            }
        };
        f32 along = 0.0f;
        for (size_t k = 1; k + 1 < river.points.size(); ++k) {
            const RiverPoint& p = river.points[k];
            along += dmath::hypot(p.x - river.points[k - 1].x,
                                p.z - river.points[k - 1].z);
            if (p.tier < 2) {
                continue;
            }
            // The reach around the point, fleuveFordReach to each side.
            size_t a = k - 1, b = k + 1;
            while (a > 0 && dmath::hypot(river.points[a].x - p.x,
                                       river.points[a].z - p.z) < params.fleuveFordReach) {
                --a;
            }
            while (b + 1 < river.points.size() &&
                   dmath::hypot(river.points[b].x - p.x, river.points[b].z - p.z) <
                       params.fleuveFordReach) {
                ++b;
            }
            const RiverPoint& up = river.points[a];
            const RiverPoint& down = river.points[b];
            const i32 here = static_cast<i32>(along / params.fleuveFordSpacing);
            if (here != stretch) {
                keep();
                best = Site {};
                stretch = here;
            }
            const f32 len = dmath::hypot(down.x - up.x, down.z - up.z);
            if (len < kSectionMin || len > kSectionGap) {
                continue;
            }
            ++sections;
            if ((up.surface - down.surface) / len > params.fleuveFordSlope ||
                f.water[f.cellAt(p.x, p.z)] == WaterClass::Still) {
                continue;
            }
            ++quiet;
            const Vec2 across { -(down.z - up.z) / len, (down.x - up.x) / len };
            f32 deepest = 0.0f;
            for (f32 s = -p.halfWidth; s <= p.halfWidth; s += 0.5f * f.texelSize) {
                deepest = glm::max(
                    deepest, p.surface - f.h[f.cellAt(p.x + across.x * s,
                                                      p.z + across.y * s)]);
            }
            if (deepest > params.fleuveFordBed) {
                continue;
            }
            ++shallow;
            const f32 side = p.halfWidth + 2.0f * f.texelSize;
            const f32 bank =
                glm::max(f.h[f.cellAt(p.x + across.x * side, p.z + across.y * side)],
                         f.h[f.cellAt(p.x - across.x * side, p.z - across.y * side)]) -
                p.surface;
            if (bank <= params.fleuveFordBank && bank < best.bank) {
                best = { { p.x, p.surface, p.z }, across, p.halfWidth, bank };
            }
        }
        keep();
    }
    LOG_INFO("route field: {} fleuve ford sites ({} fleuve sections, {} quiet, "
             "{} shallow on their own)",
             f.fleuveFords.size(), sections, quiet, shallow);
    return f;
}

void surveyFine(RouteField& f, const GroundRead& fine, f32 minX, f32 minZ,
                f32 size) {
    constexpr u32 kTaps = 4; // per side: the fine ground's texels in a cell
    f.fine = &fine;
    f.low = f.h;
    f.high = f.h;
    core::parallelRows(f.n, [&](u32 r) {
        const f32 z = f.z(r);
        if (z < minZ || z > minZ + size) {
            return;
        }
        for (u32 c = 0; c < f.n; ++c) {
            const f32 x = f.x(c);
            if (x < minX || x > minX + size) {
                continue;
            }
            f32 lo = kUnset, hi = -kUnset;
            for (u32 tz = 0; tz < kTaps; ++tz) {
                for (u32 tx = 0; tx < kTaps; ++tx) {
                    const f32 g = fine(
                        x + ((static_cast<f32>(tx) + 0.5f) / kTaps - 0.5f) * f.texelSize,
                        z + ((static_cast<f32>(tz) + 0.5f) / kTaps - 0.5f) * f.texelSize);
                    lo = glm::min(lo, g);
                    hi = glm::max(hi, g);
                }
            }
            const size_t i = static_cast<size_t>(r) * f.n + c;
            f.low[i] = lo;
            f.high[i] = hi;
        }
    });
}

vector<u32> routeCells(const RouteField& f, const Walker& walker, f32 ax, f32 az,
                       f32 lowX, f32 lowZ, f32 highX, f32 highZ,
                       const RouteGoal& target, const Laid* laid,
                       const vector<f32>* crowd, RouteMemo* reuse) {
    if (f.cancel && f.cancel->load(std::memory_order_relaxed)) {
        return {};
    }
    // The cheapest meter a move can cost.
    const f32 cheapest = laid != nullptr ? glm::min(laid->cost, 1.0f) : 1.0f;
    const i32 n = static_cast<i32>(f.n);
    const auto cellOf = [&](f32 v, f32 lo) {
        return glm::clamp(static_cast<i32>(std::lround((v - lo) / f.texelSize)), 0, n - 1);
    };
    const i32 c0 = cellOf(lowX, f.originX);
    const i32 c1 = cellOf(highX, f.originX);
    const i32 r0 = cellOf(lowZ, f.originZ);
    const i32 r1 = cellOf(highZ, f.originZ);
    const i32 w = c1 - c0 + 1;
    const i32 hgt = r1 - r0 + 1;
    // The state is (cell, heading of the move that reached it): a turn
    // costs kTurnCost meters per radian, so the route takes a slope in
    // LONG switchback legs — free turns gave zigzags a few cells long,
    // which the line's smoothing flattened into a straight climb.
    // The grade a move is priced at is the one the BENCH will hold: the
    // route's grade read over the walker's baseline (a running mean of
    // the moves' own grades, carried along the best way to each state).
    // Sixteen headings leave no gentle move across a steep hillside —
    // a contour along an axis has nothing between level and 45 % of
    // the slope — but a level move and a climbing one in turn ARE a
    // gentle traverse once the line is smoothed and benched; priced
    // move by move, the route stacked short climbing legs up the face.
    constexpr u32 kHeadings = 16;
    f32 heading[kHeadings], run[kHeadings], keep[kHeadings], least[kHeadings];
    for (u32 m = 0; m < kHeadings; ++m) {
        heading[m] = dmath::atan2(static_cast<f32>(kMoves[m][1]),
                                static_cast<f32>(kMoves[m][0]));
        run[m] = f.texelSize * dmath::hypot(static_cast<f32>(kMoves[m][0]),
                                     static_cast<f32>(kMoves[m][1]));
        keep[m] = dmath::exp(-run[m] / walker.baseline);
        // No move costs less than its run at the cheapest meter.
        least[m] = cheapest * run[m];
    }
    f32 turn[kHeadings][kHeadings], bend[kHeadings][kHeadings];
    for (u32 i = 0; i < kHeadings; ++i) {
        for (u32 j = 0; j < kHeadings; ++j) {
            f32 delta = std::abs(heading[i] - heading[j]);
            delta = glm::min(delta, core::kTau - delta);
            turn[i][j] = bend[i][j] = walker.turnCost * delta;
            // Read over a baseline, a grade is diluted by any level
            // walk: a spur out and back between two steep moves would
            // pay for a climb the line, folded on itself, cannot hold.
            // A turn back is a hairpin — a platform to cut — and is
            // priced as one: the route takes a face in few long legs.
            if (delta > core::kPi * 0.5f) {
                const f32 back = (delta - core::kPi * 0.5f) / (core::kPi * 0.5f);
                turn[i][j] += walker.hairpinCost * back * back;
            }
        }
    }
    const size_t windowCells = static_cast<size_t>(w) * hgt;
    // What every try of one route reads alike (RouteMemo): kept from the
    // first, made again for another window.
    RouteMemo own;
    RouteMemo& memo = reuse != nullptr ? *reuse : own;
    const size_t states = windowCells * kHeadings;
    if (!memo.filled || memo.c0 != c0 || memo.c1 != c1 || memo.r0 != r0 || memo.r1 != r1) {
        memo.c0 = c0;
        memo.c1 = c1;
        memo.r0 = r0;
        memo.r1 = r1;
        memo.filled = true;
        // Per state (the cell a move enters, its heading): the move's code
        // (moveCodeOf, its laid bit included), read by the flood back and the
        // search alike.
        vector<u8>& moveCode = memo.moveCode;
        moveCode.assign(states, 0);
        core::parallelRows(static_cast<u32>(hgt), [&](u32 wr) {
            const i32 row = r0 + static_cast<i32>(wr);
            for (i32 c = c0; c <= c1; ++c) {
                const u32 to = static_cast<u32>(row * n + c);
                const size_t at = static_cast<size_t>(wr) * w + static_cast<size_t>(c - c0);
                for (u32 m = 0; m < kHeadings; ++m) {
                    const i32 pr = row - kMoves[m][1], pc = c - kMoves[m][0];
                    if (pr < r0 || pr > r1 || pc < c0 || pc > c1) {
                        continue;
                    }
                    const u32 from = static_cast<u32>(pr * n + pc);
                    moveCode[at * kHeadings + m] = static_cast<u8>(
                        moveCodeOf(f, walker, from, to, run[m]) |
                        (laid != nullptr && laid->walks(from, to) ? kMoveLaid : 0u));
                }
            }
        });
        // The heuristic of a cell: the cheapest way left to the goal on the
        // same moves priced at the least they can cost whatever the route
        // before them — no turn, no crowd, the grade a move holds when the
        // way to it was level, a laid path at its price where one runs. One
        // search back from the goal over the cells alone (no heading); the
        // route search then opens little past the ways that can still win.
        // Held a hair under, so the sums' rounding never overshoots it.
        constexpr f32 kUnder = 0.999f;
        vector<f32>& away = memo.away;
        away.assign(windowCells, kUnset);
        {
            SlotHeap back { windowCells };
            for (i32 row = r0; row <= r1; ++row) {
                for (i32 c = c0; c <= c1; ++c) {
                    if (reached(f, target, row, c)) {
                        const u32 at = static_cast<u32>((row - r0) * w + (c - c0));
                        away[at] = 0.0f;
                        back.push(floodKey(0.0f, at));
                    }
                }
            }
            memo.goal = !back.empty();
            while (!back.empty()) {
                const u64 top = back.pop();
                const u32 at = static_cast<u32>(top & 0xffffffffull);
                const i32 row = r0 + static_cast<i32>(at) / w;
                const i32 c = c0 + static_cast<i32>(at) % w;
                const u32 to = static_cast<u32>(row * n + c);
                for (u32 m = 0; m < kHeadings; ++m) {
                    const i32 pr = row - kMoves[m][1], pc = c - kMoves[m][0];
                    if (pr < r0 || pr > r1 || pc < c0 || pc > c1) {
                        continue;
                    }
                    const u8 code = moveCode[static_cast<size_t>(at) * kHeadings + m];
                    const u32 from = static_cast<u32>(pr * n + pc);
                    const f32 grade =
                        glm::mix(std::abs(f.smooth[to] - f.smooth[from]) / run[m], 0.0f, keep[m]);
                    f32 cost = moveCost(code, walker, run[m], grade);
                    if (code & kMoveLaid) {
                        cost = glm::min(cost, laid->cost * run[m]);
                    }
                    const u32 prev = static_cast<u32>((pr - r0) * w + (pc - c0));
                    if (away[at] + cost < away[prev]) {
                        away[prev] = away[at] + cost;
                        back.push(floodKey(away[prev], prev));
                    }
                }
            }
            for (f32& value : away) {
                value *= kUnder;
            }
        }
    }
    if (!memo.goal) {
        return {}; // no goal in the window
    }
    const vector<u8>& moveCode = memo.moveCode;
    const vector<f32>& away = memo.away;
    const auto heuristic = [&](i32 row, i32 c) {
        return away[static_cast<size_t>(row - r0) * w + (c - c0)];
    };
    vector<f32> best(states, kUnset);
    vector<u32> parent(states, 0xffffffffu);
    vector<f32> held(states, 0.0f); // the grade held on arrival
    // (f-score, state), the cheapest first.
    SlotHeap open { windowCells * kHeadings };
    // A start outside the window sets out from its nearest cell.
    const i32 sc = glm::clamp(cellOf(ax, f.originX), c0, c1);
    const i32 sr = glm::clamp(cellOf(az, f.originZ), r0, r1);
    const u32 start = static_cast<u32>((sr - r0) * w + (sc - c0));
    for (u32 m = 0; m < kHeadings; ++m) {
        best[static_cast<size_t>(start) * kHeadings + m] = 0.0f;
        open.push(floodKey(heuristic(sr, sc), start * kHeadings + m));
    }
    u32 goal = 0xffffffffu;
    while (!open.empty()) {
        const u64 top = open.pop();
        const u32 state = static_cast<u32>(top & 0xffffffffull);
        const u32 at = state / kHeadings;
        const u32 dir = state % kHeadings;
        const i32 row = r0 + static_cast<i32>(at) / w;
        const i32 c = c0 + static_cast<i32>(at) % w;
        const f32 h = heuristic(row, c);
        if (h <= 0.0f) {
            goal = state;
            break;
        }
        const u32 from = static_cast<u32>(row * n + c);
        for (u32 m = 0; m < kHeadings; ++m) {
            const i32 nr = row + kMoves[m][1], nc = c + kMoves[m][0];
            if (nr < r0 || nr > r1 || nc < c0 || nc > c1) {
                continue;
            }
            const u32 next =
                static_cast<u32>((nr - r0) * w + (nc - c0)) * kHeadings + m;
            if (best[state] + least[m] >= best[next]) {
                continue; // no price of this move betters the state
            }
            const u32 to = static_cast<u32>(nr * n + nc);
            const u8 code = moveCode[next];
            const f32 grade = glm::mix(std::abs(f.smooth[to] - f.smooth[from]) / run[m],
                                       held[state], keep[m]);
            const f32 g =
                (code & kMoveLaid)
                    ? best[state] + bend[dir][m] + laid->cost * run[m]
                    : best[state] + turn[dir][m] + moveCost(code, walker, run[m], grade) +
                          (crowd != nullptr ? (*crowd)[to] : 0.0f);
            if (g < best[next]) {
                best[next] = g;
                held[next] = grade;
                parent[next] = state;
                open.push(floodKey(g + heuristic(nr, nc), next));
            }
        }
    }
    vector<u32> cells;
    for (u32 state = goal; state != 0xffffffffu; state = parent[state]) {
        const u32 at = state / kHeadings;
        cells.push_back(static_cast<u32>((r0 + static_cast<i32>(at) / w) * n +
                                         (c0 + static_cast<i32>(at) % w)));
    }
    std::reverse(cells.begin(), cells.end());
    return cells;
}

} // namespace render::terraingen::pathing
