#include "engine/core/DetMath.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/terrain/generation/Settlements.hpp"
#include "engine/terrain/generation/PathRouting.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <utility>

#include <glm/glm.hpp>

#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"

namespace render::terraingen {

using namespace pathing;

namespace {

// How a hamlet's sentier comes out: laid; no walkable way to the
// network found, or too long a way round (the site is given up, its
// place waits for the network to come nearer); or a way that is there
// but no sentier takes it — cut through the rock, or up a wall —: the
// hamlet stands all the same, without one.
enum class SentierVerdict : u8 { Laid, NoWay, TooLong, TooDeep, Walled };
constexpr const char* whyOf(SentierVerdict verdict) {
    switch (verdict) {
    case SentierVerdict::Laid:
        return "laid";
    case SentierVerdict::NoWay:
        return "no way to the network";
    case SentierVerdict::TooLong:
        return "too long a way round";
    case SentierVerdict::TooDeep:
        return "a way cut too deep for a sentier";
    case SentierVerdict::Walled:
        return "a wall across its sentier";
    }
    return "";
}

} // namespace

vector<PathGate> pathGatesOf(const vector<MapLine>& lines,
                             const GroundRead& groundAt, f32 seaLevel) {
    // Hand-tuned.
    constexpr f32 kStep = 16.0f;
    constexpr f32 kEnds = 640.0f;        // of the segment's ends, left alone
    constexpr f32 kCourseClear = 48.0f;  // past a course's bank, a lake's shore
    constexpr f32 kDry = 2.0f;           // m over the sea
    constexpr f32 kGradeMax = 0.3f;
    constexpr f32 kLedge = 0.45f; // the steepest step of the ground in the band
    // A gate is worth the country it opens on: what a walker pays to
    // come to it from kDepth inside each map, on the ground alone (the
    // waters inside a map are its own business).
    constexpr f32 kDepth = 1024.0f;
    constexpr f32 kEasyGrade = 0.15f;
    constexpr f32 kWallCost = 2000.0f;  // m a wall across the way is worth
    constexpr f32 kGradeCost = 2000.0f; // m a ground all at 100 % about it is worth
    vector<PathGate> gates;
    for (const MapLine& line : lines) {
        // The strip's ground: `across` nodes each side of the line.
        const i32 across = static_cast<i32>(kDepth / kStep);
        const i32 wide = 2 * across + 1;
        const i32 nodes = static_cast<i32>(line.length / kStep) + 1;
        const auto at = [&](i32 i, i32 j) {
            return static_cast<size_t>(i) * wide + j;
        };
        const auto place = [&](i32 i, i32 j) {
            const f32 along = line.alongMin + kStep * static_cast<f32>(i);
            const f32 off = kStep * static_cast<f32>(j - across);
            return line.vertical ? Vec2 { line.lineAt + off, along }
                                 : Vec2 { along, line.lineAt + off };
        };
        vector<f32> h(static_cast<size_t>(nodes) * wide);
        core::parallelRows(static_cast<u32>(nodes), [&](u32 i) {
            for (i32 j = 0; j < wide; ++j) {
                const Vec2 p = place(static_cast<i32>(i), j);
                h[at(static_cast<i32>(i), j)] = groundAt(p.x, p.y);
            }
        });
        // The walk in from the strip's far edge on one side, to every
        // node up to the line.
        const auto walkIn = [&](i32 from) {
            vector<f32> cost(h.size(), 1.0e30f);
            using Entry = std::pair<f32, u32>;
            std::priority_queue<Entry, vector<Entry>, std::greater<Entry>> open;
            for (i32 i = 0; i < nodes; ++i) {
                if (h[at(i, from)] >= seaLevel + kDry) {
                    cost[at(i, from)] = 0.0f;
                    open.push({ 0.0f, static_cast<u32>(at(i, from)) });
                }
            }
            const i32 lo = glm::min(from, across), hi = glm::max(from, across);
            while (!open.empty()) {
                const auto [c, node] = open.top();
                open.pop();
                if (c > cost[node]) {
                    continue;
                }
                const i32 i = static_cast<i32>(node) / wide;
                const i32 j = static_cast<i32>(node) % wide;
                for (i32 di = -1; di <= 1; ++di) {
                    for (i32 dj = -1; dj <= 1; ++dj) {
                        const i32 ni = i + di, nj = j + dj;
                        if ((di == 0 && dj == 0) || ni < 0 || ni >= nodes ||
                            nj < lo || nj > hi) {
                            continue;
                        }
                        const size_t next = at(ni, nj);
                        if (h[next] < seaLevel + kDry) {
                            continue;
                        }
                        const f32 run = kStep * (di != 0 && dj != 0 ? 1.41421356f
                                                                    : 1.0f);
                        const f32 grade = std::abs(h[next] - h[node]) / run;
                        const f32 step =
                            run * (1.0f + glm::max(grade - kEasyGrade, 0.0f) /
                                              kEasyGrade) +
                            (grade > kWallGrade ? kWallCost : 0.0f);
                        if (c + step < cost[next]) {
                            cost[next] = c + step;
                            open.push({ c + step, static_cast<u32>(next) });
                        }
                    }
                }
            }
            return cost;
        };
        const vector<f32> walkA = walkIn(0);
        const vector<f32> walkB = walkIn(wide - 1);
        const i32 ends = static_cast<i32>(kEnds / kStep);
        const i32 band = static_cast<i32>(kMapLineBand / kStep);
        PathGate best;
        f32 bestScore = 1.0e29f, bestGrade = 0.0f, bestWalk = 0.0f;
        for (i32 i = ends; i < nodes - ends; ++i) {
            const f32 along = line.alongMin + kStep * static_cast<f32>(i);
            bool clear = true;
            for (const LineGate& gate : line.gates) {
                clear = clear && std::abs(gate.along - along) >
                                     gate.halfWidth + kCourseClear;
            }
            for (const LineLake& lake : line.lakes) {
                clear = clear && (along < lake.from - kCourseClear ||
                                  along > lake.to + kCourseClear);
            }
            const size_t on = at(i, across);
            if (!clear || h[on] < seaLevel + kDry) {
                continue;
            }
            // The steepest the ground stands in the band about the
            // place, along the line and across it: no bench is cut there.
            f32 grade = 0.0f;
            bool dry = true;
            // No ledge where the path crosses the band, straight across
            // the line (a node to each side of its way): from a node to
            // the next, no more than kLedge.
            for (i32 d = -band; d < band && dry; ++d) {
                for (i32 side = -1; side <= 1; ++side) {
                    dry = dry && std::abs(h[at(i + side, across + d + 1)] -
                                          h[at(i + side, across + d)]) <=
                                     kLedge * kStep;
                }
            }
            for (i32 d = -band; d <= band; ++d) {
                if (std::abs(d) < 2) {
                    continue; // read over two steps at the least
                }
                for (const f32 g : { h[at(i + d, across)], h[at(i, across + d)] }) {
                    dry = dry && g >= seaLevel + kDry;
                    grade = glm::max(grade, std::abs(g - h[on]) /
                                                (kStep * static_cast<f32>(std::abs(d))));
                }
            }
            if (!dry || grade > kGradeMax) {
                continue;
            }
            const f32 walk = walkA[on] + walkB[on];
            const f32 score = walk + kGradeCost * grade;
            if (score < bestScore) {
                bestScore = score;
                bestGrade = grade;
                bestWalk = walk;
                const Vec2 p = place(i, across);
                best = { p.x, p.y, h[on] };
            }
        }
        if (bestScore < 1.0e29f) {
            LOG_INFO("path gates: line {} = {:.0f} — gate at ({:.0f}, {:.0f}), "
                     "{:.0f} m, the ground about it {:.0f} %, the walk in from "
                     "{:.0f} m on both sides {:.0f} m",
                     line.vertical ? "x" : "z", line.lineAt, best.x, best.z,
                     best.level, bestGrade * 100.0f, kDepth, bestWalk);
            gates.push_back(best);
        } else {
            LOG_INFO("path gates: line {} = {:.0f} — no dry and gentle place a "
                     "walker reaches",
                     line.vertical ? "x" : "z", line.lineAt);
        }
    }
    return gates;
}

namespace {

// A link of the village network: two villages, or a village and a gate
// (b past villages.size(): gate b - villages.size()).
using VillageLink = std::pair<size_t, size_t>;

f32 villageDistance(const vector<Village>& villages, size_t a, size_t b) {
    return dmath::hypot(villages[a].x - villages[b].x, villages[a].z - villages[b].z);
}

// The links between villages, in the order the paths come out: each pair
// within reach with no third village nearer to both, the shortest first.
vector<VillageLink> villageLinksOf(const vector<Village>& villages,
                                   const FinalizeParams& params) {
    vector<VillageLink> links;
    for (size_t a = 0; a < villages.size(); ++a) {
        for (size_t b = a + 1; b < villages.size(); ++b) {
            const f32 d = villageDistance(villages, a, b);
            if (d > params.villagePathReach || villages[a].hamlet || villages[b].hamlet) {
                continue;
            }
            bool between = false;
            for (size_t k = 0; k < villages.size() && !between; ++k) {
                between = k != a && k != b && !villages[k].hamlet &&
                          villageDistance(villages, a, k) < d &&
                          villageDistance(villages, b, k) < d;
            }
            if (!between) {
                links.push_back({ a, b });
            }
        }
    }
    std::stable_sort(links.begin(), links.end(), [&](const auto& l, const auto& r) {
        return villageDistance(villages, l.first, l.second) <
               villageDistance(villages, r.first, r.second);
    });
    return links;
}

// The gates' links, laid once the villages are linked: each gate to the
// village nearest to it, the nearest gate first.
vector<VillageLink> gateLinksOf(const vector<Village>& villages,
                                const vector<PathGate>& gates) {
    vector<std::pair<f32, VillageLink>> leaving;
    for (size_t g = 0; g < gates.size(); ++g) {
        size_t nearest = villages.size();
        f32 best = 1.0e30f;
        for (size_t a = 0; a < villages.size(); ++a) {
            const f32 d =
                dmath::hypot(villages[a].x - gates[g].x, villages[a].z - gates[g].z);
            if (!villages[a].hamlet && d < best) {
                best = d;
                nearest = a;
            }
        }
        if (nearest < villages.size()) {
            leaving.push_back({ best, { nearest, villages.size() + g } });
        }
    }
    std::stable_sort(leaving.begin(), leaving.end(),
                     [](const auto& l, const auto& r) { return l.first < r.first; });
    vector<VillageLink> links;
    for (const auto& link : leaving) {
        links.push_back(link.second);
    }
    return links;
}

// A path's length on the ground's plane.
f32 planLengthOf(const MapPath& path) {
    f32 length = 0.0f;
    for (size_t k = 1; k < path.points.size(); ++k) {
        length += dmath::hypot(path.points[k].x - path.points[k - 1].x,
                               path.points[k].z - path.points[k - 1].z);
    }
    return length;
}

// The network of a map's villages, laid link by link (routeVillagePaths).
// The network is ONE: each link walks the paths already laid wherever
// they serve it — the same line at the same level, not a line of its own
// a few meters off at a level of its own (two benches side by side or
// across one another are a wall between them). Where it leaves a laid
// path or joins one, its own stretch starts and ends ON that path's
// point, at its level.
class VillageNetwork {
public:
    // How a link came out: laid, no way found, or walled (lay with
    // `hold`).
    enum class Link { Laid, NoWay, Walled };

