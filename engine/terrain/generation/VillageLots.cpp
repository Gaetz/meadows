#include "engine/terrain/generation/VillageLots.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"

namespace render::terraingen {

namespace {

// The village's fabric, hand-tuned.
constexpr f32 kAspect = 1.2f;       // the footprint's, as Settlements.cpp cuts it
constexpr f32 kStreetHalf = 2.6f;   // a lane's half-width, façade to centre
constexpr f32 kSpineFront = 3.6f;   // the main street's, wider
constexpr f32 kMouth = 14.0f;       // m of a lane kept open where it leaves the main street
constexpr f32 kLotGap = 1.2f;       // the least alley between two buildings
constexpr f32 kLevelTolerance = 0.35f;
constexpr f32 kSampleStep = 2.0f;
constexpr f32 kLaneGiveUp = 26.0f; // m of a lane with no room: it ends there
constexpr f32 kHeartClear = 7.0f; // the place kept open at the village's heart
// A hamlet: a few houses along its way or round a yard, its ways
// trodden by few.
constexpr f32 kHamletMouth = 5.0f;
constexpr f32 kHamletHeartClear = 4.5f;
constexpr f32 kHamletPresence = 0.55f;
constexpr f32 kHamletLives = 0.25f; // of the hamlets, each on its own draw
constexpr f32 kHamletYard = 0.5f;   // of the hamlets stand round a yard
constexpr f32 kYardRadius = 6.5f;
constexpr u32 kSaltState = 0x0b17d001u;
constexpr u32 kSaltLot = 0x0b17d002u;

f32 roll01(u32 h, u32 k) {
    return static_cast<f32>(core::hashU32(h + k * 0x9e3779b9u)) *
           (1.0f / 4294967295.0f);
}

// A line houses stand along, walked outward from its first point.
struct Line {
    vector<Vec2> points;
    vector<f32> along; // arc length at each point
    f32 reach { 0.0f }; // how far along it the houses got
    bool street { false };

    f32 length() const { return along.empty() ? 0.0f : along.back(); }

    void close() {
        along.assign(points.size(), 0.0f);
        for (size_t i = 1; i < points.size(); ++i) {
            along[i] = along[i - 1] + glm::distance(points[i - 1], points[i]);
        }
    }

