#include "engine/core/DetMath.hpp"
#include "engine/terrain/generation/Settlements.hpp"
#include "engine/terrain/generation/PathRouting.hpp"

#include <cmath>
#include <utility>

#include <glm/glm.hpp>

#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/terrain/generation/GridOps.hpp"

namespace render::terraingen::pathing {

namespace {

// What holds a point of a path's profile where it is: nothing (the
// profile moves it), the water or a village's terraces (the ground
// there is theirs, PathFooting), a brook's ford (held at the brook's
// water) or the band of the map's lines (held on the ground: no bench
// is cut there). A ford and the band start a ramp.
enum class Hold : u8 { Free, Water, Terrace, BrookFord, LineBand };
constexpr bool isHeld(Hold hold) { return hold != Hold::Free; }
constexpr bool rampsFrom(Hold hold) {
    return hold == Hold::BrookFord || hold == Hold::LineBand;
}
constexpr Hold holdOf(PathFooting footing) {
    switch (footing) {
    case PathFooting::Water:
        return Hold::Water;
    case PathFooting::Terrace:
        return Hold::Terrace;
    case PathFooting::Bench:
        return Hold::Free;
    }
    return Hold::Free;
}

// What a long profile holds to: the grade, the bound of the cut and
// fill, the steepest it may climb past that bound (0 = no steep pass)
// and the deepest it then cuts; `pinFront` / `pinBack` hold an end at
// the level it comes with (the path it leaves or joins there); `low` /
// `high`, when given, are the lowest and the highest ground under the
// line around each point: the fill is bounded from the lowest, the
// deepest cut from the highest.
struct ProfileSpec {
    f32 gradeMax { 0.0f };
    f32 cutMax { 0.0f };
    f32 steepMax { 0.0f };
    f32 steepCutMax { 0.0f };
    bool pinFront { false };
    bool pinBack { false };
    const vector<f32>* low { nullptr };
    const vector<f32>* high { nullptr };
};

// The path's long profile (ProfileSpec): the ground along the line held under
// `gradeMax` — the mean of the lowest profile of that grade over the
// ground and the highest under it (cut = fill), smoothed, then kept
// within `cutMax` of the ground and ON the ground where the path is in
// the water. Past the cut bound the stretch would stay steep: with
// `steepMax` > 0 the dry points are then lowered — never raised —
// until no step of the profile climbs faster (the highest profile
// under it at that grade, the water and the terraces being fixed
// points): a ledge is cut through, a bank is ramped down to the water.
// A brook's ford is a fixed point at the brook's water (the bed the
// water pass cuts there is as deep as it takes — a bench that passes
// over level is cut through and left a slot across the path); the band
// of the map's lines is held on the ground; both start a ramp.
// `level` comes in as the ground under each point (Hold says what holds
// it) and leaves as the profile.
void gradeProfile(const vector<Vec2>& line, const vector<Hold>& holds,
                  const ProfileSpec& spec, vector<f32>& level) {
    const f32 gradeMax = spec.gradeMax;
    const f32 cutMax = spec.cutMax;
    const f32 steepMax = spec.steepMax;
    const vector<f32>* low = spec.low;
    const vector<f32>* high = spec.high;
    const size_t count = level.size();
    if (count < 3) {
        return;
    }
    const vector<f32> ground = level;
    // The points the profile does not move.
    vector<u8> hold(count);
    for (size_t i = 0; i < count; ++i) {
        hold[i] = isHeld(holds[i]) ? 1 : 0;
    }
    hold.front() = hold.front() || spec.pinFront;
    hold.back() = hold.back() || spec.pinBack;
    vector<f32> upper = ground, lower = ground;
    for (size_t i = 1; i < count; ++i) {
        const f32 rise = gradeMax * glm::distance(line[i - 1], line[i]);
        upper[i] = glm::max(upper[i], upper[i - 1] - rise);
        lower[i] = glm::min(lower[i], lower[i - 1] + rise);
    }
    for (size_t i = count - 1; i-- > 0;) {
        const f32 rise = gradeMax * glm::distance(line[i + 1], line[i]);
        upper[i] = glm::max(upper[i], upper[i + 1] - rise);
        lower[i] = glm::min(lower[i], lower[i + 1] + rise);
    }
    for (size_t i = 0; i < count; ++i) {
        level[i] = 0.5f * (upper[i] + lower[i]);
    }
    for (u32 pass = 0; pass < 2; ++pass) {
        vector<f32> smooth = level;
        for (size_t i = 1; i + 1 < count; ++i) {
            smooth[i] = 0.25f * level[i - 1] + 0.5f * level[i] + 0.25f * level[i + 1];
        }
        level.swap(smooth);
    }
    for (size_t i = 0; i < count; ++i) {
        level[i] = hold[i] ? ground[i]
                           : glm::clamp(level[i], ground[i] - cutMax,
                                        ground[i] + cutMax);
        // A hollow under the line between two points is filled no
        // deeper than a point's ground is: the profile dips to it.
        if (!hold[i] && low != nullptr) {
            level[i] = glm::min(level[i], (*low)[i] + cutMax);
        }
    }
    if (steepMax > 0.0f) {
        // The bench meets the water a route texel before the route's
        // wet cells: the ribbon's edge falls anywhere inside the cell.
        const auto rise = [&](size_t from, size_t to) {
            const f32 run = glm::distance(line[from], line[to]);
            return steepMax *
                   (holds[from] == Hold::Water ? glm::max(run - kRouteTexel, 0.0f) : run);
        };
        // The way down to a ford is a ramp, not the steepest step the
        // profile allows: from a brook's water the bench climbs at
        // kFordGrade of that until it meets the profile.
        {
            constexpr f32 kFordGrade = 0.5f; // hand-tuned
            const auto ramp = [&](size_t i, size_t before, f32& carry) {
                if (rampsFrom(holds[i])) {
                    carry = level[i];
                } else if (carry < 1.0e29f) {
                    carry += kFordGrade * steepMax *
                             glm::distance(line[before], line[i]);
                    if (hold[i] || carry >= level[i]) {
                        carry = 1.0e30f; // the ramp is out
                    } else {
                        level[i] = carry;
                    }
                }
            };
            f32 carry = 1.0e30f;
            for (size_t i = 0; i < count; ++i) {
                ramp(i, i > 0 ? i - 1 : 0, carry);
            }
            carry = 1.0e30f;
            for (size_t i = count; i-- > 0;) {
                ramp(i, i + 1 < count ? i + 1 : i, carry);
            }
        }
        for (size_t i = 1; i < count; ++i) {
            if (!hold[i]) {
                level[i] = glm::min(level[i], level[i - 1] + rise(i - 1, i));
            }
        }
        for (size_t i = count - 1; i-- > 0;) {
            if (!hold[i]) {
                level[i] = glm::min(level[i], level[i + 1] + rise(i + 1, i));
            }
        }
        for (size_t i = 0; i < count; ++i) {
            if (!hold[i]) {
                level[i] = glm::max(level[i],
                                    (high != nullptr ? (*high)[i] : ground[i]) -
                                        glm::max(cutMax, spec.steepCutMax));
            }
        }
    }
}

constexpr f32 kCrowdStep = 2.5f;  // the levels apart two strips may overlap at
constexpr f32 kCrowdSlope = 0.5f; // and what a meter between the lines allows
constexpr u32 kCrowdApart = 6;    // the points of its own line a point neighbours

} // namespace

vector<Vec2> crowdedSpots(const MapPath& path, u32 self, const Traces& traces,
                          const TracedLines& lines, const FinalizeParams& params) {
    constexpr f32 kBankFoot = 2.0f;
    const auto halfOf = [&](const MapPath& line) {
        return benchOf(line.tier, params).halfWidth;
    };
    Traces own;
    own.add(self, path);
    vector<Vec2> spots;
    for (u32 i = 0; i < path.points.size(); ++i) {
        if (!benched(path.footing[i])) {
            continue;
        }
        const Vec3& p = path.points[i];
        bool crowded = false;
        Vec2 spot { 0.0f };
        const i32 cx = Traces::cellOf(p.x), cz = Traces::cellOf(p.z);
        const Traces* const sets[2] = { &traces, &own };
        for (const Traces* set : sets) {
            for (i32 dz = -1; dz <= 1 && !crowded; ++dz) {
                for (i32 dx = -1; dx <= 1 && !crowded; ++dx) {
                    const auto bucket = set->buckets.find(Traces::key(cx + dx, cz + dz));
                    if (bucket == set->buckets.end()) {
                        continue;
                    }
                    for (const auto& [id, j] : bucket->second) {
                        if (id == self && (set != &own ||
                                           (i > j ? i - j : j - i) <= kCrowdApart)) {
                            continue;
                        }
                        const MapPath& other = id == self ? path : lines[id];
                        const f32 clear = halfOf(path) + halfOf(other) + kBankFoot;
                        // The nearest of the two segments at that point.
                        for (const u32 k : { j > 0 ? j - 1 : j, j }) {
                            if (k + 1 >= other.points.size() ||
                                !benched(other.footing[k]) ||
                                !benched(other.footing[k + 1])) {
                                continue;
                            }
                            const Vec3& a = other.points[k];
                            const Vec3& b = other.points[k + 1];
                            const Vec2 along { b.x - a.x, b.z - a.z };
                            const f32 len2 = glm::dot(along, along);
                            const f32 t =
                                len2 > 0.0f
                                    ? glm::clamp(glm::dot(Vec2 { p.x - a.x, p.z - a.z },
                                                          along) / len2,
                                                 0.0f, 1.0f)
                                    : 0.0f;
                            const Vec2 q = Vec2 { a.x, a.z } + along * t;
                            const f32 d = glm::distance(Vec2 { p.x, p.z }, q);
                            if (d < clear && std::abs(glm::mix(a.y, b.y, t) - p.y) >
                                                 kCrowdStep + kCrowdSlope * d) {
                                crowded = true;
                                spot = 0.5f * (Vec2 { p.x, p.z } + q);
                            }
                        }
                        if (crowded) {
                            break;
                        }
                    }
                }
            }
        }
        if (crowded) {
            spots.push_back(spot);
        }
    }
    return spots;
}

vector<Vec2> wallSpots(const MapPath& path) {
    vector<Vec2> spots;
    for (size_t i = 1; i < path.points.size(); ++i) {
        const Vec3& a = path.points[i - 1];
        const Vec3& b = path.points[i];
        const f32 run = dmath::hypot(b.x - a.x, b.z - a.z);
        if (!benched(path.footing[i]) || !benched(path.footing[i - 1]) || run < 0.5f) {
            continue;
        }
        if (std::abs(b.y - a.y) > kWallGrade * run) {
            spots.push_back({ 0.5f * (a.x + b.x), 0.5f * (a.z + b.z) });
        }
    }
    return spots;
}

void logDeepCut(const MapPath& path, const DeepCut& cut) {
    if (cut.deepest > 0.0f) {
        LOG_INFO("paths: a walkable profile cuts past the bound over {:.0f} m of a "
                 "{:.0f} m {}, {:.1f} m at the deepest ({:.0f}, {:.0f})",
                 cut.length, path.length, nameOf(path.tier),
                 cut.deepest, cut.at.x, cut.at.y);
    }
}

MapPath tracePath(const RouteField& field, const GridSpec& window,
                  const vector<f32>& ground, const vector<Village>& villages,
                  const vector<u32>& cells, Vec2 from, Vec2 to,
                  const f32* startLevel, const f32* endLevel,
                  const Walker& walker, f32 settle, DeepCut* deepCut,
                  vector<u32>* cellPoint) {
    const f32 gradeMax = walker.gradeMax;
    const f32 cutMax = walker.cutMax;
    const f32 steepMax = walker.steepMax;
    // The crossings, on the route's own cells (the smoothed line
    // below grazes the bands' edges): one per wet run, at its entry.
    vector<MapPath::Crossing> crossed;
    {
        // The wet run being walked: the water it met, its fleuve cells,
        // those of them on a ford, the ford's site.
        struct WetRun {
            bool riviere { false };
            bool still { false };
            u32 fleuve { 0 };
            u32 forded { 0 };
            u16 site { 0 };
        };
        // A fleuve walked on its ford for four fifths of its cells at
        // least is forded there: the route's moves may graze the ford's
        // edge.
        constexpr u32 kFordedFifths = 4;
        bool inWater = false;
        WetRun run;
        // How the run crosses: a lake is bridged (no ford), a fleuve
        // forded on its site or bridged, a rivière forded where the path
        // enters it, a brook stepped over.
        const auto close = [&] {
            if (!inWater) {
                return;
            }
            MapPath::Crossing& crossing = crossed.back();
            if (run.still) {
                crossing.kind = CrossingKind::Bridge;
            } else if (run.fleuve > 0) {
                if (run.site != 0 && run.forded * 5 >= run.fleuve * kFordedFifths) {
                    crossing.kind = CrossingKind::FleuveFord;
                    crossing.at = field.fleuveFords[run.site - 1];
                } else {
                    crossing.kind = CrossingKind::Bridge;
                }
            } else {
                crossing.kind = run.riviere ? CrossingKind::RiviereFord
                                            : CrossingKind::Step;
            }
        };
        for (const u32 cell : cells) {
            const WaterClass w = field.water[cell];
            if (w == WaterClass::Dry) {
                close();
                inWater = false;
                continue;
            }
            if (!inWater) {
                crossed.push_back({ { field.x(cell % field.n), field.h[cell],
                                      field.z(cell / field.n) },
                                    CrossingKind::Step });
                run = WetRun {};
            }
            inWater = true;
            switch (w) {
            case WaterClass::Fleuve:
                ++run.fleuve;
                if (field.fleuveFord[cell] != 0) {
                    ++run.forded;
                    run.site = field.fleuveFord[cell];
                }
                break;
            case WaterClass::Riviere:
                run.riviere = true;
                break;
            case WaterClass::Still:
                run.still = true;
                break;
            case WaterClass::Brook:
            case WaterClass::Dry:
                break;
            }
        }
        close();
    }
    // The cells' staircase smoothed lightly (a switchback keeps
    // its turn), then a point every route texel; the ends sit
    // on the two hearts.
    vector<Vec2> line;
    line.push_back(from);
    for (const u32 cell : cells) {
        line.push_back({ field.x(cell % field.n), field.z(cell / field.n) });
    }
    line.push_back(to);
    for (u32 pass = 0; pass < 2; ++pass) {
        vector<Vec2> smooth = line;
        for (size_t i = 1; i + 1 < line.size(); ++i) {
            smooth[i] =
                0.25f * line[i - 1] + 0.5f * line[i] + 0.25f * line[i + 1];
        }
        line.swap(smooth);
    }
    vector<Vec2> points;
    f32 walked = 0.0f, next = 0.0f;
    points.push_back(line.front());
    for (size_t i = 1; i < line.size(); ++i) {
        const f32 seg = glm::distance(line[i - 1], line[i]);
        while (seg > 0.0f && next + kRouteTexel <= walked + seg) {
            next += kRouteTexel;
            points.push_back(
                glm::mix(line[i - 1], line[i], (next - walked) / seg));
        }
        walked += seg;
        if (cellPoint != nullptr && i <= cells.size()) {
            cellPoint->push_back(static_cast<u32>(points.size()) - 1);
        }
    }
    points.push_back(line.back());

    MapPath path;
    path.crossings = std::move(crossed);
    // The ground under a point: the villages' terraces where the
    // path runs on one, the window's ground elsewhere.
    vector<f32> level, low, high;
    vector<Hold> holds;
    const auto groundAt = [&](Vec2 q) {
        return field.fine != nullptr ? (*field.fine)(q.x, q.y)
                                     : bilinearWorld(window, ground, q.x, q.y);
    };
    const auto survey = [&] {
        constexpr f32 kSurveyStep = 2.0f; // the fine ground's texel
        level.resize(points.size());
        low.resize(points.size());
        high.resize(points.size());
        path.footing.resize(points.size());
        holds.resize(points.size());
        for (size_t i = 0; i < points.size(); ++i) {
            const Vec2 p = points[i];
            f32 h = groundAt(p);
            f32 lo = h, hi = h;
            // The ground under the line half-way to each neighbour.
            if (field.fine != nullptr) {
                for (const size_t other : { i > 0 ? i - 1 : i,
                                            i + 1 < points.size() ? i + 1 : i }) {
                    const f32 half = 0.5f * glm::distance(points[other], p);
                    const u32 steps = static_cast<u32>(half / kSurveyStep);
                    for (u32 k = 1; k <= steps; ++k) {
                        const f32 g = groundAt(glm::mix(
                            p, points[other],
                            0.5f * static_cast<f32>(k) / static_cast<f32>(steps)));
                        lo = glm::min(lo, g);
                        hi = glm::max(hi, g);
                    }
                }
            }
            bool onVillage = false;
            for (const Village& v : villages) {
                f32 weight = 0.0f;
                const f32 target = villageGroundAt(v, p.x, p.y, weight);
                h = glm::mix(h, target, weight);
                lo = glm::mix(lo, target, weight);
                hi = glm::mix(hi, target, weight);
                onVillage = onVillage || weight > 0.0f;
            }
            level[i] = h;
            low[i] = lo;
            high[i] = hi;
            // No bench in a rivière, a fleuve or a lake (the water
            // pass owns that ground) nor on a village (its terraces
            // are the ground). A brook is forded: the bench comes
            // down to its water and the bed is cut across it.
            const u32 cell = field.cellAt(p.x, p.y);
            path.footing[i] = unbenched(field.water[cell]) ? PathFooting::Water
                              : onVillage ? PathFooting::Terrace
                                          : PathFooting::Bench;
            f32 water = 0.0f;
            const bool ford =
                benched(path.footing[i]) && field.brookAt(p.x, p.y, water);
            if (ford) {
                level[i] = glm::min(level[i], water);
            }
            // In the band of the map's lines no bench is cut: the
            // point is held on the ground like a ford's.
            holds[i] = holdOf(path.footing[i]);
            if (holds[i] == Hold::Free) {
                holds[i] = ford                             ? Hold::BrookFord
                           : field.inLineBand(p.x, p.y) ? Hold::LineBand
                                                        : Hold::Free;
            }
            // In the water the path is AT the water: the window's
            // ground at a ribbon's edge is still the bank.
            if (path.footing[i] == PathFooting::Water) {
                level[i] = glm::min(level[i], field.surface[cell]);
            }
        }
        if (startLevel != nullptr) {
            level.front() = *startLevel;
        }
        if (endLevel != nullptr) {
            level.back() = *endLevel;
        }
    };
    survey();
    if (settle > 0.0f && points.size() > 6) {
        constexpr u32 kSettlePasses = 3;
        constexpr f32 kSettleStep = 1.0f;
        // What a meter off the route costs, in meters off the profile.
        constexpr f32 kSettleDrift = 0.05f;
        const i32 reach = static_cast<i32>(settle / kSettleStep);
        for (u32 pass = 0; pass < kSettlePasses; ++pass) {
            // The profile the line should hold: the grade, no cut bound.
            vector<f32> held = level;
            gradeProfile(points, holds, { .gradeMax = gradeMax, .cutMax = 1.0e9f },
                         held);
            vector<f32> shift(points.size(), 0.0f);
            vector<Vec2> normal(points.size(), Vec2 { 0.0f });
            for (size_t i = 2; i + 2 < points.size(); ++i) {
                const Vec2 along = points[i + 1] - points[i - 1];
                const f32 len = glm::length(along);
                if (isHeld(holds[i]) || len < 0.1f) {
                    continue;
                }
                normal[i] = Vec2 { -along.y, along.x } / len;
                f32 best = std::abs(level[i] - held[i]);
                for (i32 k = -reach; k <= reach; ++k) {
                    const f32 off = static_cast<f32>(k) * kSettleStep;
                    const Vec2 q = points[i] + normal[i] * off;
                    if (k == 0 || field.water[field.cellAt(q.x, q.y)] != WaterClass::Dry) {
                        continue;
                    }
                    const f32 miss =
                        std::abs(groundAt(q) - held[i]) +
                        kSettleDrift * std::abs(off);
                    if (miss < best) {
                        best = miss;
                        shift[i] = off;
                    }
                }
            }
            for (u32 smoothing = 0; smoothing < 2; ++smoothing) {
                vector<f32> smooth = shift;
                for (size_t i = 2; i + 2 < shift.size(); ++i) {
                    smooth[i] = !benched(path.footing[i]) ? 0.0f
                                            : 0.25f * shift[i - 1] + 0.5f * shift[i] +
                                                  0.25f * shift[i + 1];
                }
                shift.swap(smooth);
            }
            for (size_t i = 2; i + 2 < points.size(); ++i) {
                points[i] += normal[i] * shift[i];
            }
            survey();
        }
        walked = 0.0f;
        for (size_t i = 1; i < points.size(); ++i) {
            walked += glm::distance(points[i - 1], points[i]);
        }
    }
    path.length = walked;
    const vector<f32> surveyed = level;
    gradeProfile(points, holds,
                 { .gradeMax = gradeMax,
                   .cutMax = cutMax,
                   .steepMax = steepMax,
                   .steepCutMax = field.steepCutMax,
                   .pinFront = startLevel != nullptr,
                   .pinBack = endLevel != nullptr,
                   .low = field.fine != nullptr ? &low : nullptr,
                   .high = field.fine != nullptr ? &high : nullptr },
                 level);
    // What staying walkable cost: the stretch cut past the cut bound.
    if (deepCut != nullptr) {
        for (size_t i = 1; i < points.size(); ++i) {
            const f32 cut = surveyed[i] - level[i];
            if (!benched(path.footing[i]) || cut <= cutMax + 0.5f) {
                continue;
            }
            deepCut->length += glm::distance(points[i - 1], points[i]);
            if (cut > deepCut->deepest) {
                deepCut->deepest = cut;
                deepCut->at = points[i];
            }
        }
    }
    path.points.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        path.points.push_back({ points[i].x, level[i], points[i].y });
    }
    return path;
}

} // namespace render::terraingen::pathing