    VillageNetwork(RouteField&& field, const GridSpec& window, const vector<f32>& ground,
                   const vector<Village>& villages, const vector<PathGate>& gates,
                   const FinalizeParams& params, f32 minX, f32 minZ, f32 size)
        : field_(std::move(field)), window_(window), ground_(ground), villages_(villages),
          gates_(gates), params_(params), minX_(minX), minZ_(minZ), size_(size),
          walker_(walkerOf(PathTier::Chemin, params)), goalRadius_(2.0f * field_.texelSize),
          crowd_ { .cost = params.routeCrowdCost }, group_(villages.size()) {
        laid_.cost = params.pathLaidCost;
        laid_.path.assign(field_.h.size(), kNoPath);
        laid_.point.assign(field_.h.size(), 0);
        for (size_t v = 0; v < group_.size(); ++v) {
            group_[v] = v;
        }
    }
    VillageNetwork(const VillageNetwork&) = delete;
    VillageNetwork& operator=(const VillageNetwork&) = delete;

    // Lays a link's path. A line whose own level holds a wall is routed
    // again like one that crowds a stretch; with `hold`, a village link
    // still walled is not laid (Walled, the wall in `wallAt`).
    Link lay(size_t a, size_t b, bool hold, Vec2& wallAt);

    // The villages a laid path joins, by way of others or not.
    size_t groupOf(size_t v) {
        while (group_[v] != v) {
            group_[v] = group_[group_[v]];
            v = group_[v];
        }
        return v;
    }

