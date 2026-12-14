#pragma once

// The settlement generator's internals, shared by its five files —
// Settlements.cpp (villages: shape and placement), RouteField.cpp (the
// cost field and the router), PathTrace.cpp (a route's line and long
// profile), PathNetwork.cpp (the network of paths and the hamlets) and
// PathCarve.cpp (the benches cut into the ground) — and by their tests.
// Not a public interface: Settlements.hpp is.

#include <atomic>
#include <optional>
#include <unordered_map>
#include <utility>

#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/Settlements.hpp"

namespace render::terraingen::pathing {

// ---- Shared geometry ------------------------------------------------

// `passes` passes of the 1-2-1 smoothing over `values`, the first and
// last `margin` left as they are: each value becomes half its own and a
// quarter of each neighbour's; where `zeroAt(i)` it becomes 0.
template <typename T, typename ZeroAt>
void smooth121(vector<T>& values, u32 passes, size_t margin, const ZeroAt& zeroAt) {
    for (u32 pass = 0; pass < passes; ++pass) {
        vector<T> smooth = values;
        for (size_t i = margin; i + margin < values.size(); ++i) {
            smooth[i] = zeroAt(i) ? T { 0.0f }
                                  : 0.25f * values[i - 1] + 0.5f * values[i] +
                                        0.25f * values[i + 1];
        }
        values.swap(smooth);
    }
}
template <typename T>
void smooth121(vector<T>& values, u32 passes, size_t margin = 1) {
    smooth121(values, passes, margin, [](size_t) { return false; });
}

// Where along a segment the point nearest to another lies, in [0, 1]:
// `offset` runs from the segment's start to the point, `along` is the
// segment, `len2` its squared length (0 for a point: its start).
inline f32 segmentT(Vec2 offset, Vec2 along, f32 len2) {
    return len2 > 0.0f ? glm::clamp(glm::dot(offset, along) / len2, 0.0f, 1.0f)
                       : 0.0f;
}

// The foot of a bench's bank: the meters past the bench's edge where
// its bank meets the ground.
inline constexpr f32 kBankFoot = 2.0f;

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
// What a distance, a cost or a water level holds where nothing has
// reached yet; any value reached stays far under it.
inline constexpr f32 kUnset = 1.0e30f;
inline constexpr bool isUnset(f32 v) { return v > 1.0e29f; }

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

// The window at the route texel (the grid it is): its ground (and the
// same ground smoothed over 24 m, what the grade of a step is read on —
// the path is benched, it does not follow every bump), its water by
// class, its fords.
struct RouteField : GridSpec {
    // The deepest a profile cuts to stay walkable
    // (FinalizeParams::steepCutMax).
    f32 steepCutMax { 0.0f };
    // Raised: every route asked from here on is "none found" (what a
    // link out of reach already is), so a cancelled bake unwinds
    // through the ordinary paths; its result is discarded.
    const std::atomic<bool>* cancel { nullptr };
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
    // lakes that cover it; kUnset = dry).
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
        f32 nearest = kUnset;
        for (u32 k = first; k <= last; ++k) {
            const BrookSegment& seg = brooks[k];
            const Vec2 along = seg.b - seg.a;
            const f32 t = segmentT(Vec2 { wx, wz } - seg.a, along, glm::dot(along, along));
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
    // The nearest cell of a world point, clamped to the window.
    u32 cellAt(f32 wx, f32 wz) const {
        const u32 c = static_cast<u32>(glm::clamp(
            static_cast<i32>(std::lround((wx - originX) / texelSize)), 0,
            static_cast<i32>(n) - 1));
        const u32 r = static_cast<u32>(glm::clamp(
            static_cast<i32>(std::lround((wz - originZ) / texelSize)), 0,
            static_cast<i32>(n) - 1));
        return r * n + c;
    }
};

RouteField routeField(const GridSpec& window, const vector<f32>& ground,
                      const HydrologyResult& hydro, f32 seaLevel, f32 minX,
                      f32 minZ, f32 size, const FinalizeParams& params);

// The price of a move of `run` meters from the cell `from` into the
// cell `to`, walked at `grade`: what routeCells pays for it, a laid
// path, the turn and the crowd aside.
f32 movePrice(const RouteField& f, const Walker& walker, u32 from, u32 to, f32 run,
              f32 grade);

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

// What a route search reads alike on every try of one route — each
// move's fixed price and the heuristic of its window — kept from the
// first try for the next: they leave the crowd out. A memo serves the
// tries of ONE route (the same ends, goal, laid paths and walker); a
// try in another window makes it again.
struct RouteMemo {
    i32 c0 { 0 }, c1 { -1 }, r0 { 0 }, r1 { -1 };
    bool filled { false };
    bool goal { false }; // the window holds a goal cell
    vector<u8> moveCode;
    vector<f32> away;
};

// A* from (ax, az) to the first cell of `target`, inside the
// rect (lowX, lowZ)-(highX, highZ). The cells of the route, start
// first; empty when the goal is out of reach. With `laid`, a move that
// walks a laid path costs its length at the laid cost and nothing else: its
// grade is the bench's, its crossing is there, its hairpin is built.
// `crowd` adds its price to a move by the cell it enters (Crowd).
// `reuse` carries what the next try of the same route reads alike.
vector<u32> routeCells(const RouteField& f, const Walker& walker, f32 ax, f32 az,
                       f32 lowX, f32 lowZ, f32 highX, f32 highZ,
                       const RouteGoal& target, const Laid* laid = nullptr,
                       const vector<f32>* crowd = nullptr, RouteMemo* reuse = nullptr);

// ---- A route's line and profile (PathTrace.cpp) ---------------------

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
                  const ProfileSpec& spec, vector<f32>& level);

// The crossings of a route, on its own cells (the smoothed line grazes
// the bands' edges): one per wet run, at its entry.
vector<MapPath::Crossing> crossingsOf(const RouteField& field, const vector<u32>& cells);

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
        const i32 reach = static_cast<i32>(std::ceil(kReach / f.texelSize));
        for (const Vec2& spot : spots) {
            const u32 at = f.cellAt(spot.x, spot.y);
            const i32 row = static_cast<i32>(at / f.n), col = static_cast<i32>(at % f.n);
            f.forCells({ col - reach, col + reach, row - reach, row + reach },
                       [&](u32 c, u32 r, size_t index) {
                    if (dmath::hypot(f.x(c) - spot.x, f.z(r) - spot.y) > kReach) {
                        return;
                    }
                    const u32 cell = static_cast<u32>(index);
                    if (price[cell] == 0.0f) {
                        raised.push_back(cell);
                    }
                    price[cell] =
                        glm::max(price[cell], cost * static_cast<f32>(attempt));
                });
        }
    }
    void clear() {
        for (const u32 cell : raised) {
            price[cell] = 0.0f;
        }
        raised.clear();
    }
};