    void at(f32 s, Vec2& point, Vec2& tangent) const {
        size_t i = 1;
        while (i + 1 < points.size() && along[i] < s) {
            ++i;
        }
        const f32 span = glm::max(along[i] - along[i - 1], 1.0e-4f);
        const f32 t = glm::clamp((s - along[i - 1]) / span, 0.0f, 1.0f);
        point = glm::mix(points[i - 1], points[i], t);
        // The tangent over a few points: a kink of the route does not
        // turn a house.
        const size_t a = i >= 3 ? i - 3 : 0;
        const size_t b = glm::min(i + 2, points.size() - 1);
        const Vec2 d = points[b] - points[a];
        const f32 len = glm::length(d);
        tangent = len > 1.0e-4f ? d / len : Vec2 { 1.0f, 0.0f };
    }
};

struct Lane {
    u32 line { 0 };
    f32 side { 1.0f };
    f32 offset { kStreetHalf }; // centre line to the lots' fronts
};

// A lot's rectangle on the ground.
struct Rect {
    Vec2 centre;
    Vec2 ex, ez; // the building's x and z axes, in world (x, z)
    f32 hx, hz;
};

Rect rectOf(const BuildingLot& lot, f32 grow) {
    Rect r;
    r.ex = { dmath::cos(lot.yaw), -dmath::sin(lot.yaw) };
    r.ez = { dmath::sin(lot.yaw), dmath::cos(lot.yaw) };
    r.hx = 0.5f * (lot.box.maxX - lot.box.minX) + grow;
    r.hz = 0.5f * (lot.box.front + lot.box.back) + grow;
    r.centre = Vec2 { lot.position.x, lot.position.z } +
               r.ex * (0.5f * (lot.box.minX + lot.box.maxX)) +
               r.ez * (0.5f * (lot.box.back - lot.box.front));
    return r;
}

bool overlap(const Rect& a, const Rect& b) {
    const Vec2 d = b.centre - a.centre;
    for (const Vec2& axis : { a.ex, a.ez, b.ex, b.ez }) {
        const f32 ra = a.hx * std::abs(glm::dot(a.ex, axis)) +
                       a.hz * std::abs(glm::dot(a.ez, axis));
        const f32 rb = b.hx * std::abs(glm::dot(b.ex, axis)) +
                       b.hz * std::abs(glm::dot(b.ez, axis));
        if (std::abs(glm::dot(d, axis)) > ra + rb) {
            return false;
        }
    }
    return true;
}

// The lot lies whole on one terrace: level ground under every part of
// it, so no bank, no ramp and no skirt.
bool onOneTerrace(const Village& v, BuildingLot& lot) {
    const i32 terrace = villageTerraceAt(v, lot.position.x, lot.position.z);
    if (terrace < 0) {
        return false;
    }
    const f32 level = v.level[terrace];
    const Vec2 ex { dmath::cos(lot.yaw), -dmath::sin(lot.yaw) };
    const Vec2 ez { dmath::sin(lot.yaw), dmath::cos(lot.yaw) };
    const f32 x0 = lot.box.minX - 1.0f, x1 = lot.box.maxX + 1.0f;
    const f32 z0 = -lot.box.front - 1.5f, z1 = lot.box.back + 1.0f;
    const i32 nx = glm::max(2, static_cast<i32>(std::ceil((x1 - x0) / 4.0f)));
    const i32 nz = glm::max(2, static_cast<i32>(std::ceil((z1 - z0) / 4.0f)));
    f32 lowest = level;
    for (i32 j = 0; j <= nz; ++j) {
        for (i32 i = 0; i <= nx; ++i) {
            const Vec2 p = Vec2 { lot.position.x, lot.position.z } +
                           ex * glm::mix(x0, x1, static_cast<f32>(i) /
                                                     static_cast<f32>(nx)) +
                           ez * glm::mix(z0, z1, static_cast<f32>(j) /
                                                     static_cast<f32>(nz));
            f32 weight = 0.0f;
            const f32 ground = villageGroundAt(v, p.x, p.y, weight);
            if (weight < 0.999f || std::abs(ground - level) > kLevelTolerance) {
                return false;
            }
            lowest = glm::min(lowest, ground);
        }
    }
    lot.terrace = static_cast<u32>(terrace);
    lot.position.y = lowest;
    return true;
}

// No path under the lot: `clear` is kept between a centre line and the
// lot's sides and back, the path's own half-width in front of it.
bool offThePaths(const BuildingLot& lot, const vector<Vec2>& trodden,
                 f32 pathHalf) {
    const Vec2 ex { dmath::cos(lot.yaw), -dmath::sin(lot.yaw) };
    const Vec2 ez { dmath::sin(lot.yaw), dmath::cos(lot.yaw) };
    const f32 clear = pathHalf + 0.8f;
    for (const Vec2& q : trodden) {
        const Vec2 d = q - Vec2 { lot.position.x, lot.position.z };
        const f32 lx = glm::dot(d, ex);
        const f32 lz = glm::dot(d, ez);
        if (lx > lot.box.minX - clear && lx < lot.box.maxX + clear &&
            lz > -lot.box.front - pathHalf && lz < lot.box.back + clear) {
            return false;
        }
    }
    return true;
}

// The world point the village reads as (u, v) of its own frame.
Vec2 fromLocal(const Village& v, f32 u, f32 across) {
    const Vec2 axis { dmath::cos(v.theta), dmath::sin(v.theta) };
    const Vec2 cross { -axis.y, axis.x };
    Vec2 p = Vec2 { v.x, v.z } + axis * u + cross * across;
    for (u32 pass = 0; pass < 3; ++pass) {
        const Vec2 local = villageLocalAt(v, p.x, p.y);
        p -= axis * (local.x - u) + cross * (local.y - across);
    }
    return p;
}

void densify(const Vec2& a, const Vec2& b, vector<Vec2>& out) {
    const i32 steps =
        glm::max(1, static_cast<i32>(std::ceil(glm::distance(a, b) / kSampleStep)));
    for (i32 i = 0; i < steps; ++i) {
        out.push_back(glm::mix(a, b, static_cast<f32>(i) / static_cast<f32>(steps)));
    }
}

// One kind of a role, by the kinds' frequencies; -1 when the role has none.
i32 drawKind(const vector<LotKind>& kinds, LotRole role, f32 roll, i32 avoid) {
    f32 total = 0.0f;
    for (size_t i = 0; i < kinds.size(); ++i) {
        if (kinds[i].role == role && static_cast<i32>(i) != avoid) {
            total += glm::max(kinds[i].frequency, 0.0f);
        }
    }
    if (total <= 0.0f) {
        return -1;
    }
    f32 at = roll * total;
    i32 last = -1;
    for (size_t i = 0; i < kinds.size(); ++i) {
        if (kinds[i].role == role && static_cast<i32>(i) != avoid &&
            kinds[i].frequency > 0.0f) {
            last = static_cast<i32>(i);
            at -= kinds[i].frequency;
            if (at <= 0.0f) {
                break;
            }
        }
    }
    return last;
}

} // namespace

vector<VillageState> villageStates(const vector<Village>& villages) {
    vector<VillageState> states(villages.size());
    // The villages draw who is lived in among themselves.
    vector<u32> order;
    for (u32 i = 0; i < villages.size(); ++i) {
        if (!villages[i].hamlet) {
            order.push_back(i);
        }
    }
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        const u32 ha = core::hashU32(villages[a].hash ^ kSaltState);
        const u32 hb = core::hashU32(villages[b].hash ^ kSaltState);
        return ha < hb || (ha == hb && a < b);
    });
    const size_t lived = order.empty() ? 0 : (order.size() >= 6 ? 2 : 1);
    for (size_t rank = 0; rank < order.size(); ++rank) {
        const Village& v = villages[order[rank]];
        VillageState& state = states[order[rank]];
        const u32 h = v.hash ^ kSaltState;
        state.inhabited = rank < lived;
        state.decay =
            state.inhabited ? 0.0f : glm::mix(0.22f, 0.95f, roll01(h, 1));
        state.age = glm::mix(0.45f, 0.9f, roll01(h, 2));
    }
    // A hamlet draws its own fate: what emptied the country struck
    // each place on its own.
    for (size_t i = 0; i < villages.size(); ++i) {
        const Village& v = villages[i];
        if (!v.hamlet) {
            continue;
        }
        VillageState& state = states[i];
        const u32 h = v.hash ^ kSaltState;
        state.inhabited = roll01(h, 0) < kHamletLives;
        state.decay =
            state.inhabited ? 0.0f : glm::mix(0.22f, 0.95f, roll01(h, 1));
        state.age = glm::mix(0.45f, 0.9f, roll01(h, 2));
    }
    return states;
}