    vector<MapPath>& paths() { return out_; }
    u32 rerouted() const { return again_; }
    u32 gatesLinked() const { return gone_; }
    size_t crowdedLeft() const { return left_; }
    f32 sharedLength() const { return shared_; }

private:
    // A route keeps out of the band of the map's lines, where no bench
    // is cut.
    static constexpr f32 kInset = kMapLineBand;

    // A link's line on a route: the laid paths' points where it walks
    // them, stretches of its own between.
    struct Composed {
        MapPath path;
        DeepCut deepCut;
        // The cells of its own stretches and their points on its line.
        vector<std::pair<u32, u32>> ownCells;
        f32 shared { 0.0f };
    };

    // The route of a link: the two ends' window grown by the margin,
    // kept inside the rect.
    vector<u32> route(size_t a, Vec2 goal, const vector<f32>* crowd, RouteMemo& memo) const {
        const Village& va = villages_[a];
        return routeCells(
            field_, walker_, va.x, va.z,
            glm::max(glm::min(va.x, goal.x) - params_.routeMargin, minX_ + kInset),
            glm::max(glm::min(va.z, goal.y) - params_.routeMargin, minZ_ + kInset),
            glm::min(glm::max(va.x, goal.x) + params_.routeMargin, minX_ + size_ - kInset),
            glm::min(glm::max(va.z, goal.y) + params_.routeMargin, minZ_ + size_ - kInset),
            RouteGoal::disk(goal, goalRadius_), &laid_, crowd, &memo);
    }

