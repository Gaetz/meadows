#pragma once

// The settlement generator's internals, shared by its five files —
// Settlements.cpp (villages: shape and placement), RouteField.cpp (the
// cost field and the router), PathTrace.cpp (a route's line and long
// profile), PathNetwork.cpp (the network of paths and the hamlets) and
// PathCarve.cpp (the benches cut into the ground) — and by their tests.
// Not a public interface: Settlements.hpp is.

#include <atomic>
#include <unordered_map>
#include <utility>

#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/Settlements.hpp"

namespace render::terraingen::pathing {

// ---- Villages (Settlements.cpp) -------------------------------------

inline f32 ss(f32 lo, f32 hi, f32 x) { return noise::smoothstep01(lo, hi, x); }

// Meters from every cell to the nearest set cell (3-4 chamfer).
vector<f32> distanceTo(const vector<u8>& mask, u32 n, f32 step);

// The sites of one tier, on the survey of the window: the villages, or
// the hamlets still to place among `settled` (the villages and the
// hamlets already standing, `standing` of them hamlets), `paths` and
// the `barred` sites (out of reach, with their close neighbours).
vector<Village> placeSites(const GridSpec& window, const vector<f32>& ground,
                           const HydrologyResult& hydro, f32 seaLevel,
                           f32 minX, f32 minZ, f32 size,
                           const FinalizeParams& params, u32 seed,
                           bool hamlets, const vector<Village>& settled,
                           u32 standing, const vector<MapPath>& paths,
                           const vector<Vec2>& barred);

// ---- The router (RouteField.cpp) ------------------------------------

inline constexpr f32 kRouteTexel = 8.0f;
// Who walks the route: the grade held, the share of it that triples the
// excess price, the meters of walk a radian of turn costs, the meters
// of route its grade is read over (> 0), the meters of walk a full turn
// back costs (FinalizeParams: path* for a chemin's cart, sentier* for a
// walker, route* for both). `steepMax` and `cutMax` are its bench's:
// the steepest its profile climbs and the bound of its cut and fill.
struct Walker {
    f32 gradeMax;
    f32 overGrade;
    f32 turnCost;
    f32 baseline;
    f32 hairpinCost;
    f32 steepMax;
    f32 cutMax;
};
// The least grade a route holds, whatever the tuning: a walker held to
// the flat finds no way up any slope.
inline constexpr f32 kGradeFloor = 0.02f;
inline Walker walkerOf(PathTier tier, const FinalizeParams& params) {
    const bool sentier = tier == PathTier::Sentier;
    const BenchSpec bench = benchOf(tier, params);
    return { glm::max(sentier ? params.sentierGradeMax : params.pathGradeMax,
                      kGradeFloor),
             sentier ? params.sentierOverGrade : params.pathOverGrade,
             sentier ? params.sentierTurnCost : params.pathTurnCost,
             glm::max(params.routeGradeBaseline, 1.0f),
             params.routeHairpinCost,
             bench.steepMax,
             bench.cutMax };
}
// The water of a route cell, ranked from the driest: a stamp keeps the
// higher class over a cell (a rivière over a brook's band, a lake over
// any course), and a fleuve is entered from any lesser water.
enum class WaterClass : u8 { Dry, Brook, Riviere, Fleuve, Still };
// The class of a course of hydrology tier `tier` (0 brook, 1 rivière,
// 2 and over fleuve).
constexpr WaterClass waterOfTier(u32 tier) {
    return tier == 0 ? WaterClass::Brook
                     : tier == 1 ? WaterClass::Riviere : WaterClass::Fleuve;
}
// Whether a path has no bench there: a rivière, a fleuve or a lake (the
// water pass owns that ground; a brook is forded on the bench).
constexpr bool unbenched(WaterClass w) {
    return w == WaterClass::Riviere || w == WaterClass::Fleuve ||
           w == WaterClass::Still;
}

// The window at the route texel: its ground (and the same ground
// smoothed over 24 m, what the grade of a step is read on — the path
// is benched, it does not follow every bump), its water by class, its
// fords.
struct RouteField {
    // The deepest a profile cuts to stay walkable
    // (FinalizeParams::steepCutMax).
    f32 steepCutMax { 0.0f };
    // Raised: every route asked from here on is "none found" (what a
    // link out of reach already is), so a cancelled bake unwinds
    // through the ordinary paths; its result is discarded.
    const std::atomic<bool>* cancel { nullptr };
    u32 n { 0 };
    f32 step { 0.0f };
    f32 originX { 0.0f };
    f32 originZ { 0.0f };
    vector<f32> h;
    vector<f32> smooth;
    // Per cell, whether the smoothed ground stands steeper than
    // kCliffSlope there (the border cells: never).
    vector<u8> cliff;
    vector<WaterClass> water;
    vector<u8> ford;
    // The fleuves' ford sites (x, the water's level, z) and, per cell,
    // the site whose ford it is + 1 (0 = none).
    vector<Vec3> fleuveFords;
    vector<u16> fleuveFord;
    // The water's level over a wet cell (the lowest of the courses and
    // lakes that cover it; over 1e29 = dry).
    vector<f32> surface;
    // The brooks' courses, segment by segment, and per cell the segment
    // nearest to it + 1 (0 = none).
    struct BrookSegment {
        Vec2 a { 0.0f }, b { 0.0f };
        f32 surfaceA { 0.0f }, surfaceB { 0.0f };
        f32 halfA { 0.0f }, halfB { 0.0f };
    };
    // The ground a profile is surveyed on (null = the window's), and
    // the lowest and the highest of it over each cell (empty without):
    // `h` is one point of it per cell — a ledge between two cells is
    // not in it.
    const GroundRead* fine { nullptr };
    vector<f32> low, high;
    // The map rect: the band of its lines (kMapLineBand) keeps its
    // ground, a path's point there is held on it.
    f32 rectX { 0.0f }, rectZ { 0.0f }, rectSize { 0.0f };
    bool inLineBand(f32 wx, f32 wz) const {
        return glm::min(glm::min(wx - rectX, rectX + rectSize - wx),
                        glm::min(wz - rectZ, rectZ + rectSize - wz)) <
               kMapLineBand;
    }
    vector<BrookSegment> brooks;
    vector<u32> brook;
    // Whether (wx, wz) stands in a brook's ford — inside its ribbon, or
    // within kBrookFordHalf of its line, so that a line crossing it has
    // a point there — and the water's level there.
    static constexpr f32 kBrookFordHalf = 5.0f;
    bool brookAt(f32 wx, f32 wz, f32& level) const {
        const u32 near = brooks.empty() ? 0u : brook[cellAt(wx, wz)];
        if (near == 0) {
            return false;
        }
        constexpr u32 kAround = 3; // the segments either side along the course
        const u32 first = near - 1 > kAround ? near - 1 - kAround : 0u;
        const u32 last =
            glm::min(static_cast<u32>(brooks.size()) - 1, near - 1 + kAround);
        bool found = false;
        f32 nearest = 1.0e30f;
        for (u32 k = first; k <= last; ++k) {
            const BrookSegment& seg = brooks[k];
            const Vec2 along = seg.b - seg.a;
            const f32 len2 = glm::dot(along, along);
            const f32 t = len2 > 0.0f
                              ? glm::clamp(glm::dot(Vec2 { wx, wz } - seg.a, along) /
                                               len2,
                                           0.0f, 1.0f)
                              : 0.0f;
            const f32 d = glm::distance(Vec2 { wx, wz }, seg.a + along * t);
            if (d < nearest &&
                d <= glm::max(glm::mix(seg.halfA, seg.halfB, t), kBrookFordHalf)) {
                nearest = d;
                level = glm::mix(seg.surfaceA, seg.surfaceB, t);
                found = true;
            }
        }
        return found;
    }
    f32 x(u32 c) const { return originX + static_cast<f32>(c) * step; }
    f32 z(u32 r) const { return originZ + static_cast<f32>(r) * step; }
    u32 cellAt(f32 wx, f32 wz) const {
        const u32 c = static_cast<u32>(glm::clamp(
            static_cast<i32>(std::lround((wx - originX) / step)), 0,
            static_cast<i32>(n) - 1));
        const u32 r = static_cast<u32>(glm::clamp(
            static_cast<i32>(std::lround((wz - originZ) / step)), 0,
            static_cast<i32>(n) - 1));
        return r * n + c;
    }
};

RouteField routeField(const GridSpec& window, const vector<f32>& ground,
                      const HydrologyResult& hydro, f32 seaLevel, f32 minX,
                      f32 minZ, f32 size, const FinalizeParams& params);

// Reads the fine ground over the field's cells inside the rect.
void surveyFine(RouteField& f, const GroundRead& fine, f32 minX, f32 minZ,
                f32 size);

// The paths already laid, per route cell: the path whose line holds the
// cell (kNoPath = none) and the point of its line there. A move between
// two cells of one path whose points follow one another walks that
// path, at `cost` meters of flat walk per meter
// (FinalizeParams::pathLaidCost).
inline constexpr u32 kNoPath = 0xffffffffu;
struct Laid {
    // The points a move may skip along a laid line (a knight move is
    // two route texels and a bit; the line is smoothed).
    static constexpr u32 kFollow = 4;
    f32 cost { 1.0f };
    vector<u32> path;
    vector<u32> point;
    bool walks(u32 from, u32 to) const {
        return path[from] != kNoPath && path[from] == path[to] &&
               (point[from] > point[to] ? point[from] - point[to]
                                        : point[to] - point[from]) <= kFollow;
    }
};

// Where a route ends: the cells within `radius` of a point (a link
// between two villages), or the cells a map of meters to the goal marks
// at 0 or less (a hamlet's way to the network; per route cell).
struct RouteGoal {
    enum class Kind : u8 { Disk, Map };
    Kind kind { Kind::Disk };
    Vec2 at { 0.0f };
    f32 radius { 0.0f };
    const vector<f32>* map { nullptr };
    static RouteGoal disk(Vec2 at, f32 radius) { return { Kind::Disk, at, radius, nullptr }; }
    static RouteGoal ofMap(const vector<f32>& map) { return { Kind::Map, Vec2 { 0.0f }, 0.0f, &map }; }
};

// A* from (ax, az) to the first cell of `target`, inside the
// rect (lowX, lowZ)-(highX, highZ). The cells of the route, start
// first; empty when the goal is out of reach. With `laid`, a move that
// walks a laid path costs its length at the laid cost and nothing else: its
// grade is the bench's, its crossing is there, its hairpin is built.
// `crowd` adds its price to a move by the cell it enters (Crowd).
vector<u32> routeCells(const RouteField& f, const Walker& walker, f32 ax, f32 az,
                       f32 lowX, f32 lowZ, f32 highX, f32 highZ,
                       const RouteGoal& target, const Laid* laid = nullptr,
                       const vector<f32>* crowd = nullptr);

// ---- A route's line and profile (PathTrace.cpp) ---------------------

// The lines already traced, by their dry points in a coarse hash grid:
// what a new line must keep clear of.
struct Traces {
    static constexpr f32 kCell = 16.0f;
    std::unordered_map<u64, vector<std::pair<u32, u32>>> buckets;
    static u64 key(i32 cx, i32 cz) {
        return (static_cast<u64>(static_cast<u32>(cx)) << 32) |
               static_cast<u64>(static_cast<u32>(cz));
    }
    static i32 cellOf(f32 v) { return static_cast<i32>(std::floor(v / kCell)); }
    void add(u32 id, const MapPath& path) {
        for (u32 k = 0; k < path.points.size(); ++k) {
            if (benched(path.footing[k])) {
                buckets[key(cellOf(path.points[k].x), cellOf(path.points[k].z))]
                    .push_back({ id, k });
            }
        }
    }
};

// The lines `Traces` numbers, read back by id: the ids run over `first`,
// then on over `then` (the paths, then the sentiers). Read through the
// vectors, never through a pointer to a line: they grow as lines are
// traced.
struct TracedLines {
    const vector<MapPath>& first;
    const vector<MapPath>* then { nullptr };
    const MapPath& operator[](u32 id) const {
        return id < first.size() ? first[id] : (*then)[id - first.size()];
    }
};

// Where a line crowds another stretch — one of an earlier line, or one
// of its own further along: two benches whose strips overlap at levels
// apart cut one another, and the ground along each line steps from its
// level to the other's (a wall across the path). A spot per crowded
// point of `path`, half-way to the stretch it crowds. `lines[id]` is
// the line `traces` knows as id; `path` itself goes by `self`.
vector<Vec2> crowdedSpots(const MapPath& path, u32 self, const Traces& traces,
                          const TracedLines& lines, const FinalizeParams& params);

// Where a line's own level is a wall: a step no walker climbs, left
// where the profile could not hold its grade. A spot per step.
inline constexpr f32 kWallGrade = 1.0f;
vector<Vec2> wallSpots(const MapPath& path);

// The price of a crowded spot on the next try at a route: the route
// goes round it, or through at a price that grows with the tries.
// FinalizeParams::routeCrowdCost / routeCrowdTries.
struct Crowd {
    static constexpr f32 kReach = 16.0f;  // around a spot
    f32 cost { 0.0f }; // meters of walk per cell, per try
    vector<f32> price;
    vector<u32> raised;
    void raise(const RouteField& f, const vector<Vec2>& spots, u32 attempt) {
        if (price.empty()) {
            price.assign(f.h.size(), 0.0f);
        }
        const i32 reach = static_cast<i32>(std::ceil(kReach / f.step));
        const i32 last = static_cast<i32>(f.n) - 1;
        for (const Vec2& spot : spots) {
            const u32 at = f.cellAt(spot.x, spot.y);
            const i32 row = static_cast<i32>(at / f.n), col = static_cast<i32>(at % f.n);
            for (i32 r = glm::max(row - reach, 0); r <= glm::min(row + reach, last); ++r) {
                for (i32 c = glm::max(col - reach, 0); c <= glm::min(col + reach, last);
                     ++c) {
                    if (dmath::hypot(f.x(static_cast<u32>(c)) - spot.x,
                                   f.z(static_cast<u32>(r)) - spot.y) > kReach) {
                        continue;
                    }
                    const u32 cell = static_cast<u32>(r) * f.n + static_cast<u32>(c);
                    if (price[cell] == 0.0f) {
                        raised.push_back(cell);
                    }
                    price[cell] =
                        glm::max(price[cell], cost * static_cast<f32>(attempt));
                }
            }
        }
    }
    void clear() {
        for (const u32 cell : raised) {
            price[cell] = 0.0f;
        }
        raised.clear();
    }
};

// The stretch of a path a walkable profile cut past the cut bound.
struct DeepCut {
    f32 length { 0.0f };
    f32 deepest { 0.0f };
    Vec2 at { 0.0f };
};
void logDeepCut(const MapPath& path, const DeepCut& cut);

// The path a route's cells draw from `from` to `to`: its line, its
// crossings, its long profile on the window's ground and the terraces
// of `villages`. `startLevel` / `endLevel` pin the level it leaves from
// and arrives at (the path it leaves or joins there); `cellPoint`
// receives, per cell, the point of the line nearest to it. `settle` > 0
// lets the line seek its level on the window's
// ground, up to that far to either side of the route: the route reads
// its grades on the smoothed field, so on a hillside the ground under
// its line strays from the profile by the slope times a few meters —
// a line that slides across the slope finds the profile again without
// a cut.
MapPath tracePath(const RouteField& field, const GridSpec& window,
                  const vector<f32>& ground, const vector<Village>& villages,
                  const vector<u32>& cells, Vec2 from, Vec2 to,
                  const f32* startLevel, const f32* endLevel,
                  const Walker& walker, f32 settle = 0.0f,
                  DeepCut* deepCut = nullptr, vector<u32>* cellPoint = nullptr);

} // namespace render::terraingen::pathing