VillagePlan placeBuildings(const vector<Village>& villages,
                           const vector<MapPath>& paths,
                           const vector<LotKind>& kinds, const LotBoxFn& boxOf,
                           f32 pathHalfWidth) {
    VillagePlan plan;
    const vector<VillageState> states = villageStates(villages);
    for (u32 index = 0; index < villages.size(); ++index) {
        const Village& v = villages[index];
        const VillageState& state = states[index];
        // A hamlet's houses stand along its way, or all round a yard.
        const bool yard = v.hamlet && roll01(v.hash ^ kSaltLot, 6) < kHamletYard;
        const f32 mouth = v.hamlet ? kHamletMouth : kMouth;
        const f32 heartClear =
            yard ? kYardRadius : v.hamlet ? kHamletHeartClear : kHeartClear;
        const size_t firstRun = plan.streets.size();
        const u32 h = v.hash ^ kSaltLot;
        const Vec2 heart { v.x, v.z };

        // The kinds this village is made of: one dwelling above all, a
        // second one, a farm and an outbuilding.
        const i32 house = drawKind(kinds, LotRole::Dwelling, roll01(h, 1), -1);
        if (house < 0) {
            continue;
        }
        i32 second = drawKind(kinds, LotRole::Dwelling, roll01(h, 2), house);
        i32 farm = drawKind(kinds, LotRole::Farm, roll01(h, 3), -1);
        i32 outbuilding = drawKind(kinds, LotRole::Outbuilding, roll01(h, 4), -1);
        second = second < 0 ? house : second;
        farm = farm < 0 ? house : farm;
        outbuilding = outbuilding < 0 ? house : outbuilding;

        // The village's ways (docs/BATI.md): the main street climbs
        // through the terraces and through the heart; a lane leaves it
        // along each terrace; a path from the country comes in on the
        // terrace it meets and follows that terrace's lane to the main
        // street. Houses line the main street first, then the lanes,
        // the nearest to the heart first.
        vector<Vec2> trodden;
        vector<Line> lines;
        vector<Lane> lanes;
        const VillageSpine spine = villageSpine(v);
        for (const f32 way : { 1.0f, -1.0f }) {
            Line line;
            const i32 steps = glm::max(2, static_cast<i32>(spine.half / kSampleStep));
            for (i32 i = 0; i <= steps; ++i) {
                const f32 t = way * spine.half * static_cast<f32>(i) /
                              static_cast<f32>(steps);
                line.points.push_back(
                    fromLocal(v, spine.dir.x * t, spine.dir.y * t));
            }
            line.close();
            line.reach = line.length(); // the main street is trodden whole
            trodden.insert(trodden.end(), line.points.begin(), line.points.end());
            const u32 id = static_cast<u32>(lines.size());
            lines.push_back(std::move(line));
            for (const f32 side : { 1.0f, -1.0f }) {
                lanes.push_back({ id, side,
                                  kSpineFront +
                                      1.2f * roll01(h, 50 + id * 2 +
                                                           (side > 0.0f ? 1 : 0)) });
            }
        }
        for (i32 k = 0; k < 12; ++k) {
            const f32 a = core::kTau * static_cast<f32>(k) / 12.0f;
            trodden.push_back(heart + Vec2 { dmath::cos(a), dmath::sin(a) } *
                                          (heartClear - pathHalfWidth));
        }

        // The lanes: each terrace's, two lines walked outward from where
        // it leaves the main street — across the slope on a stair, round
        // the ring on a mound (whose top is the place: no lane).
        const size_t firstStreet = lines.size();
        struct Street {
            f32 toHeart { 0.0f };
            u32 terrace { 0 };
            Line halves[2];
        };
        vector<Street> streets;
        const f32 levels = static_cast<f32>(v.levels);
        if (v.mound) {
            const f32 from = dmath::atan2(spine.dir.y / kAspect, spine.dir.x);
            for (u32 k = 0; k + 1 < v.levels; ++k) {
                const f32 ring =
                    1.0f - (static_cast<f32>(k) + villageLaneAt(v)) / levels;
                Street street;
                street.toHeart = ring * v.radius;
                street.terrace = k;
                const i32 steps = glm::max(
                    6, static_cast<i32>(core::kPi * ring * v.radius / kSampleStep));
                for (u32 half = 0; half < 2; ++half) {
                    for (i32 i = 0; i <= steps; ++i) {
                        const f32 a = from + (half == 0 ? 1.0f : -1.0f) * core::kPi *
                                                 static_cast<f32>(i) /
                                                 static_cast<f32>(steps);
                        street.halves[half].points.push_back(fromLocal(
                            v, ring * v.radius * dmath::cos(a),
                            ring * kAspect * v.radius * dmath::sin(a)));
                    }
                }
                streets.push_back(std::move(street));
            }
        } else {
            const f32 depth = 2.0f * v.radius / levels;
            for (u32 k = 0; k < v.levels; ++k) {
                const f32 u =
                    -v.radius + (static_cast<f32>(k) + villageLaneAt(v)) * depth;
                const f32 from = u * spine.dir.y / spine.dir.x;
                const f32 half =
                    kAspect * v.radius *
                        std::sqrt(glm::max(
                            1.0f - (u / v.radius) * (u / v.radius), 0.0f)) -
                    4.0f;
                Street street;
                street.toHeart = std::abs(u);
                street.terrace = k;
                for (u32 side = 0; side < 2; ++side) {
                    const f32 way = side == 0 ? 1.0f : -1.0f;
                    const i32 steps =
                        static_cast<i32>((half - way * from) / kSampleStep);
                    for (i32 s = 0; s <= steps; ++s) {
                        street.halves[side].points.push_back(fromLocal(
                            v, u, from + way * kSampleStep * static_cast<f32>(s)));
                    }
                }
                if (street.halves[0].points.size() >= 3 ||
                    street.halves[1].points.size() >= 3) {
                    streets.push_back(std::move(street));
                }
            }
        }
        std::stable_sort(streets.begin(), streets.end(),
                         [](const Street& a, const Street& b) {
                             return a.toHeart < b.toHeart;
                         });
        vector<u32> terraceOfLine(lines.size(), 0xffffffffu);
        for (Street& street : streets) {
            for (u32 half = 0; half < 2; ++half) {
                Line& line = street.halves[half];
                if (line.points.size() < 3) {
                    const Vec2 only =
                        line.points.empty() ? heart : line.points.front();
                    line.points.assign(3, only);
                }
                line.close();
                line.street = true;
                // Its mouth on the main street stays open.
                for (size_t i = 0; i < line.points.size() && line.along[i] < mouth;
                     ++i) {
                    trodden.push_back(line.points[i]);
                }
                const u32 id = static_cast<u32>(lines.size());
                lines.push_back(std::move(line));
                terraceOfLine.push_back(street.terrace);
                // A ring's first half turns with the inside on its left.
                const f32 outer = half == 0 ? -1.0f : 1.0f;
                lanes.push_back({ id, outer, kStreetHalf });
                lanes.push_back({ id, -outer, kStreetHalf });
            }
        }

        // The paths from the country: each one's last stretch before the
        // terraces, then a few steps onto the lane of the terrace it
        // meets, trodden from there to the main street.
        for (const MapPath& path : paths) {
            const bool arrives = path.end == PathEnd::Settlement && path.to == index;
            if (path.from != index && !arrives) {
                continue;
            }
            const size_t count = path.points.size();
            const auto pointAt = [&](size_t k) {
                const Vec3& p = path.points[path.from == index ? k : count - 1 - k];
                return Vec2 { p.x, p.z };
            };
            size_t inside = 0; // the last point on a terrace, from the heart
            while (inside + 1 < count &&
                   villageTerraceAt(v, pointAt(inside + 1).x,
                                    pointAt(inside + 1).y) >= 0) {
                ++inside;
            }
            size_t skirt = inside; // the last point the village's ground reaches
            for (; skirt + 1 < count; ++skirt) {
                f32 weight = 0.0f;
                villageGroundAt(v, pointAt(skirt + 1).x, pointAt(skirt + 1).y,
                                weight);
                if (weight <= 0.0f) {
                    break;
                }
            }
            const Vec2 entry = pointAt(inside);
            const i32 terrace = villageTerraceAt(v, entry.x, entry.y);
            // The nearest point of that terrace's lane (the main street
            // where it has none).
            size_t bestLine = 0, bestPoint = 0;
            f32 best = 1.0e30f;
            for (size_t l = 0; l < lines.size(); ++l) {
                if (l >= firstStreet &&
                    terraceOfLine[l] != static_cast<u32>(glm::max(terrace, 0))) {
                    continue;
                }
                for (size_t i = 0; i < lines[l].points.size(); ++i) {
                    const f32 d = glm::distance(lines[l].points[i], entry);
                    // A lane is worth a detour over the main street's end.
                    const f32 cost = l >= firstStreet ? d : d + 12.0f;
                    if (cost < best) {
                        best = cost;
                        bestLine = l;
                        bestPoint = i;
                    }
                }
            }
            Line& joined = lines[bestLine];
            joined.reach = glm::max(joined.reach, joined.along[bestPoint]);
            // The link starts well out on the country path, over that
            // path's own fading end, and fades nowhere: it is a junction
            // at both ends.
            PathRun link;
            link.fadeStart = link.fadeEnd = false;
            for (size_t k = glm::min(skirt + 5, count - 1) + 1; k-- > inside;) {
                link.points.push_back(pointAt(k));
            }
            if (!link.points.empty()) {
                link.points.pop_back(); // densify starts on the entry again
            }
            densify(entry, joined.points[bestPoint], link.points);
            // No house on the way in; the lane it then follows to the
            // main street keeps its own.
            trodden.insert(trodden.end(), link.points.begin(), link.points.end());
            for (size_t i = bestPoint + 1; i-- > 0;) {
                link.points.push_back(joined.points[i]);
            }
            if (link.points.size() >= 3) {
                plan.streets.push_back(std::move(link));
            }
        }

        // How many buildings the village holds, by its size.
        const f32 scale = (v.radius / 58.0f) * (v.radius / 58.0f);
        const u32 cap = static_cast<u32>(std::lround(
            v.hamlet ? glm::mix(2.0f, 5.0f, roll01(h, 5))
                     : glm::mix(10.0f, 20.0f, roll01(h, 5)) * scale));
        const size_t first = plan.lots.size();
        vector<Rect> taken;
        u32 drawn = 0;
        for (size_t l = 0;
             !yard && l < lanes.size() && plan.lots.size() - first < cap; ++l) {
            const Lane& lane = lanes[l];
            Line& line = lines[lane.line];
            const u32 left = cap - static_cast<u32>(plan.lots.size() - first);
            const u32 laneCap = glm::max(
                1u, static_cast<u32>(std::ceil(
                        1.6f * static_cast<f32>(left) /
                        static_cast<f32>(lanes.size() - l))));
            u32 onLane = 0;
            f32 s = 1.0f + 5.0f * roll01(h, 100 + static_cast<u32>(l));
            bool pending = false;
            u32 misses = 0;
            f32 lastEnd = s;
            BuildingLot lot;
            while (s < line.length() && onLane < laneCap) {
                Vec2 here, tangent;
                if (!pending) {
                    const u32 lh = core::hashU32(h ^ (++drawn * 0x85ebca6bu));
                    line.at(s, here, tangent);
                    const f32 far = glm::clamp(
                        glm::distance(here, heart) / v.radius, 0.0f, 1.0f);
                    const f32 r = roll01(lh, 1);
                    // A hamlet is farms first.
                    const f32 pFarm =
                        v.hamlet ? 0.4f : glm::mix(0.03f, 0.3f, far);
                    lot = {};
                    lot.village = index;
                    lot.kind = static_cast<u32>(
                        r < pFarm ? farm
                                  : r < pFarm + 0.14f ? outbuilding
                                                      : r < pFarm + 0.36f ? second
                                                                          : house);
                    lot.seed = lh;
                    lot.box = boxOf(lot.kind, lot.seed);
                    lot.age = glm::clamp(
                        state.age + (roll01(lh, 2) - 0.5f) * 0.2f, 0.2f, 1.0f);
                    lot.ruin = state.inhabited
                                   ? (roll01(lh, 3) < 0.12f
                                          ? glm::mix(0.35f, 0.9f, roll01(lh, 4))
                                          : 0.0f)
                                   : glm::clamp(state.decay +
                                                    (roll01(lh, 3) - 0.5f) * 0.5f,
                                                0.05f, 1.0f);
                    pending = true;
                    misses = 0;
                }
                const f32 span = lot.box.maxX - lot.box.minX;
                if (s + span > line.length()) {
                    break;
                }
                line.at(s + 0.5f * span, here, tangent);
                const Vec2 normal =
                    Vec2 { -tangent.y, tangent.x } * lane.side;
                lot.yaw = dmath::atan2(normal.x, normal.y) +
                          glm::radians(5.0f) * (roll01(lot.seed, 5) * 2.0f - 1.0f);
                const Vec2 ex { dmath::cos(lot.yaw), -dmath::sin(lot.yaw) };
                const Vec2 at =
                    here + normal * (lane.offset + lot.box.front +
                                     1.2f * roll01(lot.seed, 6)) -
                    ex * (0.5f * (lot.box.minX + lot.box.maxX));
                lot.position = { at.x, 0.0f, at.y };
                bool free = onOneTerrace(v, lot) &&
                            offThePaths(lot, trodden, pathHalfWidth);
                if (free) {
                    const Rect rect = rectOf(lot, 0.5f * kLotGap);
                    for (const Rect& other : taken) {
                        if (overlap(rect, other)) {
                            free = false;
                            break;
                        }
                    }
                    if (free) {
                        taken.push_back(rect);
                    }
                }
                if (!free) {
                    s += 2.5f;
                    if (s - lastEnd > kLaneGiveUp) {
                        break;
                    }
                    if (++misses >= 8) {
                        pending = false; // another building may fit here
                    }
                    continue;
                }
                plan.lots.push_back(lot);
                ++onLane;
                pending = false;
                line.reach = glm::max(line.reach, s + span + 3.0f);
                lastEnd = s + span;
                // The next one a narrow alley on, or past a garden.
                s += span + (roll01(lot.seed, 7) < 0.2f
                                 ? glm::mix(5.0f, 11.0f, roll01(lot.seed, 8))
                                 : glm::mix(1.5f, 4.0f, roll01(lot.seed, 8)));
            }
        }

        // A hamlet's replat is too small for rows to fill it: what its
        // way left unbuilt — everything, round a yard — stands about the
        // heart and faces it, the nearest free ground first.
        if (v.hamlet) {
            constexpr f32 kRingStep = 2.5f;
            constexpr u32 kAround = 14;
            u32 ring = 0;
            for (f32 r = heartClear + 1.5f;
                 r < 1.3f * v.radius && plan.lots.size() - first < cap;
                 r += kRingStep, ++ring) {
                for (u32 k = 0; k < kAround && plan.lots.size() - first < cap;
                     ++k) {
                    const f32 a = core::kTau *
                                  (static_cast<f32>(k) + roll01(h, 300 + ring)) /
                                  static_cast<f32>(kAround);
                    const Vec2 normal { dmath::cos(a), dmath::sin(a) };
                    const u32 lh = core::hashU32(h ^ (++drawn * 0x85ebca6bu));
                    const f32 roll = roll01(lh, 1);
                    // The kind drawn, then the smaller ones it may give
                    // way to.
                    const i32 wanted =
                        roll < 0.4f ? farm : roll < 0.6f ? outbuilding : house;
                    for (const i32 kind : { wanted, house, second, outbuilding }) {
                        BuildingLot lot;
                        lot.village = index;
                        lot.kind = static_cast<u32>(kind);
                        lot.seed = lh;
                        lot.box = boxOf(lot.kind, lot.seed);
                        lot.age = glm::clamp(
                            state.age + (roll01(lh, 2) - 0.5f) * 0.2f, 0.2f, 1.0f);
                        lot.ruin = state.inhabited
                                       ? (roll01(lh, 3) < 0.12f
                                              ? glm::mix(0.35f, 0.9f, roll01(lh, 4))
                                              : 0.0f)
                                       : glm::clamp(state.decay +
                                                        (roll01(lh, 3) - 0.5f) * 0.5f,
                                                    0.05f, 1.0f);
                        lot.yaw = dmath::atan2(normal.x, normal.y) +
                                  glm::radians(12.0f) *
                                      (roll01(lot.seed, 5) * 2.0f - 1.0f);
                        const Vec2 ex { dmath::cos(lot.yaw), -dmath::sin(lot.yaw) };
                        const Vec2 at = heart + normal * (r + lot.box.front) -
                                        ex * (0.5f * (lot.box.minX + lot.box.maxX));
                        lot.position = { at.x, 0.0f, at.y };
                        if (!onOneTerrace(v, lot) ||
                            !offThePaths(lot, trodden, pathHalfWidth)) {
                            continue;
                        }
                        const Rect rect = rectOf(lot, 0.5f * kLotGap);
                        bool free = true;
                        for (const Rect& other : taken) {
                            free = free && !overlap(rect, other);
                        }
                        if (free) {
                            taken.push_back(rect);
                            plan.lots.push_back(lot);
                            break;
                        }
                    }
                }
            }
        }

        // The main street whole, heart outward both ways in one run; the
        // lanes as far as they carry houses or lead a path in.
        {
            PathRun run;
            for (size_t k = lines[1].points.size(); k-- > 0;) {
                run.points.push_back(lines[1].points[k]);
            }
            for (size_t k = 1; k < lines[0].points.size(); ++k) {
                run.points.push_back(lines[0].points[k]);
            }
            plan.streets.push_back(std::move(run));
        }
        for (size_t i = firstStreet; i + 1 < lines.size(); i += 2) {
            PathRun run;
            for (u32 half = 0; half < 2; ++half) {
                const Line& line = lines[i + half];
                size_t end = 0;
                while (end + 1 < line.points.size() &&
                       line.along[end] < line.reach) {
                    ++end;
                }
                if (line.reach <= 0.0f) {
                    end = 0;
                }
                // A half no house stands on leaves the run starting on
                // the main street: a junction, not an end.
                if (end == 0) {
                    (half == 0 ? run.fadeStart : run.fadeEnd) = false;
                }
                if (half == 0) {
                    for (size_t k = end + 1; k-- > 0;) {
                        run.points.push_back(line.points[k]);
                    }
                } else {
                    for (size_t k = 1; k <= end; ++k) {
                        run.points.push_back(line.points[k]);
                    }
                }
            }
            if (run.points.size() >= 6) {
                plan.streets.push_back(std::move(run));
            }
        }
        if (yard) {
            // The yard's beaten ground: a ring the doors open on.
            PathRun ring;
            ring.fadeStart = ring.fadeEnd = false;
            constexpr i32 kSteps = 20;
            for (i32 k = 0; k <= kSteps; ++k) {
                const f32 a = core::kTau * static_cast<f32>(k) /
                              static_cast<f32>(kSteps);
                ring.points.push_back(heart + Vec2 { dmath::cos(a), dmath::sin(a) } *
                                                  (0.55f * kYardRadius));
            }
            plan.streets.push_back(std::move(ring));
        }
        if (v.hamlet) {
            for (size_t k = firstRun; k < plan.streets.size(); ++k) {
                plan.streets[k].presence = kHamletPresence;
            }
        }
    }
    return plan;
}

} // namespace render::terraingen