    Composed compose(size_t a, size_t to, PathEnd ending, Vec2 end, const f32* endLevel,
                     const vector<u32>& cells) const;

    RouteField field_;
    const GridSpec& window_;
    const vector<f32>& ground_;
    const vector<Village>& villages_;
    const vector<PathGate>& gates_;
    const FinalizeParams& params_;
    f32 minX_, minZ_, size_;
    Walker walker_;
    f32 goalRadius_;
    Laid laid_;
    vector<MapPath> out_;
    // A line that crowds another stretch is routed again, the spot
    // priced: the try with the fewest crowded points stands.
    Traces traces_;
    Crowd crowd_;
    const TracedLines traced_ { out_ };
    vector<size_t> group_;
    u32 again_ { 0 };
    u32 gone_ { 0 };
    size_t left_ { 0 };
    f32 shared_ { 0.0f };
};

VillageNetwork::Composed VillageNetwork::compose(size_t a, size_t to, PathEnd ending,
                                                 Vec2 end, const f32* endLevel,
                                                 const vector<u32>& cells) const {
    Composed made;
    MapPath& path = made.path;
    path.from = static_cast<u32>(a);
    path.to = static_cast<u32>(to);
    path.end = ending;
    // The stretch being gathered: its cells, where it starts.
    vector<u32> own;
    Vec2 from { villages_[a].x, villages_[a].z };
    f32 fromLevel = 0.0f;
    bool pinned = false;
    const auto closeOwn = [&](Vec2 to, const f32* toLevel) {
        if (own.empty() && glm::distance(from, to) < 0.5f) {
            return;
        }
        vector<u32> cellPoint;
        const MapPath piece = tracePath({ field_, window_, ground_, villages_ }, own, walker_,
                                        { .from = from,
                                          .to = to,
                                          .startLevel = pinned ? &fromLevel : nullptr,
                                          .endLevel = toLevel,
                                          .deepCut = &made.deepCut,
                                          .cellPoint = &cellPoint });
        // The stretch starts on the point the line stands on.
        const size_t skip = path.points.empty() ? 0 : 1;
        const u32 base = static_cast<u32>(path.points.size() - skip);
        for (size_t k = 0; k < own.size(); ++k) {
            made.ownCells.push_back({ own[k], base + cellPoint[k] });
        }
        path.points.insert(path.points.end(), piece.points.begin() + skip,
                           piece.points.end());
        path.footing.insert(path.footing.end(), piece.footing.begin() + skip,
                            piece.footing.end());
        path.crossings.insert(path.crossings.end(), piece.crossings.begin(),
                              piece.crossings.end());
        own.clear();
    };
    for (size_t i = 0; i < cells.size();) {
        const u32 on = laid_.path[cells[i]];
        if (on == kNoPath) {
            own.push_back(cells[i++]);
            continue;
        }
        // The run walked on that path: its cells while their points
        // follow one another, a cell or two off the line (a corner cut)
        // taken with it.
        size_t last = i;
        for (;;) {
            size_t next = last + 1;
            while (next < cells.size() && next <= last + 3 &&
                   laid_.path[cells[next]] == kNoPath) {
                ++next;
            }
            if (next >= cells.size() || next > last + 3 || laid_.path[cells[next]] != on) {
                break;
            }
            const u32 p = laid_.point[cells[last]];
            const u32 q = laid_.point[cells[next]];
            if ((p > q ? p - q : q - p) > Laid::kFollow * static_cast<u32>(next - last)) {
                break;
            }
            last = next;
        }
        const MapPath& trunk = out_[on];
        const u32 first = laid_.point[cells[i]];
        const u32 leave = laid_.point[cells[last]];
        closeOwn({ trunk.points[first].x, trunk.points[first].z }, &trunk.points[first].y);
        const size_t before = path.points.size();
        for (u32 k = first;; k += leave > first ? 1u : 0xffffffffu) {
            if (path.points.empty() ||
                glm::distance(path.points.back(), trunk.points[k]) > 0.01f) {
                path.points.push_back(trunk.points[k]);
                path.footing.push_back(trunk.footing[k]);
            }
            if (k == leave) {
                break;
            }
        }
        for (size_t k = glm::max<size_t>(before, 1); k < path.points.size(); ++k) {
            made.shared += dmath::hypot(path.points[k].x - path.points[k - 1].x,
                                        path.points[k].z - path.points[k - 1].z);
        }
        from = { trunk.points[leave].x, trunk.points[leave].z };
        fromLevel = trunk.points[leave].y;
        pinned = true;
        i = last + 1;
    }
    closeOwn(end, endLevel);
    path.length = planLengthOf(path);
    return made;
}

VillageNetwork::Link VillageNetwork::lay(size_t a, size_t b, bool hold, Vec2& wallAt) {
    const u32 index = static_cast<u32>(out_.size());
    const PathGate* gate = b >= villages_.size() ? &gates_[b - villages_.size()] : nullptr;
    const Vec2 goal = gate != nullptr ? Vec2 { gate->x, gate->z }
                                      : Vec2 { villages_[b].x, villages_[b].z };
    // A gate is reached from the point facing it inside the band: the
    // line crosses the band straight, on the ground the gate was read on.
    const Vec2 reach =
        gate != nullptr
            ? glm::clamp(goal, Vec2 { minX_ + kInset, minZ_ + kInset },
                         Vec2 { minX_ + size_ - kInset, minZ_ + size_ - kInset })
            : goal;
    RouteMemo memo;
    Avoided<Composed> tried = routeAvoiding(
        field_, crowd_, index, traces_, traced_, params_,
        [&](const vector<f32>* price) -> std::optional<Composed> {
            const vector<u32> cells = route(a, reach, price, memo);
            if (cells.size() < 2) {
                return std::nullopt;
            }
            return compose(a, gate != nullptr ? a : b,
                           gate != nullptr ? PathEnd::MapLine : PathEnd::Settlement, goal,
                           gate != nullptr ? &gate->level : nullptr, cells);
        },
        [](const Composed& made) -> const MapPath& { return made.path; });
    again_ += tried.rerouted;
    const vector<Vec2>& walls = tried.walls;
    if (!tried.best) {
        if (gate != nullptr) {
            LOG_INFO("village paths: no way to the gate at ({:.0f}, {:.0f})", gate->x,
                     gate->z);
        }
        return Link::NoWay;
    }
    Composed& best = *tried.best;
    if (hold && gate == nullptr && !walls.empty()) {
        wallAt = walls.front();
        return Link::Walled;
    }
    if (!walls.empty()) {
        LOG_INFO("village paths: the only way from village {} to {} holds "
                 "{} wall(s), the first at ({:.0f}, {:.0f})",
                 a, gate != nullptr ? "its gate" : "its neighbour", walls.size(),
                 walls.front().x, walls.front().y);
    }
    if (gate != nullptr) {
        ++gone_;
        LOG_INFO("village paths: village {} leaves the map at ({:.0f}, "
                 "{:.0f}), level {:.1f} m, by {:.0f} m of path",
                 a, gate->x, gate->z, gate->level, best.path.length);
    } else {
        group_[groupOf(a)] = groupOf(b);
    }
    left_ += tried.crowded;
    shared_ += best.shared;
    logDeepCut(best.path, best.deepCut);
    for (const auto& [cell, point] : best.ownCells) {
        if (laid_.path[cell] == kNoPath) {
            laid_.path[cell] = index;
            laid_.point[cell] = point;
        }
    }
    traces_.add(index, best.path);
    out_.push_back(std::move(best.path));
    return Link::Laid;
}

} // namespace

vector<MapPath> routeVillagePaths(const GridSpec& window,
                                  const vector<f32>& ground,
                                  const HydrologyResult& hydro, f32 seaLevel,
                                  f32 minX, f32 minZ, f32 size,
                                  const vector<Village>& villages,
                                  const FinalizeParams& params,
                                  const GroundRead& fine,
                                  const vector<PathGate>& gates,
                                  const std::atomic<bool>* cancel) {
    if (params.villagePathReach <= 0.0f || villages.empty() ||
        (villages.size() < 2 && gates.empty())) {
        return {};
    }
    RouteField field =
        routeField(window, ground, hydro, seaLevel, minX, minZ, size, params);
    field.cancel = cancel;
    if (fine) {
        surveyFine(field, fine, minX, minZ, size);
    }
    // The links are routed in turn, the villages' shortest first, then
    // the gates'.
    vector<VillageLink> links = villageLinksOf(villages, params);
    const vector<VillageLink> leaving = gateLinksOf(villages, gates);
    links.insert(links.end(), leaving.begin(), leaving.end());
    VillageNetwork network(std::move(field), window, ground, villages, gates, params, minX,
                           minZ, size);
    // The walled links wait for the others: one whose villages the
    // network joins anyway is not laid — the walker goes round, the
    // village in sight above or below; one that is the only way stands,
    // wall and all.
    struct Walled {
        size_t a, b;
        Vec2 at;
    };
    vector<Walled> walled;
    for (const auto& [a, b] : links) {
        Vec2 at { 0.0f };
        if (network.lay(a, b, true, at) == VillageNetwork::Link::Walled) {
            walled.push_back({ a, b, at });
        }
    }
    u32 round = 0;
    for (const Walled& link : walled) {
        if (network.groupOf(link.a) == network.groupOf(link.b)) {
            ++round;
            LOG_INFO("village paths: no path from village {} to village {} "
                     "({:.0f} m apart) — a wall at ({:.0f}, {:.0f}), the way "
                     "goes round by the others",
                     link.a, link.b, villageDistance(villages, link.a, link.b), link.at.x,
                     link.at.y);
            continue;
        }
        Vec2 at { 0.0f };
        network.lay(link.a, link.b, false, at);
    }
    vector<MapPath>& out = network.paths();
    LOG_INFO("village paths: {} walled link(s), {} left to the way round",
             walled.size(), round);
    LOG_INFO("village paths: {} link(s) routed again to keep clear of a "
             "stretch, {} crowded point(s) left; {} of {} gate(s) linked",
             network.rerouted(), network.crowdedLeft(), network.gatesLinked(), gates.size());
    f32 total = 0.0f;
    u32 crossings = 0;
    for (const MapPath& path : out) {
        total += path.length;
        crossings += static_cast<u32>(path.crossings.size());
    }
    LOG_INFO("village paths: {:.1f} km walked by more than one link",
             network.sharedLength() * 0.001f);
    LOG_INFO("village paths: {} routed, {:.1f} km, {} course crossings",
             out.size(), total * 0.001f, crossings);
    return std::move(out);
}

namespace {

// The network the hamlets' sentiers join and grow (placeHamlets): the
// paths and the hearts of the sites standing so far, a point per cell,
// and the distance to them.
class HamletNetwork {
public:
    HamletNetwork(RouteField&& field, const GridSpec& window, const vector<f32>& ground,
                  const vector<Village>& villages, const vector<MapPath>& paths,
                  const FinalizeParams& params, f32 minX, f32 minZ, f32 size)
        : field_(std::move(field)), window_(window), ground_(ground), paths_(paths),
          params_(params), minX_(minX), minZ_(minZ), size_(size),
          walker_(walkerOf(PathTier::Sentier, params)), goalOf_(field_.h.size(), kNone),
          mask_(field_.h.size(), 0), sites_(villages),
          crowd_ { .cost = params.routeCrowdCost } {
        for (const MapPath& path : paths) {
            addPath(path);
        }
        for (u32 i = 0; i < villages.size(); ++i) {
            addHeart(i);
        }
        // The lines a sentier keeps clear of: the paths, then the
        // sentiers.
        for (u32 k = 0; k < paths.size(); ++k) {
            traces_.add(k, paths[k]);
        }
    }
    HamletNetwork(const HamletNetwork&) = delete;
    HamletNetwork& operator=(const HamletNetwork&) = delete;