// The best of a line's tries around its crowded spots (routeAvoiding):
// none when no try found a way.
template <typename Try>
struct Avoided {
    std::optional<Try> best;
    size_t crowded { 0 };  // the stretches it still crowds
    vector<Vec2> walls;    // the walls its own level still holds
    bool rerouted { false }; // its first try crowded or walled
};

// A line routed again around the spots it crowds or walls, priced in
// `crowd`, up to FinalizeParams::routeCrowdTries times: the try with the
// fewest such spots stands. `attempt(price)` routes and traces one try
// (the crowd's price from the second on; nullopt: no way), `lineOf`
// gives a try's line.
template <typename Attempt, typename LineOf>
auto routeAvoiding(const RouteField& field, Crowd& crowd, u32 self, const Traces& traces,
                   const TracedLines& lines, const FinalizeParams& params,
                   const Attempt& attempt, const LineOf& lineOf) {
    using Try = typename std::invoke_result_t<Attempt, const vector<f32>*>::value_type;
    Avoided<Try> out;
    size_t fewest = ~size_t { 0 };
    for (u32 tried = 0; tried <= params.routeCrowdTries; ++tried) {
        std::optional<Try> made = attempt(tried > 0 ? &crowd.price : nullptr);
        if (!made) {
            break;
        }
        const MapPath& line = lineOf(*made);
        vector<Vec2> spots = crowdedSpots(line, self, traces, lines, params);
        const size_t crowded = spots.size();
        vector<Vec2> walls = wallSpots(line);
        spots.insert(spots.end(), walls.begin(), walls.end());
        if (spots.size() < fewest) {
            fewest = spots.size();
            out.crowded = crowded;
            out.walls = std::move(walls);
            out.best = std::move(made);
        }
        if (spots.empty()) {
            break;
        }
        out.rerouted = out.rerouted || tried == 0;
        crowd.raise(field, spots, tried + 1);
    }
    crowd.clear();
    return out;
}

// The stretch of a path a walkable profile cut past the cut bound.
struct DeepCut {
    f32 length { 0.0f };
    f32 deepest { 0.0f };
    Vec2 at { 0.0f };
};
void logDeepCut(const MapPath& path, const DeepCut& cut);

// The ground a route's line is traced on: the route field (its fine
// ground, if any), the window's ground elsewhere, the terraces of
// `villages`.
struct TraceGround {
    const RouteField& field;
    const GridSpec& window;
    const vector<f32>& ground;
    const vector<Village>& villages;
};
// How a line is traced. `startLevel` / `endLevel` pin the level it
// leaves from and arrives at (the path it leaves or joins there);
// `cellPoint` receives, per cell, the point of the line nearest to it;
// `deepCut` the stretch its profile cuts past the bound. `settle` > 0
// lets the line seek its level on the ground, up to that far to either
// side of the route: the route reads its grades on the smoothed field,
// so on a hillside the ground under its line strays from the profile by
// the slope times a few meters — a line that slides across the slope
// finds the profile again without a cut.
struct TraceSpec {
    Vec2 from { 0.0f };
    Vec2 to { 0.0f };
    const f32* startLevel { nullptr };
    const f32* endLevel { nullptr };
    f32 settle { 0.0f };
    DeepCut* deepCut { nullptr };
    vector<u32>* cellPoint { nullptr };
};

// The path a route's cells draw from `spec.from` to `spec.to`: its line,
// its crossings, its long profile held by `walker`.
MapPath tracePath(const TraceGround& on, const vector<u32>& cells, const Walker& walker,
                  const TraceSpec& spec);

} // namespace render::terraingen::pathing
