#include "engine/core/DetMath.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/terrain/generation/Settlements.hpp"
#include "engine/terrain/generation/PathRouting.hpp"

#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <utility>

#include <glm/glm.hpp>

#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/terrain/generation/FloodHeap.hpp"
#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/GridOps.hpp"

namespace render::terraingen {

using namespace pathing;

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

vector<MapPath> routeVillagePaths(const GridSpec& window,
                                  const vector<f32>& ground,
                                  const HydrologyResult& hydro, f32 seaLevel,
                                  f32 minX, f32 minZ, f32 size,
                                  const vector<Village>& villages,
                                  const FinalizeParams& params,
                                  const GroundRead& fine,
                                  const vector<PathGate>& gates,
                                  const std::atomic<bool>* cancel) {
    vector<MapPath> out;
    if (params.villagePathReach <= 0.0f || villages.empty() ||
        (villages.size() < 2 && gates.empty())) {
        return out;
    }
    RouteField field =
        routeField(window, ground, hydro, seaLevel, minX, minZ, size, params);
    field.cancel = cancel;
    if (fine) {
        surveyFine(field, fine, minX, minZ, size);
    }
    const f32 gradeMax = glm::max(params.pathGradeMax, 0.02f);
    const auto dist = [&](size_t a, size_t b) {
        return dmath::hypot(villages[a].x - villages[b].x,
                          villages[a].z - villages[b].z);
    };
    // The links, in the order the paths come out: village to village.
    vector<std::pair<size_t, size_t>> links;
    for (size_t a = 0; a < villages.size(); ++a) {
        for (size_t b = a + 1; b < villages.size(); ++b) {
            const f32 d = dist(a, b);
            if (d > params.villagePathReach || villages[a].hamlet ||
                villages[b].hamlet) {
                continue;
            }
            bool between = false;
            for (size_t k = 0; k < villages.size() && !between; ++k) {
                between = k != a && k != b && !villages[k].hamlet &&
                          dist(a, k) < d && dist(b, k) < d;
            }
            if (!between) {
                links.push_back({ a, b });
            }
        }
    }
    // A route keeps out of the band of the map's lines, where no bench
    // is cut.
    constexpr f32 kInset = kMapLineBand;
    const f32 goalRadius = 2.0f * field.step;
    const Walker walker { gradeMax, params.pathOverGrade, params.pathTurnCost,
                          glm::max(params.routeGradeBaseline, 1.0f),
                          params.routeHairpinCost, params.pathSteepMax,
                          params.pathCutMax };
    // The route of a link: the two ends' window grown by the margin,
    // kept inside the rect.
    const auto route = [&](size_t a, Vec2 goal, const Laid* laid,
                           const vector<f32>* crowd = nullptr) {
        const Village& va = villages[a];
        return routeCells(
            field, walker, va.x, va.z,
            glm::max(glm::min(va.x, goal.x) - params.routeMargin, minX + kInset),
            glm::max(glm::min(va.z, goal.y) - params.routeMargin, minZ + kInset),
            glm::min(glm::max(va.x, goal.x) + params.routeMargin, minX + size - kInset),
            glm::min(glm::max(va.z, goal.y) + params.routeMargin, minZ + size - kInset),
            [&](i32 row, i32 c) {
                return glm::max(dmath::hypot(field.x(static_cast<u32>(c)) - goal.x,
                                           field.z(static_cast<u32>(row)) - goal.y) -
                                    goalRadius,
                                0.0f);
            },
            laid, crowd);
    };
    const auto lengthOf = [](const MapPath& path) {
        f32 length = 0.0f;
        for (size_t k = 1; k < path.points.size(); ++k) {
            length += dmath::hypot(path.points[k].x - path.points[k - 1].x,
                                 path.points[k].z - path.points[k - 1].z);
        }
        return length;
    };
    f32 total = 0.0f, shared = 0.0f;
    u32 crossings = 0;
    // The network is ONE: the links are routed in turn, the shortest
    // first, and each walks the paths already laid wherever they
    // serve it — the same line at the same level, not a line of its
    // own a few meters off at a level of its own (two benches side
    // by side or across one another are a wall between them). Where
    // it leaves a laid path or joins one, its own stretch starts
    // and ends ON that path's point, at its level.
    std::stable_sort(links.begin(), links.end(),
                     [&](const auto& l, const auto& r) {
                         return dist(l.first, l.second) < dist(r.first, r.second);
                     });
    Laid laid;
    laid.cost = params.pathLaidCost;
    laid.path.assign(field.h.size(), kNoPath);
    laid.point.assign(field.h.size(), 0);
    // A link's line on a route: the laid paths' points where it
    // walks them, stretches of its own between.
    struct Composed {
        MapPath path;
        DeepCut deepCut;
        // The cells of its own stretches and their points on its line.
        vector<std::pair<u32, u32>> ownCells;
        f32 shared { 0.0f };
    };
    const auto compose = [&](size_t a, size_t to, Vec2 end,
                             const f32* endLevel, const vector<u32>& cells) {
        Composed made;
        MapPath& path = made.path;
        path.from = static_cast<u32>(a);
        path.to = static_cast<u32>(to);
        DeepCut& deepCut = made.deepCut;
        vector<std::pair<u32, u32>>& ownCells = made.ownCells;
        // The stretch being gathered: its cells, where it starts.
        vector<u32> own;
        Vec2 from { villages[a].x, villages[a].z };
        f32 fromLevel = 0.0f;
        bool pinned = false;
        const auto closeOwn = [&](Vec2 to, const f32* toLevel) {
            if (own.empty() && glm::distance(from, to) < 0.5f) {
                return;
            }
            vector<u32> cellPoint;
            const MapPath piece = tracePath(
                field, window, ground, villages, own, from, to,
                pinned ? &fromLevel : nullptr, toLevel, gradeMax,
                params.pathCutMax, params.pathSteepMax, 0.0f, &deepCut,
                &cellPoint);
            // The stretch starts on the point the line stands on.
            const size_t skip = path.points.empty() ? 0 : 1;
            const u32 base = static_cast<u32>(path.points.size() - skip);
            for (size_t k = 0; k < own.size(); ++k) {
                ownCells.push_back({ own[k], base + cellPoint[k] });
            }
            path.points.insert(path.points.end(), piece.points.begin() + skip,
                               piece.points.end());
            path.wet.insert(path.wet.end(), piece.wet.begin() + skip,
                            piece.wet.end());
            path.crossings.insert(path.crossings.end(),
                                  piece.crossings.begin(),
                                  piece.crossings.end());
            own.clear();
        };
        for (size_t i = 0; i < cells.size();) {
            const u32 on = laid.path[cells[i]];
            if (on == kNoPath) {
                own.push_back(cells[i++]);
                continue;
            }
            // The run walked on that path: its cells while their
            // points follow one another, a cell or two off the line
            // (a corner cut) taken with it.
            size_t last = i;
            for (;;) {
                size_t next = last + 1;
                while (next < cells.size() && next <= last + 3 &&
                       laid.path[cells[next]] == kNoPath) {
                    ++next;
                }
                if (next >= cells.size() || next > last + 3 ||
                    laid.path[cells[next]] != on) {
                    break;
                }
                const u32 p = laid.point[cells[last]];
                const u32 q = laid.point[cells[next]];
                if ((p > q ? p - q : q - p) >
                    Laid::kFollow * static_cast<u32>(next - last)) {
                    break;
                }
                last = next;
            }
            const MapPath& trunk = out[on];
            const u32 first = laid.point[cells[i]];
            const u32 end = laid.point[cells[last]];
            closeOwn({ trunk.points[first].x, trunk.points[first].z },
                     &trunk.points[first].y);
            const size_t before = path.points.size();
            for (u32 k = first;; k += end > first ? 1u : 0xffffffffu) {
                if (path.points.empty() ||
                    glm::distance(path.points.back(), trunk.points[k]) > 0.01f) {
                    path.points.push_back(trunk.points[k]);
                    path.wet.push_back(trunk.wet[k]);
                }
                if (k == end) {
                    break;
                }
            }
            for (size_t k = glm::max<size_t>(before, 1); k < path.points.size();
                 ++k) {
                made.shared +=
                    dmath::hypot(path.points[k].x - path.points[k - 1].x,
                               path.points[k].z - path.points[k - 1].z);
            }
            from = { trunk.points[end].x, trunk.points[end].z };
            fromLevel = trunk.points[end].y;
            pinned = true;
            i = last + 1;
        }
        closeOwn(end, endLevel);
        path.length = lengthOf(path);
        return made;
    };
    // A line that crowds another stretch is routed again, the spot
    // priced: the try with the fewest crowded points stands.
    Traces traces;
    Crowd crowd { .cost = params.routeCrowdCost };
    const auto pathOf = [&](u32 id) -> const MapPath& { return out[id]; };
    // The gates, once the villages are linked: each to the village
    // nearest to it, the nearest gate first — a link past
    // villages.size() is a gate's. Its route stays out of the
    // lines' band; its line crosses the band straight to the gate.
    {
        vector<std::pair<f32, std::pair<size_t, size_t>>> leaving;
        for (size_t g = 0; g < gates.size(); ++g) {
            size_t nearest = villages.size();
            f32 best = 1.0e30f;
            for (size_t a = 0; a < villages.size(); ++a) {
                const f32 d = dmath::hypot(villages[a].x - gates[g].x,
                                         villages[a].z - gates[g].z);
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
                         [](const auto& l, const auto& r) {
                             return l.first < r.first;
                         });
        for (const auto& link : leaving) {
            links.push_back(link.second);
        }
    }
    u32 again = 0, gone = 0, round = 0;
    size_t left = 0;
    // The villages a laid path joins, by way of others or not.
    vector<size_t> group(villages.size());
    for (size_t v = 0; v < group.size(); ++v) {
        group[v] = v;
    }
    const auto groupOf = [&](size_t v) {
        while (group[v] != v) {
            group[v] = group[group[v]];
            v = group[v];
        }
        return v;
    };
    // Lays a link's path. A line whose own level holds a wall is
    // routed again like one that crowds a stretch; with `hold`, a
    // village link still walled is not laid (Walled, the wall in
    // `wallAt`).
    enum class Link { Laid, NoWay, Walled };
    const auto lay = [&](size_t a, size_t b, bool hold, Vec2& wallAt) {
        const u32 index = static_cast<u32>(out.size());
        const PathGate* gate =
            b >= villages.size() ? &gates[b - villages.size()] : nullptr;
        const Vec2 goal = gate != nullptr
                              ? Vec2 { gate->x, gate->z }
                              : Vec2 { villages[b].x, villages[b].z };
        // A gate is reached from the point facing it inside the
        // band: the line crosses the band straight, on the ground
        // the gate was read on.
        const Vec2 reach =
            gate != nullptr
                ? glm::clamp(goal, Vec2 { minX + kInset, minZ + kInset },
                             Vec2 { minX + size - kInset, minZ + size - kInset })
                : goal;
        Composed best;
        vector<Vec2> bestWalls;
        size_t bestCrowded = 0;
        size_t fewest = ~size_t { 0 };
        for (u32 attempt = 0; attempt <= params.routeCrowdTries; ++attempt) {
            const vector<u32> cells =
                route(a, reach, &laid, attempt > 0 ? &crowd.price : nullptr);
            if (cells.size() < 2) {
                break;
            }
            Composed made = compose(a, gate != nullptr ? a : b, goal,
                                    gate != nullptr ? &gate->level : nullptr,
                                    cells);
            vector<Vec2> spots =
                crowdedSpots(made.path, index, traces, pathOf, params);
            const size_t crowded = spots.size();
            vector<Vec2> walls = wallSpots(made.path);
            spots.insert(spots.end(), walls.begin(), walls.end());
            if (spots.size() < fewest) {
                fewest = spots.size();
                bestCrowded = crowded;
                bestWalls = std::move(walls);
                best = std::move(made);
            }
            if (spots.empty()) {
                break;
            }
            again += attempt == 0;
            crowd.raise(field, spots, attempt + 1);
        }
        crowd.clear();
        if (fewest == ~size_t { 0 }) {
            if (gate != nullptr) {
                LOG_INFO("village paths: no way to the gate at ({:.0f}, {:.0f})",
                         gate->x, gate->z);
            }
            return Link::NoWay;
        }
        if (hold && gate == nullptr && !bestWalls.empty()) {
            wallAt = bestWalls.front();
            return Link::Walled;
        }
        if (!bestWalls.empty()) {
            LOG_INFO("village paths: the only way from village {} to {} holds "
                     "{} wall(s), the first at ({:.0f}, {:.0f})",
                     a, gate != nullptr ? "its gate" : "its neighbour",
                     bestWalls.size(), bestWalls.front().x, bestWalls.front().y);
        }
        if (gate != nullptr) {
            ++gone;
            LOG_INFO("village paths: village {} leaves the map at ({:.0f}, "
                     "{:.0f}), level {:.1f} m, by {:.0f} m of path",
                     a, gate->x, gate->z, gate->level, best.path.length);
        } else {
            group[groupOf(a)] = groupOf(b);
        }
        left += bestCrowded;
        shared += best.shared;
        logDeepCut(best.path, best.deepCut);
        for (const auto& [cell, point] : best.ownCells) {
            if (laid.path[cell] == kNoPath) {
                laid.path[cell] = index;
                laid.point[cell] = point;
            }
        }
        traces.add(index, best.path);
        out.push_back(std::move(best.path));
        return Link::Laid;
    };
    // The walled links wait for the others: one whose villages the
    // network joins anyway is not laid — the walker goes round, the
    // village in sight above or below; one that is the only way
    // stands, wall and all.
    struct Walled {
        size_t a, b;
        Vec2 at;
    };
    vector<Walled> walled;
    for (const auto& [a, b] : links) {
        Vec2 at { 0.0f };
        if (lay(a, b, true, at) == Link::Walled) {
            walled.push_back({ a, b, at });
        }
    }
    for (const Walled& link : walled) {
        if (groupOf(link.a) == groupOf(link.b)) {
            ++round;
            LOG_INFO("village paths: no path from village {} to village {} "
                     "({:.0f} m apart) — a wall at ({:.0f}, {:.0f}), the way "
                     "goes round by the others",
                     link.a, link.b, dist(link.a, link.b), link.at.x, link.at.y);
            continue;
        }
        Vec2 at { 0.0f };
        lay(link.a, link.b, false, at);
    }
    LOG_INFO("village paths: {} walled link(s), {} left to the way round",
             walled.size(), round);
    LOG_INFO("village paths: {} link(s) routed again to keep clear of a "
             "stretch, {} crowded point(s) left; {} of {} gate(s) linked",
             again, left, gone, gates.size());
    for (const MapPath& path : out) {
        total += path.length;
        crossings += static_cast<u32>(path.crossings.size());
    }
    LOG_INFO("village paths: {:.1f} km walked by more than one link",
             shared * 0.001f);
    LOG_INFO("village paths: {} routed, {:.1f} km, {} course crossings",
             out.size(), total * 0.001f, crossings);
    return out;
}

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
    const f32 gradeMax = glm::max(params.sentierGradeMax, 0.02f);
    const Walker walker { gradeMax, params.sentierOverGrade,
                          params.sentierTurnCost,
                          glm::max(params.routeGradeBaseline, 1.0f),
                          params.routeHairpinCost, params.sentierSteepMax,
                          params.sentierCutMax };
    constexpr u32 kNone = 0xffffffffu;
    // A route keeps out of the band of the map's lines, where no bench
    // is cut.
    constexpr f32 kInset = kMapLineBand;
    // How far past its goal's distance a sentier may look for its way.
    constexpr f32 kSearchMargin = 500.0f;
    // The chamfer distance overshoots the crow's by a few percent: held
    // under it, as the route's heuristic must be.
    constexpr f32 kChamferUnder = 0.9f;
    // The network a sentier may join: a point per cell, and the
    // settlement whose heart it is (kNone on a path).
    struct Goal {
        Vec3 at;
        u32 site;
    };
    vector<Goal> goals;
    vector<u32> goalOf(field.h.size(), kNone);
    vector<u8> mask(field.h.size(), 0);
    vector<f32> toGoal;
    // Every site standing so far: the villages, then the hamlets.
    vector<Village> sites = villages;
    const auto addGoal = [&](const Vec3& at, u32 site) {
        const u32 cell = field.cellAt(at.x, at.z);
        if (goalOf[cell] == kNone || site != kNone) {
            goalOf[cell] = static_cast<u32>(goals.size());
            goals.push_back({ at, site });
            mask[cell] = 1;
        }
    };
    const auto addPath = [&](const MapPath& path) {
        for (size_t k = 0; k < path.points.size(); ++k) {
            if (!path.wet[k]) {
                addGoal(path.points[k], kNone);
            }
        }
    };
    const auto addHeart = [&](u32 index) {
        const Village& v = sites[index];
        f32 weight = 0.0f;
        addGoal({ v.x, villageGroundAt(v, v.x, v.z, weight), v.z }, index);
    };
    const auto survey = [&] {
        toGoal = distanceTo(mask, field.n, field.step);
        for (f32& d : toGoal) {
            d *= kChamferUnder;
        }
    };
    for (const MapPath& path : paths) {
        addPath(path);
    }
    for (u32 i = 0; i < villages.size(); ++i) {
        addHeart(i);
    }
    // The lines a sentier keeps clear of: the paths, then the sentiers.
    Traces traces;
    Crowd crowd { .cost = params.routeCrowdCost };
    for (u32 k = 0; k < paths.size(); ++k) {
        traces.add(k, paths[k]);
    }
    const auto pathOf = [&](u32 id) -> const MapPath& {
        return id < paths.size() ? paths[id] : out.sentiers[id - paths.size()];
    };
    u32 again = 0;
    size_t left = 0;
    // Links a hamlet to the network; false when no sentier reaches it.
    const auto link = [&](const Village& v) {
        const u32 index = static_cast<u32>(sites.size());
        const f32 nearest = toGoal[field.cellAt(v.x, v.z)];
        sites.push_back(v);
        if (nearest > 1.0e8f) {
            // Nothing to join yet: the others come to it.
            addHeart(index);
            return true;
        }
        const f32 span = nearest / kChamferUnder + kSearchMargin;
        // Its way and its line; a line that crowds another stretch is
        // routed again, the spot priced (crowdedSpots).
        bool reached = false;
        MapPath path;
        DeepCut deepCut;
        Goal goal {};
        const char* why = "no way to the network";
        // In sight of the network and no walkable way to it.
        bool apart = false;
        const u32 self = static_cast<u32>(paths.size() + out.sentiers.size());
        size_t fewest = ~size_t { 0 };
        size_t crowdedLeft = 0, wallsLeft = 0;
        for (u32 attempt = 0; attempt <= params.routeCrowdTries; ++attempt) {
            const vector<u32> cells = routeCells(
                field, walker, v.x, v.z, glm::max(v.x - span, minX + kInset),
                glm::max(v.z - span, minZ + kInset),
                glm::min(v.x + span, minX + size - kInset),
                glm::min(v.z + span, minZ + size - kInset),
                [&](i32 row, i32 c) {
                    return toGoal[static_cast<size_t>(row) * field.n +
                                  static_cast<size_t>(c)];
                },
                nullptr, attempt > 0 ? &crowd.price : nullptr);
            if (cells.size() < 2 || goalOf[cells.back()] == kNone) {
                break;
            }
            const Goal joined = goals[goalOf[cells.back()]];
            DeepCut cut;
            MapPath line = tracePath(field, window, ground, sites, cells,
                                     { v.x, v.z }, { joined.at.x, joined.at.z },
                                     nullptr, &joined.at.y, gradeMax,
                                     params.sentierCutMax, params.sentierSteepMax,
                                     kRouteTexel, &cut);
            line.from = index;
            line.to = joined.site == kNone ? index : joined.site;
            line.tier = 0;
            vector<Vec2> spots = crowdedSpots(line, self, traces, pathOf, params);
            const size_t crowded = spots.size();
            const vector<Vec2> walls = wallSpots(line);
            spots.insert(spots.end(), walls.begin(), walls.end());
            if (spots.size() < fewest) {
                fewest = spots.size();
                crowdedLeft = crowded;
                wallsLeft = walls.size();
                path = std::move(line);
                deepCut = cut;
                goal = joined;
                reached = true;
            }
            if (spots.empty()) {
                break;
            }
            again += attempt == 0;
            crowd.raise(field, spots, attempt + 1);
        }
        crowd.clear();
        if (reached) {
            // No sentier walks around the country to get there; the
            // way it needs to climb at its grade is no way round.
            const f32 crow =
                glm::max(dmath::hypot(goal.at.x - v.x, goal.at.z - v.z),
                         std::abs(path.points.front().y - goal.at.y) / gradeMax);
            if (path.length > params.sentierDetourMax * crow) {
                reached = false;
                why = "too long a way round";
            } else if (params.sentierDeepMax > 0.0f &&
                       deepCut.length > params.sentierDeepMax) {
                // No one cuts a sentier through the rock.
                reached = false;
                apart = true;
                why = "a way cut too deep for a sentier";
            } else if (wallsLeft > 0) {
                // Nor up a wall.
                reached = false;
                apart = true;
                why = "a wall across its sentier";
            }
            if (!reached) {
                LOG_INFO("hamlets: the site at ({:.0f}, {:.0f}) — {} ({:.0f} m "
                         "of sentier for {:.0f} m)",
                         v.x, v.z, why, path.length, crow);
            } else {
                logDeepCut(path, deepCut);
            }
        } else {
            LOG_INFO("hamlets: the site at ({:.0f}, {:.0f}) — {} ({:.0f} m from "
                     "the network)",
                     v.x, v.z, why, nearest / kChamferUnder);
        }
        if (!reached && apart) {
            // It stands all the same, without a sentier: the walker sees
            // it above or below and finds the way. No sentier joins a
            // place none leaves: it is no goal of the network.
            LOG_INFO("hamlets: the hamlet at ({:.0f}, {:.0f}) stands without a "
                     "sentier",
                     v.x, v.z);
            return true;
        }
        if (!reached) {
            sites.pop_back();
            return false;
        }
        left += crowdedLeft;
        addPath(path);
        addHeart(index);
        traces.add(self, path);
        out.sentiers.push_back(std::move(path));
        return true;
    };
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
            survey();
            size_t pick = waiting.size();
            f32 nearest = 1.0e30f;
            for (size_t k = 0; k < waiting.size(); ++k) {
                const f32 d = toGoal[field.cellAt(waiting[k].site.x,
                                                  waiting[k].site.z)];
                if (d < nearest && d < waiting[k].failedAt - field.step) {
                    nearest = d;
                    pick = k;
                }
            }
            if (pick == waiting.size()) {
                break;
            }
            if (link(waiting[pick].site)) {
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
    f32 total = 0.0f;
    for (const MapPath& path : out.sentiers) {
        total += path.length;
    }
    LOG_INFO("sentiers: {} routed again to keep clear of a stretch, {} crowded "
             "point(s) left",
             again, left);
    LOG_INFO("hamlets: {} standing after {} round(s), {} site(s) out of reach; "
             "{} sentiers, {:.1f} km",
             out.hamlets.size(), rounds, barred.size(), out.sentiers.size(),
             total * 0.001f);
    return out;
}

} // namespace render::terraingen