    // Measures the distance to the network as it stands (again only once
    // it has grown).
    void survey() {
        if (!changed_) {
            return;
        }
        changed_ = false;
        toGoal_ = distanceTo(mask_, field_.n, field_.texelSize);
        for (f32& d : toGoal_) {
            d *= kChamferUnder;
        }
    }
    // The distance from (x, z) to the network, held under the crow's
    // (survey).
    f32 distanceAt(f32 x, f32 z) const { return toGoal_[field_.cellAt(x, z)]; }
    f32 cellSize() const { return field_.texelSize; }

    // Links a hamlet to the network; false when no sentier reaches it.
    bool link(const Village& v);

    vector<MapPath>& sentiers() { return sentiers_; }
    u32 rerouted() const { return again_; }
    size_t crowdedLeft() const { return left_; }

private:
    static constexpr u32 kNone = 0xffffffffu;
    // A route keeps out of the band of the map's lines, where no bench
    // is cut.
    static constexpr f32 kInset = kMapLineBand;
    // How far past its goal's distance a sentier may look for its way.
    static constexpr f32 kSearchMargin = 500.0f;
    // The chamfer distance overshoots the crow's by a few percent: held
    // under it, as the route's heuristic must be.
    static constexpr f32 kChamferUnder = 0.9f;

    // A point of the network a sentier may join, and the settlement
    // whose heart it is (kNone on a path).
    struct Goal {
        Vec3 at;
        u32 site;
    };
    // A sentier's try: its line, what it cuts, the goal it joins.
    struct Sentier {
        MapPath line;
        DeepCut cut;
        Goal joined;
    };

    void addGoal(const Vec3& at, u32 site) {
        const u32 cell = field_.cellAt(at.x, at.z);
        if (goalOf_[cell] == kNone || site != kNone) {
            goalOf_[cell] = static_cast<u32>(goals_.size());
            goals_.push_back({ at, site });
            mask_[cell] = 1;
            changed_ = true;
        }
    }
    void addPath(const MapPath& path) {
        for (size_t k = 0; k < path.points.size(); ++k) {
            if (benched(path.footing[k])) {
                addGoal(path.points[k], kNone);
            }
        }
    }
    void addHeart(u32 index) {
        const Village& v = sites_[index];
        f32 weight = 0.0f;
        addGoal({ v.x, villageGroundAt(v, v.x, v.z, weight), v.z }, index);
    }
    // A sentier's way from `v` (the site `index`) toward the network,
    // within `span`, and its line; none when the route finds no goal.
    std::optional<Sentier> trySentier(const Village& v, u32 index, f32 span,
                                      const vector<f32>* price, RouteMemo& memo) const;

    RouteField field_;
    const GridSpec& window_;
    const vector<f32>& ground_;
    const vector<MapPath>& paths_;
    const FinalizeParams& params_;
    f32 minX_, minZ_, size_;
    Walker walker_;
    vector<Goal> goals_;
    vector<u32> goalOf_;
    vector<u8> mask_;
    vector<f32> toGoal_;
    // Whether goals were added since the last survey.
    bool changed_ { true };
    // Every site standing so far: the villages, then the hamlets.
    vector<Village> sites_;
    vector<MapPath> sentiers_;
    // A line that crowds another stretch is routed again, the spot
    // priced (crowdedSpots).
    Traces traces_;
    Crowd crowd_;
    const TracedLines traced_ { paths_, &sentiers_ };
    u32 again_ { 0 };
    size_t left_ { 0 };
};

std::optional<HamletNetwork::Sentier> HamletNetwork::trySentier(
    const Village& v, u32 index, f32 span, const vector<f32>* price, RouteMemo& memo) const {
    const vector<u32> cells = routeCells(
        field_, walker_, v.x, v.z, glm::max(v.x - span, minX_ + kInset),
        glm::max(v.z - span, minZ_ + kInset), glm::min(v.x + span, minX_ + size_ - kInset),
        glm::min(v.z + span, minZ_ + size_ - kInset), RouteGoal::ofMap(toGoal_), nullptr,
        price, &memo);
    if (cells.size() < 2 || goalOf_[cells.back()] == kNone) {
        return std::nullopt;
    }
    Sentier made { .joined = goals_[goalOf_[cells.back()]] };
    const Goal& joined = made.joined;
    made.line = tracePath({ field_, window_, ground_, sites_ }, cells, walker_,
                          { .from = { v.x, v.z },
                            .to = { joined.at.x, joined.at.z },
                            .endLevel = &joined.at.y,
                            .settle = kRouteTexel,
                            .deepCut = &made.cut });
    made.line.from = index;
    made.line.to = joined.site == kNone ? index : joined.site;
    made.line.end = joined.site == kNone ? PathEnd::Path : PathEnd::Settlement;
    made.line.tier = PathTier::Sentier;
    return made;
}

bool HamletNetwork::link(const Village& v) {
    const u32 index = static_cast<u32>(sites_.size());
    const f32 nearest = distanceAt(v.x, v.z);
    sites_.push_back(v);
    if (nearest > 1.0e8f) {
        // Nothing to join yet: the others come to it.
        addHeart(index);
        return true;
    }
    const f32 span = nearest / kChamferUnder + kSearchMargin;
    const u32 self = static_cast<u32>(paths_.size() + sentiers_.size());
    RouteMemo memo;
    Avoided<Sentier> tried = routeAvoiding(
        field_, crowd_, self, traces_, traced_, params_,
        [&](const vector<f32>* price) { return trySentier(v, index, span, price, memo); },
        [](const Sentier& made) -> const MapPath& { return made.line; });
    again_ += tried.rerouted;
    const bool reached = tried.best.has_value();
    Sentier none {};
    Sentier& best = reached ? *tried.best : none;
    MapPath& path = best.line;
    const Goal& goal = best.joined;
    // The way the sentier would walk, against the crow's line: the way
    // it needs to climb at its grade is no way round.
    const f32 crow =
        reached ? glm::max(dmath::hypot(goal.at.x - v.x, goal.at.z - v.z),
                           std::abs(path.points.front().y - goal.at.y) / walker_.gradeMax)
                : 0.0f;
    const SentierVerdict verdict =
        !reached ? SentierVerdict::NoWay
        : path.length > params_.sentierDetourMax * crow ? SentierVerdict::TooLong
        : params_.sentierDeepMax > 0.0f && best.cut.length > params_.sentierDeepMax
            ? SentierVerdict::TooDeep
        : !tried.walls.empty() ? SentierVerdict::Walled
                               : SentierVerdict::Laid;
    switch (verdict) {
    case SentierVerdict::Laid:
        logDeepCut(path, best.cut);
        left_ += tried.crowded;
        addPath(path);
        addHeart(index);
        traces_.add(self, path);
        sentiers_.push_back(std::move(path));
        return true;
    case SentierVerdict::NoWay:
        LOG_INFO("hamlets: the site at ({:.0f}, {:.0f}) — {} ({:.0f} m from "
                 "the network)",
                 v.x, v.z, whyOf(verdict), nearest / kChamferUnder);
        sites_.pop_back();
        return false;
    case SentierVerdict::TooLong:
        LOG_INFO("hamlets: the site at ({:.0f}, {:.0f}) — {} ({:.0f} m "
                 "of sentier for {:.0f} m)",
                 v.x, v.z, whyOf(verdict), path.length, crow);
        sites_.pop_back();
        return false;
    case SentierVerdict::TooDeep:
    case SentierVerdict::Walled:
        LOG_INFO("hamlets: the site at ({:.0f}, {:.0f}) — {} ({:.0f} m "
                 "of sentier for {:.0f} m)",
                 v.x, v.z, whyOf(verdict), path.length, crow);
        // It stands all the same, without a sentier: the walker sees it
        // above or below and finds the way. No sentier joins a place
        // none leaves: it is no goal of the network.
        LOG_INFO("hamlets: the hamlet at ({:.0f}, {:.0f}) stands without a "
                 "sentier",
                 v.x, v.z);
        return true;
    }
    return false;
}

} // namespace

HamletPlan placeHamlets(const GridSpec& window, const vector<f32>& ground,
                        const HydrologyResult& hydro, f32 seaLevel, f32 minX,
                        f32 minZ, f32 size, const vector<Village>& villages,
                        const vector<MapPath>& paths,
                        const FinalizeParams& params, u32 seed,
                        const GroundRead& fine,
                        const std::atomic<bool>* cancel) {
    HamletPlan out;
    if (params.hamletSpacing <= 0.0f || params.hamletMax == 0) {
        return out;
    }
    RouteField field =
        routeField(window, ground, hydro, seaLevel, minX, minZ, size, params);
    field.cancel = cancel;
    if (fine) {
        surveyFine(field, fine, minX, minZ, size);
    }
    HamletNetwork network(std::move(field), window, ground, villages, paths, params, minX,
                          minZ, size);
    vector<Vec2> barred;
    u32 rounds = 0;
    for (;;) {
        vector<Village> settled = villages;
        settled.insert(settled.end(), out.hamlets.begin(), out.hamlets.end());
        const vector<Village> fresh = placeSites(
            window, ground, hydro, seaLevel, minX, minZ, size, params, seed,
            true, settled, static_cast<u32>(out.hamlets.size()), paths, barred);
        if (fresh.empty()) {
            break;
        }
        ++rounds;
        // The nearest to the network first; one a sentier fails to
        // reach waits until the network has come nearer to it.
        struct Waiting {
            Village site;
            f32 failedAt; // its distance to the network when it failed
        };
        vector<Waiting> waiting;
        for (const Village& v : fresh) {
            waiting.push_back({ v, 1.0e30f });
        }
        for (;;) {
            network.survey();
            size_t pick = waiting.size();
            f32 nearest = 1.0e30f;
            for (size_t k = 0; k < waiting.size(); ++k) {
                const f32 d = network.distanceAt(waiting[k].site.x, waiting[k].site.z);
                if (d < nearest && d < waiting[k].failedAt - network.cellSize()) {
                    nearest = d;
                    pick = k;
                }
            }
            if (pick == waiting.size()) {
                break;
            }
            if (network.link(waiting[pick].site)) {
                out.hamlets.push_back(waiting[pick].site);
                waiting.erase(waiting.begin() +
                              static_cast<std::ptrdiff_t>(pick));
            } else {
                waiting[pick].failedAt = nearest;
            }
        }
        if (waiting.empty()) {
            break;
        }
        for (const Waiting& w : waiting) {
            barred.push_back({ w.site.x, w.site.z });
        }
    }
    out.sentiers = std::move(network.sentiers());
    f32 total = 0.0f;
    for (const MapPath& path : out.sentiers) {
        total += path.length;
    }
    LOG_INFO("sentiers: {} routed again to keep clear of a stretch, {} crowded "
             "point(s) left",
             network.rerouted(), network.crowdedLeft());
    LOG_INFO("hamlets: {} standing after {} round(s), {} site(s) out of reach; "
             "{} sentiers, {:.1f} km",
             out.hamlets.size(), rounds, barred.size(), out.sentiers.size(),
             total * 0.001f);
    return out;
}

} // namespace render::terraingen
