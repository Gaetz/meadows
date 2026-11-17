#include "engine/terrain/generation/MapHydrology.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <queue>
#include <string>

#include <glm/glm.hpp>

#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/GridOps.hpp"

namespace render::terraingen {

f32 MapGroundSampler::at(f32 x, f32 z) const {
    const f32 s1 = bilinearWorld(mapS1.sim, mapS1.eroded, x, z);
    // Among the covering slices, the one holding the point
    // DEEPEST inside wins: a slice's outer kFineErosionHalo ring
    // is edge-effect territory (sampling it flooded a buried
    // lake 40 m under the owner slice's real ground, measured on
    // a slice line).
    const FinalizeResult* best = nullptr;
    f32 bestMargin = -1.0e9f;
    for (const FinalizeResult* g : groundSlices) {
        if (!g || g->height.empty()) {
            continue;
        }
        const GridSpec& fs = g->fineSpec;
        const f32 maxX =
            fs.originX + static_cast<f32>(fs.n - 1) * fs.texelSize;
        const f32 maxZ =
            fs.originZ + static_cast<f32>(fs.n - 1) * fs.texelSize;
        const f32 margin = glm::min(
            glm::min(x - fs.originX, maxX - x),
            glm::min(z - fs.originZ, maxZ - z));
        if (margin < 0.0f) {
            continue;
        }
        if (margin > bestMargin) {
            bestMargin = margin;
            best = g;
        }
    }
    const f32 inner = best
                          ? bilinearWorld(best->fineSpec,
                                          best->height, x, z)
                          : s1;
    const f32 dOut = glm::max(
        glm::max(mapMinX - x, x - (mapMinX + mapSize)),
        glm::max(mapMinZ - z, z - (mapMinZ + mapSize)));
    if (dOut <= 0.0f) {
        return inner;
    }
    // Past the rect: a cached NEIGHBOUR map's published final
    // ground is truer than our own halo or the stage-1 — the
    // shared margin's basins then resolve on the terrain both
    // maps actually publish (the remaining water seam at lines).
    // Documented impurity: the margin water refines with the bake
    // order; a map baked alone stays bit-exact.
    for (const render::TerrainRegion& nr : neighbourRegions) {
        const f32 fx = (x - nr.originX) / nr.texelSize;
        const f32 fz = (z - nr.originZ) / nr.texelSize;
        if (fx < 0.0f || fz < 0.0f ||
            fx > static_cast<f32>(nr.width) - 1.001f ||
            fz > static_cast<f32>(nr.height) - 1.001f) {
            continue;
        }
        const u32 c = static_cast<u32>(fx);
        const u32 r = static_cast<u32>(fz);
        const f32 tx = fx - static_cast<f32>(c);
        const f32 tz = fz - static_cast<f32>(r);
        const auto nrAt = [&](u32 cc, u32 rr) {
            return nr.heights[static_cast<size_t>(rr) * nr.width +
                              cc];
        };
        const f32 nH = glm::mix(
            glm::mix(nrAt(c, r), nrAt(c + 1, r), tx),
            glm::mix(nrAt(c, r + 1), nrAt(c + 1, r + 1), tx), tz);
        return glm::mix(inner, nH,
                        glm::smoothstep(0.0f, 96.0f, dOut));
    }
    if (!best) {
        return s1;
    }
    const f32 w = 1.0f - glm::smoothstep(0.0f, 192.0f, dOut);
    return glm::mix(s1, inner, w);
}

namespace {

// The water sits JUST UNDER the lowest fine ground of its
// footprint (ribbon + carve shoulder): nothing beyond the
// ribbon edge may stay below the waterline. A 5-point
// longitudinal min covers the texel rows between points (~8 m
// spacing) and absorbs sampling jitter; the pits it would
// have dragged along in a clamp-only pass are bridged by the
// pooling fill instead.
constexpr f32 kEdgeTuck = 0.2f;
// Ceiling of the fill (HydrologyParams::poolMaxDepth): no point's
// water may stand more than a pond's depth above the LOWEST fine
// floor upstream of it — the no-floating invariant. A course routed
// along a fine ridge the window never saw (its fine floor RISES
// downstream by tens of metres) is tunneled at the upstream valley
// level instead of pooling the whole upstream valley into a floating
// sheet — a plain routing-level ceiling was measured 38 m above the
// valley floor on such a reach; the gorge cut (cutGorges) then opens
// the ground down to the tunnelled water. The slow recovery keeps one
// deep mis-sampled pit from dragging its penalty kilometres
// downstream (the lesson of the old through-cut).
constexpr f32 kBoundRecover = 0.01f;  // m per m of course

// A course's mouth within confluence reach of another course drains
// INTO it: `receiver` is that course (-1 = free mouth), `recvIdx` the
// receiver point the mouth lands on.
struct JunctionLink {
    i32 receiver { -1 };
    size_t recvIdx { 0 };
};

// The re-leveling state shared by the passes below: the hydrology
// being corrected, the fine ground sampler, the per-course envelopes
// and the junction graph. One member function per pass; the driver
// (relevelMapHydrology) runs them in the fixed order of
// kRelevelPasses.
//
// INVARIANT — the envelopes (floors, bounds, lakeLvls, oldSurfaces)
// and the junction graph (links, order) are built ONCE, from the
// courses and lakes as they stand after the lake re-seat, and are
// FROZEN from then on: the pool discovery adds lakes and lowers
// levels, the later passes move surfaces and half-widths, yet every
// clamp keeps reading the envelopes of that state. Rebuilding them
// mid-chain changes the published profiles.
struct HydroReleveling {
    const TileBakeParams& params;
    const HydrologyParams& hydrology; // params.hydrology + seaLevel
    const MapGroundSampler& ground;   // phase-A ground, pre-pierce
    const vector<f32>& preGround;     // window ground before piercing
    MapHydrology& out;
    vector<River>& rivers; // = out.hydro.rivers
    const size_t riverCount;
    const f32 winMaxX;
    const f32 winMaxZ;

    // Per-course envelopes (see the invariant above).
    vector<vector<f32>> floors;      // 5-point footprint floor
    vector<vector<f32>> bounds;      // slope-limited fill ceiling
    vector<vector<f32>> lakeLvls;    // covering accepted-lake level
    vector<vector<f32>> oldSurfaces; // routed surface, pre-rebuild
    vector<JunctionLink> links;
    vector<size_t> order; // receivers before their tributaries

    HydroRelevelStats stats;

    HydroReleveling(const TileBakeParams& p, const HydrologyParams& h,
                    const MapGroundSampler& g, const vector<f32>& pre,
                    MapHydrology& o)
        : params(p), hydrology(h), ground(g), preGround(pre), out(o),
          rivers(o.hydro.rivers), riverCount(o.hydro.rivers.size()),
          winMaxX(o.window.originX +
                  static_cast<f32>(o.window.n - 1) * o.window.texelSize),
          winMaxZ(o.window.originZ +
                  static_cast<f32>(o.window.n - 1) * o.window.texelSize) {
    }

    // The fine ground the carves will see: the phase-A ground plus
    // the pierce notches (which exist only as a window delta until
    // phase C transfers them, applyPierceDelta — the same carve-only
    // transfer is sampled here). Reads out.pierceDelta LIVE, so the
    // gorge cut's own notches feed the courses cut after them.
    f32 fineAt(f32 x, f32 z) const;

    void recenterCourses();
    void retraceBuriedRuns();
    void reseatWindowLakes();
    void joinTributariesEarly();
    void buildEnvelopes();
    void linkTributaries();
    void fillProfiles();
    void discoverPools();
    void coalesceCascades();
    void capSlopes();
    void smoothProfiles();
    void narrowSteep();
    void fitValleys();
    void reclampTributaries();
    void softenMapSeams();
    void reseatPonds();
    void dropRapidsFords();
    void cutGorges();
    void seatHangingRuns();

    // The bake-time witness (TileBakeParams::witness): the course point
    // nearest it, logged with the fine ground across it after a pass
    // (dumpWitness), and the index of river r's point under it within
    // kWitnessReach, for the passes that log their decision there (-1
    // when the river passes nowhere near).
    void dumpWitness(const char* stage) const;
    i64 witnessPoint(size_t r) const;

    // The fleuve points whose valley floor lies BESIDE the ribbon
    // (censusFleuveValleys): logged after a pass.
    void censusFleuveValleys(const char* stage) const;
};

f32 HydroReleveling::fineAt(f32 x, f32 z) const {
    f32 g = ground.at(x, z);
    if (!out.pierceDelta.empty() && x >= out.window.originX &&
        x <= winMaxX && z >= out.window.originZ && z <= winMaxZ) {
        const f32 d = bilinearWorld(out.window, out.pierceDelta, x, z);
        if (d < -0.01f) {
            g += d;
        }
    }
    return g;
}

// Lateral re-centering: the window routed ~20% of points along
// fine-terrain walls — the axis ground sits metres above the
// groove the footprint min finds, so the course is buried and
// its water invisible. Each point drifts toward the LOWEST
// fine sample of its own footprint, in small SMOOTHED steps
// (a raw 1-step snap crenellated the polylines — v98). Ends,
// junction tails and points under a sheet stay put. The gate
// is per-river and HARD: if any turn ends sharper than 45°,
// the river's shift is rolled back whole.
// A rise of this much over the axis ground, outward across a
// footprint, is a wall: the samples beyond belong to another valley
// (floorStopsAtWalls).
constexpr f32 kFloorWallRise = 8.0f;

void HydroReleveling::recenterCourses() {
    constexpr i32 kRecenterPasses = 10;
    const bool stopAtWalls = params.finalize.floorStopsAtWalls;
    constexpr f32 kRecenterStep = 4.0f; // m per smoothed pass
    constexpr f32 kKinkGateCos = 0.70710678f; // 45 degrees
    vector<f32> prePos;
    for (const River& river : rivers) {
        for (const RiverPoint& pt : river.points) {
            prePos.push_back(pt.x);
            prePos.push_back(pt.z);
        }
    }
    const auto underAnyLake = [&](f32 x, f32 z) {
        for (const Lake& lake : out.hydro.lakes) {
            if (lake.covers(x, z)) {
                return true;
            }
        }
        return false;
    };
    vector<f32> want;
    vector<f32> smooth;
    vector<f32> backupX;
    vector<f32> backupZ;
    for (River& river : rivers) {
        const size_t count = river.points.size();
        if (count < 9) {
            continue;
        }
        backupX.resize(count);
        backupZ.resize(count);
        for (size_t i = 0; i < count; ++i) {
            backupX[i] = river.points[i].x;
            backupZ[i] = river.points[i].z;
        }
        // The perpendicular frame is FROZEN on the original
        // polyline: recomputing it from already-shifted
        // neighbours fed the shift back into the frame and
        // folded the line into hairpins (measured: 174/176
        // rivers rolled back by the kink gate).
        vector<f32> perpX(count, 0.0f);
        vector<f32> perpZ(count, 0.0f);
        for (size_t i = 1; i + 1 < count; ++i) {
            const f32 dx = backupX[i + 1] - backupX[i - 1];
            const f32 dz = backupZ[i + 1] - backupZ[i - 1];
            const f32 len = std::sqrt(dx * dx + dz * dz);
            if (len > 0.5f) {
                perpX[i] = -dz / len;
                perpZ[i] = dx / len;
            }
        }
        for (i32 pass = 0; pass < kRecenterPasses; ++pass) {
            want.assign(count, 0.0f);
            for (size_t i = 3; i + 3 < count; ++i) {
                const RiverPoint& pt = river.points[i];
                if (underAnyLake(pt.x, pt.z)) {
                    continue;
                }
                const f32 px = perpX[i];
                const f32 pz = perpZ[i];
                if (px == 0.0f && pz == 0.0f) {
                    continue;
                }
                const f32 axisG = fineAt(pt.x, pt.z);
                f32 bestG = axisG;
                f32 bestD = 0.0f;
                // Outward each side, stopped at a wall
                // (floorStopsAtWalls): the groove of THIS valley.
                for (const f32 dir : { -1.0f, 1.0f }) {
                    for (const f32 off : { 0.5f, 0.75f, 1.0f, 1.2f, 1.4f }) {
                        const f32 d = dir * off * pt.halfWidth;
                        const f32 g = fineAt(pt.x + px * d,
                                             pt.z + pz * d);
                        if (stopAtWalls && g > axisG + kFloorWallRise) {
                            break;
                        }
                        if (g < bestG - 0.01f) {
                            bestG = g;
                            bestD = d;
                        }
                    }
                }
                // Converge instead of marching: only a point
                // whose AXIS stands clearly above its groove
                // moves (the buried family), and the pull
                // fades out as it reaches the floor — on a
                // plain monotone flank the min sits forever
                // at the footprint edge and an ungated pull
                // walked the course downhill without end.
                const f32 gain = glm::clamp(
                    (axisG - bestG - 1.0f) / 3.0f, 0.0f,
                    1.0f);
                want[i] = bestD * gain;
            }
            // Wide smoothing (~+-25 m): sign flips in the
            // raw targets are what crenellates the line.
            smooth = want;
            for (i32 s = 0; s < 3; ++s) {
                vector<f32> next = smooth;
                for (size_t i = 3; i + 3 < count; ++i) {
                    f32 acc = 0.0f;
                    for (i32 o = -3; o <= 3; ++o) {
                        acc += smooth[i + o];
                    }
                    next[i] = acc / 7.0f;
                }
                smooth.swap(next);
            }
            for (size_t i = 3; i + 3 < count; ++i) {
                RiverPoint& pt = river.points[i];
                const f32 step =
                    glm::clamp(smooth[i], -kRecenterStep,
                               kRecenterStep);
                pt.x += perpX[i] * step;
                pt.z += perpZ[i] * step;
            }
        }
        // Kink gate, SURGICAL: only the points around a
        // too-sharp turn fall back to the original line (the
        // restored set grows monotonically, so the loop
        // terminates — worst case the whole river reverts).
        // An all-or-nothing gate threw away every clean reach
        // of a river for one fold (90/176 rivers, measured).
        for (i32 guard = 0; guard < 64; ++guard) {
            bool dirty = false;
            for (size_t i = 1; i + 1 < count; ++i) {
                const f32 ax = river.points[i].x -
                               river.points[i - 1].x;
                const f32 az = river.points[i].z -
                               river.points[i - 1].z;
                const f32 bx2 = river.points[i + 1].x -
                                river.points[i].x;
                const f32 bz2 = river.points[i + 1].z -
                                river.points[i].z;
                const f32 la = std::sqrt(ax * ax + az * az);
                const f32 lb =
                    std::sqrt(bx2 * bx2 + bz2 * bz2);
                if (la < 0.1f || lb < 0.1f) {
                    continue;
                }
                if ((ax * bx2 + az * bz2) / (la * lb) >=
                    kKinkGateCos) {
                    continue;
                }
                bool changed = false;
                for (size_t k = (i >= 4 ? i - 4 : 0);
                     k <= glm::min(i + 4, count - 1); ++k) {
                    if (river.points[k].x != backupX[k] ||
                        river.points[k].z != backupZ[k]) {
                        river.points[k].x = backupX[k];
                        river.points[k].z = backupZ[k];
                        changed = true;
                    }
                }
                dirty = dirty || changed;
            }
            if (!dirty) {
                break;
            }
        }
        // Fords were snapped to the old axis: follow it.
        for (Vec2& ford : river.fords) {
            f32 best = 1.0e18f;
            size_t bi = 0;
            for (size_t i = 0; i < count; ++i) {
                const f32 fx = river.points[i].x - ford.x;
                const f32 fz = river.points[i].z - ford.y;
                const f32 d2 = fx * fx + fz * fz;
                if (d2 < best) {
                    best = d2;
                    bi = i;
                }
            }
            ford.x = river.points[bi].x;
            ford.y = river.points[bi].z;
        }
    }
    size_t pre = 0;
    for (const River& river : rivers) {
        for (const RiverPoint& pt : river.points) {
            if (pt.x != prePos[pre] || pt.z != prePos[pre + 1]) {
                ++stats.recenterMoved;
            }
            pre += 2;
        }
    }
}

// Corridor retrace: a course the window routed along a fine
// RIDGE sits metres above the groove of its own footprint —
// the nudging re-center cannot cross 40+ m, so the reach stays
// buried and its ribbon reads as a HOLE in the river (the
// dev's standing complaint). Each buried run is REPLACED by
// the lowest-saddle path on the 8 m fine lattice (Dijkstra,
// cost = climbs + a touch of distance), confined to a corridor
// around the original chain, endpoints fixed, resampled to the
// same point count, locally relaxed; a run whose path folds
// past 45° rolls back alone.
void HydroReleveling::retraceBuriedRuns() {
    constexpr f32 kBuriedRise = 4.0f;  // axis above footprint
    constexpr size_t kBuriedRun = 2;   // points to qualify
    constexpr f32 kCorridor = 110.0f;  // half-width of search
    constexpr f32 kCellT = 8.0f;
    constexpr f32 kKinkGateCos = 0.70710678f;
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count < kBuriedRun + 6) {
            continue;
        }
        // Buried flags from path geometry alone (the profile
        // does not exist yet): axis ground far above the
        // lowest fine sample of the local footprint.
        vector<u8> buried(count, 0);
        for (size_t i = 1; i + 1 < count; ++i) {
            const RiverPoint& pt = river.points[i];
            const f32 axis = fineAt(pt.x, pt.z);
            f32 lo = axis;
            const RiverPoint& fw = river.points[i + 1];
            const RiverPoint& bw = river.points[i - 1];
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = std::sqrt(dx * dx + dz * dz);
            if (len < 0.5f) {
                continue;
            }
            const f32 px = -dz / len;
            const f32 pz = dx / len;
            for (const f32 off : { -1.4f, -0.7f, 0.7f, 1.4f }) {
                const f32 d = off * pt.halfWidth;
                lo = glm::min(lo, fineAt(pt.x + px * d,
                                         pt.z + pz * d));
            }
            buried[i] = axis > lo + kBuriedRise ? 1 : 0;
        }
        size_t i = 1;
        while (i + 1 < count) {
            if (!buried[i]) {
                ++i;
                continue;
            }
            size_t j = i;
            while (j + 1 < count && buried[j + 1]) {
                ++j;
            }
            if (j - i + 1 < kBuriedRun || i < 1 ||
                j + 1 >= count) {
                i = j + 1;
                continue;
            }
            // Anchors just outside the buried run.
            const size_t ia = i - 1;
            const size_t ib = j + 1;
            const f32 ax = river.points[ia].x;
            const f32 az = river.points[ia].z;
            const f32 bx = river.points[ib].x;
            const f32 bz = river.points[ib].z;
            // Corridor grid around the run's bbox.
            f32 mnx = glm::min(ax, bx);
            f32 mxx = glm::max(ax, bx);
            f32 mnz = glm::min(az, bz);
            f32 mxz = glm::max(az, bz);
            for (size_t k = i; k <= j; ++k) {
                mnx = glm::min(mnx, river.points[k].x);
                mxx = glm::max(mxx, river.points[k].x);
                mnz = glm::min(mnz, river.points[k].z);
                mxz = glm::max(mxz, river.points[k].z);
            }
            const i32 gx0 = static_cast<i32>(
                std::floor((mnx - kCorridor) / kCellT));
            const i32 gx1 = static_cast<i32>(
                std::ceil((mxx + kCorridor) / kCellT));
            const i32 gz0 = static_cast<i32>(
                std::floor((mnz - kCorridor) / kCellT));
            const i32 gz1 = static_cast<i32>(
                std::ceil((mxz + kCorridor) / kCellT));
            const i32 gw = gx1 - gx0 + 1;
            const i32 gh = gz1 - gz0 + 1;
            if (gw <= 2 || gh <= 2 ||
                static_cast<i64>(gw) * gh > 400000) {
                i = j + 1;
                continue;
            }
            const auto cellOf = [&](f32 x, f32 z) {
                return std::pair<i32, i32>(
                    static_cast<i32>(
                        std::floor(x / kCellT)),
                    static_cast<i32>(
                        std::floor(z / kCellT)));
            };
            const auto idxOf = [&](i32 cx, i32 cz) {
                return static_cast<size_t>(cz - gz0) * gw +
                       static_cast<size_t>(cx - gx0);
            };
            const auto [sx, sz] = cellOf(ax, az);
            const auto [tx2, tz2] = cellOf(bx, bz);
            // Dijkstra: cost = uphill climbed + 0.02/m, so the
            // path hugs the grooves and still reaches the far
            // anchor.
            vector<f32> dist(static_cast<size_t>(gw) * gh,
                             1.0e18f);
            vector<i32> prev(static_cast<size_t>(gw) * gh,
                             -1);
            struct QC {
                f32 c;
                i32 cx;
                i32 cz;
                bool operator>(const QC& o) const {
                    return c > o.c;
                }
            };
            std::priority_queue<QC, vector<QC>,
                                std::greater<QC>>
                pq;
            dist[idxOf(sx, sz)] = 0.0f;
            pq.push({ 0.0f, sx, sz });
            const auto hAt = [&](i32 cx, i32 cz) {
                return fineAt(
                    static_cast<f32>(cx) * kCellT + 4.0f,
                    static_cast<f32>(cz) * kCellT + 4.0f);
            };
            bool reached = false;
            while (!pq.empty()) {
                const QC cur = pq.top();
                pq.pop();
                if (cur.cx == tx2 && cur.cz == tz2) {
                    reached = true;
                    break;
                }
                const size_t ci = idxOf(cur.cx, cur.cz);
                if (cur.c > dist[ci] + 1.0e-6f) {
                    continue;
                }
                const f32 hc = hAt(cur.cx, cur.cz);
                const i32 nb[4][2] = { { 1, 0 },
                                       { -1, 0 },
                                       { 0, 1 },
                                       { 0, -1 } };
                for (const auto& d : nb) {
                    const i32 nx = cur.cx + d[0];
                    const i32 nz = cur.cz + d[1];
                    if (nx < gx0 || nx > gx1 || nz < gz0 ||
                        nz > gz1) {
                        continue;
                    }
                    const size_t ni = idxOf(nx, nz);
                    const f32 climb = glm::max(
                        hAt(nx, nz) - hc, 0.0f);
                    const f32 nc =
                        cur.c + climb + 0.02f * kCellT;
                    if (nc < dist[ni] - 1.0e-6f) {
                        dist[ni] = nc;
                        prev[ni] = static_cast<i32>(ci);
                        pq.push({ nc, nx, nz });
                    }
                }
            }
            if (!reached) {
                i = j + 1;
                continue;
            }
            // Walk the path back, then resample it onto the
            // run's own point count (anchors excluded).
            vector<f32> pxs;
            vector<f32> pzs;
            i32 ci = static_cast<i32>(idxOf(tx2, tz2));
            while (ci >= 0) {
                const i32 cx =
                    gx0 + ci % gw;
                const i32 cz =
                    gz0 + ci / gw;
                pxs.push_back(
                    static_cast<f32>(cx) * kCellT + 4.0f);
                pzs.push_back(
                    static_cast<f32>(cz) * kCellT + 4.0f);
                ci = prev[ci];
            }
            std::reverse(pxs.begin(), pxs.end());
            std::reverse(pzs.begin(), pzs.end());
            if (pxs.size() < 2) {
                i = j + 1;
                continue;
            }
            pxs.front() = ax;
            pzs.front() = az;
            pxs.back() = bx;
            pzs.back() = bz;
            f32 total = 0.0f;
            vector<f32> arcs(pxs.size(), 0.0f);
            for (size_t k = 1; k < pxs.size(); ++k) {
                total += std::hypot(pxs[k] - pxs[k - 1],
                                    pzs[k] - pzs[k - 1]);
                arcs[k] = total;
            }
            vector<f32> backupX(count);
            vector<f32> backupZ(count);
            for (size_t k = 0; k < count; ++k) {
                backupX[k] = river.points[k].x;
                backupZ[k] = river.points[k].z;
            }
            const size_t n = j - i + 1;
            size_t seg = 0;
            for (size_t k = 0; k < n; ++k) {
                const f32 want =
                    total * static_cast<f32>(k + 1) /
                    static_cast<f32>(n + 1);
                while (seg + 1 < arcs.size() &&
                       arcs[seg + 1] < want) {
                    ++seg;
                }
                const size_t nx2 =
                    glm::min(seg + 1, arcs.size() - 1);
                const f32 span = glm::max(
                    arcs[nx2] - arcs[seg], 1.0e-3f);
                const f32 t =
                    glm::clamp((want - arcs[seg]) / span,
                               0.0f, 1.0f);
                river.points[i + k].x =
                    glm::mix(pxs[seg], pxs[nx2], t);
                river.points[i + k].z =
                    glm::mix(pzs[seg], pzs[nx2], t);
            }
            // Local relax (ends held by the anchors).
            for (i32 pass = 0; pass < 1; ++pass) {
                for (size_t k = i; k <= j; ++k) {
                    river.points[k].x =
                        0.5f * river.points[k].x +
                        0.25f * (river.points[k - 1].x +
                                 river.points[k + 1].x);
                    river.points[k].z =
                        0.5f * river.points[k].z +
                        0.25f * (river.points[k - 1].z +
                                 river.points[k + 1].z);
                }
            }
            // Kink gate on the touched span (one point of
            // margin): fold -> roll back this run only.
            bool folded = false;
            for (size_t k = glm::max(i - 1, size_t(1));
                 k <= glm::min(j + 1, count - 2); ++k) {
                const f32 ux = river.points[k].x -
                               river.points[k - 1].x;
                const f32 uz = river.points[k].z -
                               river.points[k - 1].z;
                const f32 vx = river.points[k + 1].x -
                               river.points[k].x;
                const f32 vz = river.points[k + 1].z -
                               river.points[k].z;
                const f32 lu = std::sqrt(ux * ux + uz * uz);
                const f32 lv = std::sqrt(vx * vx + vz * vz);
                if (lu < 0.1f || lv < 0.1f) {
                    continue;
                }
                if ((ux * vx + uz * vz) / (lu * lv) <
                    kKinkGateCos) {
                    folded = true;
                    break;
                }
            }
            if (folded) {
                for (size_t k = 0; k < count; ++k) {
                    river.points[k].x = backupX[k];
                    river.points[k].z = backupZ[k];
                }
            } else {
                ++stats.retracedRuns;
            }
            i = j + 1;
        }
    }
}

// Window-lake re-seat: an accepted lake's spill level is a
// 16 m estimate — containment the window guarantees can leak
// at 2 m through a sub-cell notch, and the rivers now seated
// on the fine floor expose every such overstatement (sheets
// hanging over their own shores). Each natural lake is
// priority-flooded on the 8 m lattice from its own wet cells:
// an escape below level - 0.1 is the TRUE spill — the level
// drops to it and the mask sheds the cells the lower sheet no
// longer holds. A lake touching the window edge is left alone
// (its basin is not fully visible here).
void HydroReleveling::reseatWindowLakes() {
    constexpr f32 kLakeTexel = 8.0f;
    constexpr f32 kLakeReach = 320.0f;
    for (Lake& lake : out.hydro.lakes) {
        if (lake.dug || lake.mask.empty() ||
            lake.maskWidth < 2) {
            continue;
        }
        const i32 gx0 = static_cast<i32>(std::floor(
            (lake.minX - kLakeReach) / kLakeTexel));
        const i32 gx1 = static_cast<i32>(std::ceil(
            (lake.maxX + kLakeReach) / kLakeTexel));
        const i32 gz0 = static_cast<i32>(std::floor(
            (lake.minZ - kLakeReach) / kLakeTexel));
        const i32 gz1 = static_cast<i32>(std::ceil(
            (lake.maxZ + kLakeReach) / kLakeTexel));
        if (static_cast<f32>(gx0) * kLakeTexel <
                out.window.originX ||
            static_cast<f32>(gx1) * kLakeTexel > winMaxX ||
            static_cast<f32>(gz0) * kLakeTexel <
                out.window.originZ ||
            static_cast<f32>(gz1) * kLakeTexel > winMaxZ) {
            continue;
        }
        const i32 gw = gx1 - gx0 + 1;
        const i32 gh = gz1 - gz0 + 1;
        vector<u8> seen(static_cast<size_t>(gw) * gh, 0);
        struct LakeCell {
            f32 ground;
            i32 cx;
            i32 cz;
            bool operator>(const LakeCell& o) const {
                return ground > o.ground;
            }
        };
        std::priority_queue<LakeCell, vector<LakeCell>,
                            std::greater<LakeCell>>
            heap;
        const f32 level = lake.level;
        const auto push = [&](i32 cx, i32 cz) {
            if (cx < gx0 || cx > gx1 || cz < gz0 ||
                cz > gz1) {
                return;
            }
            const size_t idx =
                static_cast<size_t>(cz - gz0) * gw +
                static_cast<size_t>(cx - gx0);
            if (seen[idx]) {
                return;
            }
            seen[idx] = 1;
            const f32 g =
                fineAt(static_cast<f32>(cx) * kLakeTexel,
                       static_cast<f32>(cz) * kLakeTexel);
            if (g >= level - 0.1f) {
                return;
            }
            heap.push({ g, cx, cz });
        };
        for (u32 mr = 0; mr < lake.maskHeight; ++mr) {
            for (u32 mc = 0; mc < lake.maskWidth; ++mc) {
                if (!lake.mask[static_cast<size_t>(mr) *
                                   lake.maskWidth +
                               mc]) {
                    continue;
                }
                const f32 px =
                    lake.minX +
                    static_cast<f32>(mc) * lake.maskTexel;
                const f32 pz =
                    lake.minZ +
                    static_cast<f32>(mr) * lake.maskTexel;
                push(static_cast<i32>(
                         std::floor(px / kLakeTexel)),
                     static_cast<i32>(
                         std::floor(pz / kLakeTexel)));
            }
        }
        f32 spill = level;
        bool escaped = false;
        while (!heap.empty()) {
            const LakeCell c = heap.top();
            heap.pop();
            if (c.cx == gx0 || c.cx == gx1 || c.cz == gz0 ||
                c.cz == gz1) {
                spill = c.ground;
                escaped = true;
                break;
            }
            push(c.cx - 1, c.cz);
            push(c.cx + 1, c.cz);
            push(c.cx, c.cz - 1);
            push(c.cx, c.cz + 1);
        }
        if (!escaped || spill >= level - 0.5f) {
            continue; // contained (or within the window's due)
        }
        lake.level =
            glm::max(spill - 0.1f, hydrology.seaLevel);
        // Shed the mask cells the lower sheet no longer
        // holds (the dig gate's own rule), keep the count
        // honest.
        lake.cells = 0;
        for (u32 mr = 0; mr < lake.maskHeight; ++mr) {
            for (u32 mc = 0; mc < lake.maskWidth; ++mc) {
                u8& wet =
                    lake.mask[static_cast<size_t>(mr) *
                                  lake.maskWidth +
                              mc];
                if (!wet) {
                    continue;
                }
                const f32 px =
                    lake.minX +
                    static_cast<f32>(mc) * lake.maskTexel;
                const f32 pz =
                    lake.minZ +
                    static_cast<f32>(mr) * lake.maskTexel;
                if (fineAt(px, pz) > lake.level + 0.5f) {
                    wet = 0;
                } else {
                    ++lake.cells;
                }
            }
        }
    }
}

// The per-course envelopes of the profile rebuild (frozen from here
// on — see the struct invariant): the 5-point footprint floor, the
// slope-limited fill ceiling, the covering lake level and the routed
// surface the seam softening blends back to.
void HydroReleveling::buildEnvelopes() {
    floors.resize(riverCount);
    const bool stopAtWalls = params.finalize.floorStopsAtWalls;
    bounds.resize(riverCount);
    // Per point, the level of the accepted lake covering it (or
    // far below): a course traced THROUGH a lake must never be
    // seated under the lake's own sill — the fill's ceiling came
    // from the lake BED, tunnelling the course metres under the
    // outlet and letting S5c slot a trench through the shore (the
    // "glass dam"). Inside a sheet, the water is the sheet.
    lakeLvls.resize(riverCount);
    oldSurfaces.resize(riverCount);
    const auto coveringLakeLevel = [&](f32 x, f32 z) -> f32 {
        for (const Lake& lake : out.hydro.lakes) {
            if (!lake.dug && lake.covers(x, z)) {
                return lake.level;
            }
        }
        return -1.0e18f;
    };
    vector<f32> raw;
    for (size_t r = 0; r < riverCount; ++r) {
        const River& river = rivers[r];
        const size_t count = river.points.size();
        raw.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const RiverPoint& pt = river.points[i];
            f32 floor = fineAt(pt.x, pt.z);
            const RiverPoint& fw =
                river.points[i + 1 < count ? i + 1 : i];
            const RiverPoint& bw = river.points[i > 0 ? i - 1 : i];
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = std::sqrt(dx * dx + dz * dz);
            if (len > 0.5f) {
                const f32 px = -dz / len;
                const f32 pz = dx / len;
                // Outward from the axis, each side stopped at a wall
                // (floorStopsAtWalls): a sample past a rise of
                // kFloorWallRise over the axis ground lies in another
                // valley — at a hairpin, the other arm's.
                const f32 axisG = floor;
                for (const f32 dir : { -1.0f, 1.0f }) {
                    for (const f32 off : { 0.5f, 0.75f, 1.0f, 1.2f, 1.4f }) {
                        const f32 d = dir * off * pt.halfWidth;
                        const f32 g = fineAt(pt.x + px * d, pt.z + pz * d);
                        if (stopAtWalls && g > axisG + kFloorWallRise) {
                            break;
                        }
                        floor = glm::min(floor, g);
                    }
                }
            }
            raw[i] = floor;
        }
        vector<f32>& f3 = floors[r];
        f3.resize(count);
        for (size_t i = 0; i < count; ++i) {
            f32 lo = raw[i];
            for (size_t k = (i >= 2 ? i - 2 : 0);
                 k <= glm::min(i + 2, count - 1); ++k) {
                lo = glm::min(lo, raw[k]);
            }
            f3[i] = lo;
        }
        // Forward slope-limited envelope of floor + pond depth:
        // the fill's ceiling. min() keeps it at the local floor's
        // pond level; the recovery term lets it climb back only
        // gently after a low stretch, so the tunnel under a rising
        // ridge holds for the ridge's whole length.
        vector<f32>& bound = bounds[r];
        bound.resize(count);
        if (count > 0) {
            bound[0] = f3[0] + hydrology.poolMaxDepth;
            for (size_t i = 1; i < count; ++i) {
                const f32 ds = std::hypot(
                    river.points[i].x - river.points[i - 1].x,
                    river.points[i].z - river.points[i - 1].z);
                bound[i] =
                    glm::min(f3[i] + hydrology.poolMaxDepth,
                             bound[i - 1] + kBoundRecover * ds);
            }
        }
        vector<f32>& lv = lakeLvls[r];
        lv.resize(count);
        for (size_t i = 0; i < count; ++i) {
            lv[i] = coveringLakeLevel(river.points[i].x,
                                      river.points[i].z);
        }
        vector<f32>& olds = oldSurfaces[r];
        olds.resize(count);
        for (size_t i = 0; i < count; ++i) {
            olds[i] = river.points[i].surface;
        }
    }
}

// Junction links (the data has none): a course's mouth within
// confluence reach of another course drains INTO it — its
// boundary level is the receiver's recomputed surface there,
// so tributaries land ON their stem instead of pooling from
// their own floor.
void HydroReleveling::linkTributaries() {
    links.assign(riverCount, JunctionLink {});
    for (size_t r = 0; r < riverCount; ++r) {
        if (rivers[r].points.empty()) {
            continue;
        }
        const RiverPoint& tail = rivers[r].points.back();
        f32 bestD2 = 1.0e18f;
        for (size_t o = 0; o < riverCount; ++o) {
            if (o == r || rivers[o].points.empty()) {
                continue;
            }
            const vector<RiverPoint>& opts = rivers[o].points;
            for (size_t j = 0; j < opts.size(); ++j) {
                const f32 reach = glm::max(
                    (tail.halfWidth + opts[j].halfWidth) * 2.2f,
                    15.0f);
                const f32 dx = opts[j].x - tail.x;
                const f32 dz = opts[j].z - tail.z;
                const f32 d2 = dx * dx + dz * dz;
                if (d2 < bestD2 && d2 <= reach * reach) {
                    bestD2 = d2;
                    links[r].receiver = static_cast<i32>(o);
                    links[r].recvIdx = j;
                }
            }
        }
    }
    size_t linked = 0;
    for (const JunctionLink& link : links) {
        linked += link.receiver >= 0;
    }
    size_t cuts = 0;
    // Receivers fill before their tributaries; a coincidental
    // proximity cycle drops the link whose mouth floor sits
    // highest (that course falls back to its own floor). At a stall
    // every unfilled course waits on an unfilled receiver, so the
    // receivers walked from any of them lead into a cycle: only the
    // cycle's own links are candidates (junctionCutCycleOnly) — a
    // course upstream of the cycle merely waits for it.
    const bool cycleOnly = params.finalize.junctionCutCycleOnly;
    vector<u8> onPath;
    vector<size_t> path;
    vector<u8> filled(riverCount, 0);
    order.clear();
    order.reserve(riverCount);
    while (order.size() < riverCount) {
        bool progressed = false;
        for (size_t r = 0; r < riverCount; ++r) {
            if (filled[r]) {
                continue;
            }
            const i32 recv = links[r].receiver;
            if (recv < 0 || filled[static_cast<size_t>(recv)]) {
                filled[r] = 1;
                order.push_back(r);
                progressed = true;
            }
        }
        if (!progressed) {
            size_t cut = riverCount;
            f32 hi = -1.0e18f;
            const auto consider = [&](size_t r) {
                const f32 h = floors[r].empty() ? -1.0e18f
                                                : floors[r].back();
                if (cut == riverCount || h > hi) {
                    hi = h;
                    cut = r;
                }
            };
            if (cycleOnly) {
                onPath.assign(riverCount, 0);
                path.clear();
                size_t r = 0;
                while (r < riverCount && filled[r]) {
                    ++r;
                }
                while (r < riverCount && !filled[r] && !onPath[r] &&
                       links[r].receiver >= 0) {
                    onPath[r] = 1;
                    path.push_back(r);
                    r = static_cast<size_t>(links[r].receiver);
                }
                // r is the course met twice: the cycle runs from its
                // first visit to the path's end.
                size_t start = 0;
                while (start < path.size() && path[start] != r) {
                    ++start;
                }
                for (size_t k = start; k < path.size(); ++k) {
                    consider(path[k]);
                }
            } else {
                for (size_t r = 0; r < riverCount; ++r) {
                    if (!filled[r] && links[r].receiver >= 0) {
                        consider(r);
                    }
                }
            }
            if (cut == riverCount) {
                break;
            }
            ++cuts;
            const RiverPoint& tail = rivers[cut].points.back();
            LOG_INFO("junction cut: river {} (tier {}, {} pts, tail at ({:.0f}, "
                     "{:.0f}), mouth floor {:.2f}) loses receiver {} in a "
                     "stall of {} unfilled courses",
                     cut, tail.tier, rivers[cut].points.size(), tail.x, tail.z,
                     hi, links[cut].receiver, riverCount - order.size());
            links[cut].receiver = -1;
        }
    }
    LOG_INFO("junction links: {} of {} courses linked to a receiver, {} "
             "link(s) cut by a proximity cycle",
             linked - cuts, riverCount, cuts);
}

// The upstream pooling fill itself: receivers first (`order`), each
// course seated from its mouth boundary up, never above its ceiling
// nor under a covering sheet.
void HydroReleveling::fillProfiles() {
    for (const size_t r : order) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count == 0) {
            continue;
        }
        const vector<f32>& f3 = floors[r];
        const vector<f32>& bound = bounds[r];
        // Mouth boundary: the sea for estuaries (the routed trace
        // ended at a sea cell), the receiver's surface at a
        // junction, nothing at a window-border outlet, and a
        // 3-point median at a plain interior stop (one pit at the
        // very mouth must not sink the whole tail).
        const RiverPoint& tail = river.points.back();
        f32 bndry = -1.0e18f;
        const bool seaMouth =
            tail.surface <= hydrology.seaLevel + 0.5f;
        // Border-mouth detection band in world metres (a smoothed
        // mouth can sit a legacy cell off the window edge whatever
        // the routing texel).
        constexpr f32 kBorderBand = 16.0f;
        const bool borderMouth =
            tail.x <= out.window.originX + kBorderBand ||
            tail.x >= winMaxX - kBorderBand ||
            tail.z <= out.window.originZ + kBorderBand ||
            tail.z >= winMaxZ - kBorderBand;
        if (links[r].receiver >= 0) {
            bndry = rivers[static_cast<size_t>(links[r].receiver)]
                        .points[links[r].recvIdx]
                        .surface;
        } else if (!seaMouth && !borderMouth && count >= 3) {
            const f32 a = f3[count - 1];
            const f32 b = f3[count - 2];
            const f32 c = f3[count - 3];
            bndry = glm::max(glm::min(a, b),
                             glm::min(glm::max(a, b), c)) -
                    kEdgeTuck;
        }
        // The head of a lake outlet never rises above its lake:
        // pooling past the sill would put the river ABOVE the
        // sheet it springs from.
        const bool hasLake =
            river.lakeFed != 0 && river.sourceLake >= 0 &&
            static_cast<size_t>(river.sourceLake) <
                out.hydro.lakes.size();
        const f32 lakeLevel =
            hasLake ? out.hydro.lakes[static_cast<size_t>(
                                          river.sourceLake)]
                          .level
                    : 0.0f;
        vector<f32> headArc;
        if (hasLake) {
            headArc.resize(count, 0.0f);
            for (size_t k = 1; k < count; ++k) {
                headArc[k] =
                    headArc[k - 1] +
                    std::hypot(
                        river.points[k].x - river.points[k - 1].x,
                        river.points[k].z - river.points[k - 1].z);
            }
        }
        const vector<f32>& lv = lakeLvls[r];
        f32 level = glm::max(
            glm::max(glm::max(glm::min(f3[count - 1],
                                       bound[count - 1]),
                              lv[count - 1]) -
                         kEdgeTuck,
                     bndry),
            hydrology.seaLevel);
        stats.fillShift +=
            std::abs(level - river.points[count - 1].surface);
        river.points[count - 1].surface = level;
        for (size_t i = count - 1; i-- > 0;) {
            const f32 own =
                glm::max(glm::min(f3[i], bound[i]), lv[i]) -
                kEdgeTuck;
            f32 next = glm::max(own, level);
            if (hasLake && headArc[i] < 30.0f) {
                next = glm::min(next, glm::max(lakeLevel, level));
            }
            level = next;
            stats.fillShift += std::abs(level - river.points[i].surface);
            river.points[i].surface = level;
        }
    }
}

// Discovered pools: where the fill pooled the surface above
// the local floor, the real water body is WIDER than the
// ribbon — the far water paints it while the sim pin stops at
// the ribbon footprint (the dry-band defect, measured on
// ~half the network when pools stayed ribbon-only). A pooled
// reach IS a lake: it is emitted as a masked natural lake and
// the existing machinery owns it from there — S5d-bis digs
// the bed, the nappe renders it far and near, pinLakes
// reservoirs it, the ribbon is cut under it at emission.
void HydroReleveling::discoverPools() {
    constexpr f32 kPoolMinRise = 1.0f;
    constexpr size_t kPoolMinRun = 3;
    constexpr f32 kPoolMaskTexel = 8.0f;
    constexpr f32 kPoolMaxReach = 320.0f;
    constexpr u32 kPoolMinCells = 12;
    const auto lakeCovers = [](const Lake& lake, f32 x,
                               f32 z) {
        return lake.covers(x, z);
    };
    const size_t preExistingLakes = out.hydro.lakes.size();
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        const vector<f32>& f3 = floors[r];
        const vector<f32>& bound = bounds[r];
        size_t i = 0;
        while (i < count) {
            if (river.points[i].surface - f3[i] <=
                kPoolMinRise) {
                ++i;
                continue;
            }
            const f32 level = river.points[i].surface;
            size_t j = i;
            while (j + 1 < count &&
                   river.points[j + 1].surface - f3[j + 1] >
                       kPoolMinRise &&
                   std::abs(river.points[j + 1].surface -
                            level) < 0.01f) {
                ++j;
            }
            const size_t runLen = j - i + 1;
            const f32 midX =
                river.points[(i + j) / 2].x;
            const f32 midZ =
                river.points[(i + j) / 2].z;
            bool inExisting = false;
            for (size_t l = 0; l < preExistingLakes; ++l) {
                if (lakeCovers(out.hydro.lakes[l], midX,
                               midZ)) {
                    inExisting = true;
                    break;
                }
            }
            if (runLen < kPoolMinRun || inExisting) {
                i = j + 1;
                continue;
            }
            // Priority-flood the pool's footprint on an 8 m
            // world-aligned lattice (deterministic and
            // seam-stable), bounded to the run's bbox + reach.
            // Cells flood in ascending ground order; reaching
            // the bound means the fine terrain offers a drain
            // the 16 m routing never saw — the pool is FALSE
            // above that saddle, so the water level is LOWERED
            // to it (real water would run out there) and only
            // the contained basin is kept.
            f32 rMinX = river.points[i].x;
            f32 rMaxX = rMinX;
            f32 rMinZ = river.points[i].z;
            f32 rMaxZ = rMinZ;
            for (size_t k = i; k <= j; ++k) {
                rMinX = glm::min(rMinX, river.points[k].x);
                rMaxX = glm::max(rMaxX, river.points[k].x);
                rMinZ = glm::min(rMinZ, river.points[k].z);
                rMaxZ = glm::max(rMaxZ, river.points[k].z);
            }
            const i32 gx0 = static_cast<i32>(std::floor(
                (rMinX - kPoolMaxReach) / kPoolMaskTexel));
            const i32 gx1 = static_cast<i32>(std::ceil(
                (rMaxX + kPoolMaxReach) / kPoolMaskTexel));
            const i32 gz0 = static_cast<i32>(std::floor(
                (rMinZ - kPoolMaxReach) / kPoolMaskTexel));
            const i32 gz1 = static_cast<i32>(std::ceil(
                (rMaxZ + kPoolMaxReach) / kPoolMaskTexel));
            const i32 gw = gx1 - gx0 + 1;
            const i32 gh = gz1 - gz0 + 1;
            vector<u8> seen(static_cast<size_t>(gw) * gh, 0);
            struct PoolCell {
                f32 ground;
                i32 cx;
                i32 cz;
                bool operator>(const PoolCell& o) const {
                    return ground > o.ground;
                }
            };
            std::priority_queue<PoolCell, vector<PoolCell>,
                                std::greater<PoolCell>>
                heap;
            const auto push = [&](i32 cx, i32 cz) {
                if (cx < gx0 || cx > gx1 || cz < gz0 ||
                    cz > gz1) {
                    return;
                }
                const size_t idx =
                    static_cast<size_t>(cz - gz0) * gw +
                    static_cast<size_t>(cx - gx0);
                if (seen[idx]) {
                    return;
                }
                seen[idx] = 1;
                const f32 g = fineAt(
                    static_cast<f32>(cx) * kPoolMaskTexel,
                    static_cast<f32>(cz) * kPoolMaskTexel);
                if (g >= level - 0.1f) {
                    return;
                }
                heap.push({ g, cx, cz });
            };
            for (size_t k = i; k <= j; ++k) {
                push(static_cast<i32>(std::floor(
                         river.points[k].x / kPoolMaskTexel)),
                     static_cast<i32>(std::floor(
                         river.points[k].z /
                         kPoolMaskTexel)));
            }
            vector<PoolCell> popped;
            f32 spill = level;
            bool escaped = false;
            while (!heap.empty()) {
                const PoolCell c = heap.top();
                heap.pop();
                if (c.cx == gx0 || c.cx == gx1 ||
                    c.cz == gz0 || c.cz == gz1) {
                    // The lowest way out: everything above
                    // this saddle drains through it.
                    spill = c.ground;
                    escaped = true;
                    break;
                }
                popped.push_back(c);
                push(c.cx - 1, c.cz);
                push(c.cx + 1, c.cz);
                push(c.cx, c.cz - 1);
                push(c.cx, c.cz + 1);
            }
            const f32 poolLevel =
                escaped ? spill - 0.1f : level;
            if (escaped) {
                // Re-seat the run on the corrected level: the
                // monotone max keeps the profile sound, the
                // pooled plateau simply sits lower.
                f32 lvl = river.points[j + 1 < count ? j + 1
                                                     : j]
                              .surface;
                if (j + 1 >= count) {
                    lvl = -1.0e18f;
                }
                const vector<f32>& lvv = lakeLvls[r];
                for (size_t k = j + 1; k-- > i;) {
                    const f32 own =
                        glm::max(glm::min(f3[k], bound[k]),
                                 lvv[k]) -
                        kEdgeTuck;
                    lvl = glm::max(
                        glm::max(own, glm::min(lvl,
                                               poolLevel)),
                        hydrology.seaLevel);
                    river.points[k].surface = lvl;
                }
                // Upstream of the run keeps monotonicity: its
                // levels were >= the old pool, which only
                // dropped.
                for (size_t k = i; k-- > 0;) {
                    if (river.points[k].surface >= lvl) {
                        break;
                    }
                    lvl = glm::max(river.points[k].surface,
                                   lvl);
                    river.points[k].surface = lvl;
                }
            }
            u32 cells = 0;
            i32 wMinX = gx1, wMaxX = gx0, wMinZ = gz1,
                wMaxZ = gz0;
            for (const PoolCell& c : popped) {
                if (c.ground >= poolLevel - 0.1f) {
                    continue;
                }
                ++cells;
                wMinX = glm::min(wMinX, c.cx);
                wMaxX = glm::max(wMaxX, c.cx);
                wMinZ = glm::min(wMinZ, c.cz);
                wMaxZ = glm::max(wMaxZ, c.cz);
            }
            if (cells >= kPoolMinCells) {
                // One dry ring around the covered cells: the
                // mask border is shore (S5d-bis and the mesh
                // perimeter probes both expect it).
                Lake pool;
                pool.dug = 0;
                pool.level = poolLevel;
                pool.cells = cells;
                pool.catchment = river.points[j].area;
                pool.maskTexel = kPoolMaskTexel;
                pool.minX = static_cast<f32>(wMinX - 1) *
                            kPoolMaskTexel;
                pool.minZ = static_cast<f32>(wMinZ - 1) *
                            kPoolMaskTexel;
                pool.maxX = static_cast<f32>(wMaxX + 1) *
                            kPoolMaskTexel;
                pool.maxZ = static_cast<f32>(wMaxZ + 1) *
                            kPoolMaskTexel;
                pool.maskWidth =
                    static_cast<u32>(wMaxX - wMinX + 3);
                pool.maskHeight =
                    static_cast<u32>(wMaxZ - wMinZ + 3);
                pool.mask.assign(
                    static_cast<size_t>(pool.maskWidth) *
                        pool.maskHeight,
                    0);
                for (const PoolCell& c : popped) {
                    if (c.ground >= poolLevel - 0.1f) {
                        continue;
                    }
                    pool.mask[static_cast<size_t>(
                                  c.cz - wMinZ + 1) *
                                  pool.maskWidth +
                              static_cast<size_t>(
                                  c.cx - wMinX + 1)] = 1;
                }
                out.hydro.lakes.push_back(std::move(pool));
            }
            i = j + 1;
        }
    }
    stats.poolLakes = out.hydro.lakes.size() - preExistingLakes;
}

// Cascade coalescing: a real benched descent (lake-outlet
// pierce ramps, terraced gorges) re-emerges from the fine
// floor as stacked 5-10 m lips with 8-25 m treads — a
// staircase of slabs. Successive falls separated by SHORT
// treads are merged into ONE steep ramp from the cluster's
// top to its bottom: the carve digs a continuous chute
// through the benches, and the shader already dresses steep
// ribbons as whitewater. Endpoints keep their levels, so
// monotonicity is untouched. Runs AFTER pool discovery (the
// spill-lowering must see the un-ramped flats) and never
// ramps through a point a nappe covers: a lake pour-over
// stays a single frank lip from the sheet.
void HydroReleveling::coalesceCascades() {
    constexpr f32 kFallStep = 1.5f;  // a lip worth merging (m)
    constexpr f32 kTreadMax = 30.0f; // tread that still chains
    const auto underLake = [&](const RiverPoint& pt) {
        for (const Lake& lake : out.hydro.lakes) {
            if (lake.covers(pt.x, pt.z)) {
                return true;
            }
        }
        return false;
    };
    for (River& river : rivers) {
        const size_t count = river.points.size();
        if (count < 3) {
            continue;
        }
        vector<u8> wet(count, 0);
        for (size_t k = 0; k < count; ++k) {
            wet[k] = underLake(river.points[k]) ? 1 : 0;
        }
        vector<f32> arc(count, 0.0f);
        for (size_t k = 1; k < count; ++k) {
            arc[k] = arc[k - 1] +
                     std::hypot(river.points[k].x -
                                    river.points[k - 1].x,
                                river.points[k].z -
                                    river.points[k - 1].z);
        }
        size_t k = 0;
        while (k + 1 < count) {
            if (wet[k] || wet[k + 1] ||
                river.points[k].surface -
                        river.points[k + 1].surface <
                    kFallStep) {
                ++k;
                continue;
            }
            // Cluster start: chain further lips while treads
            // stay short.
            const size_t top = k;
            size_t bottom = k + 1;
            size_t lastLipEnd = k + 1;
            size_t lips = 1;
            size_t m = k + 1;
            while (m + 1 < count && !wet[m + 1] &&
                   arc[m + 1] - arc[lastLipEnd] <= kTreadMax) {
                if (river.points[m].surface -
                        river.points[m + 1].surface >=
                    kFallStep) {
                    bottom = m + 1;
                    lastLipEnd = m + 1;
                    ++lips;
                }
                ++m;
            }
            if (lips >= 2) {
                const f32 sTop = river.points[top].surface;
                const f32 sBot = river.points[bottom].surface;
                const f32 span =
                    glm::max(arc[bottom] - arc[top], 0.001f);
                for (size_t q = top + 1; q < bottom; ++q) {
                    river.points[q].surface =
                        sTop + (sBot - sTop) *
                                   (arc[q] - arc[top]) / span;
                }
            }
            k = bottom;
        }
    }
}

// Slope cap: a lip steeper than rapids is tilted INTO the
// ground — the approach above a drop slopes down at the cap
// and the carve digs the chute through the lip, so the water
// descends as a visible rapid instead of a stair of slabs
// (dev direction: slopes show the simulated water, steps
// hide it). The cap never pulls a point under a crossed
// lake's sheet (the anti-tunnel rule holds).
void HydroReleveling::capSlopes() {
    // Dev direction (after seeing 0.4): long gentle glides,
    // and FRANK falls where the terrain truly cliffs — the
    // tilt floors below turn anything steeper than the cap +
    // 6 m of cut into a vertical drop with its spray, instead
    // of a continuum of steep ramps.
    constexpr f32 kMaxDownSlope = 0.18f; // m per m of course
    // The tilt may dive at most this far under the local fine
    // floor: within the S5c gate's reach, so the chute is
    // actually DUG — an unbounded tilt buried whole
    // approaches under lips taller than the gate (enterres
    // 13.6 -> 30.1 %, measured).
    constexpr f32 kTiltCut = 6.0f;
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count < 2) {
            continue;
        }
        const vector<f32>& lv = lakeLvls[r];
        const vector<f32>& f5 = floors[r];
        for (size_t k = count - 1; k-- > 0;) {
            const f32 ds = glm::max(
                std::hypot(river.points[k + 1].x -
                               river.points[k].x,
                           river.points[k + 1].z -
                               river.points[k].z),
                0.001f);
            f32 capped = glm::min(
                river.points[k].surface,
                river.points[k + 1].surface +
                    kMaxDownSlope * ds);
            capped = glm::max(
                glm::max(capped,
                         glm::max(f5[k] - kTiltCut,
                                  lv[k] - kEdgeTuck)),
                hydrology.seaLevel);
            // Never ABOVE the original profile: the floors
            // only bound the dive, they must not re-raise.
            capped = glm::min(capped,
                              river.points[k].surface);
            river.points[k].surface = capped;
        }
    }
}

// Longitudinal smoothing: on a slope steeper than the cap the
// profile was FLOOR-FOLLOWING (bounded 6 m under the benches)
// — quasi-flat treads alternating with 3-10 m plunges every
// node, which a wide ribbon renders as stacked terraces (the
// dev's "water staircases everywhere", measured on a 0.64
// bowl descent). Water running a steep reach cuts a STRAIGHT
// chute: the profile is box-smoothed along the course, riding
// over bench noses (the carve gate, 7.5-14 m, digs through
// them) and pooling at most lightly above the old line. Lake
// levels and the sea stay floors; monotonicity is re-enforced.
void HydroReleveling::smoothProfiles() {
    constexpr i32 kSmoothIters = 2;
    constexpr i32 kSmoothHalf = 5;    // ~±38 m of course
    constexpr f32 kSmoothRaise = 2.0f; // max rise over the old
    vector<f32> buf;
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count < static_cast<size_t>(2 * kSmoothHalf + 3)) {
            continue;
        }
        const vector<f32>& lv = lakeLvls[r];
        vector<f32> s(count);
        for (size_t i = 0; i < count; ++i) {
            s[i] = river.points[i].surface;
        }
        buf = s;
        for (i32 it = 0; it < kSmoothIters; ++it) {
            for (size_t i = kSmoothHalf;
                 i + kSmoothHalf < count; ++i) {
                f32 acc = 0.0f;
                for (i32 o = -kSmoothHalf; o <= kSmoothHalf;
                     ++o) {
                    acc += buf[i + o];
                }
                s[i] = acc /
                       static_cast<f32>(2 * kSmoothHalf + 1);
            }
            buf = s;
        }
        for (size_t i = 0; i < count; ++i) {
            f32 v = glm::min(
                s[i], river.points[i].surface + kSmoothRaise);
            v = glm::max(glm::max(v, lv[i] - kEdgeTuck),
                         hydrology.seaLevel);
            river.points[i].surface = v;
        }
        for (size_t i = count - 1; i-- > 0;) {
            river.points[i].surface =
                glm::max(river.points[i].surface,
                         river.points[i + 1].surface);
        }
    }
}

// Steep water runs NARROW (discharge continuity: what falls
// fast needs less section): the law width never read the
// final profile, so a 108 m fleuve could coil down a 62 m
// drop — ten stacked 150 m sheets at one spot (the dev's
// "gigantic water structure", measured at (4800, 4900)). The
// half-width shrinks with the FINAL water slope, floored at
// the law's own minimum.
// The water sim owns a course only from kSimPinHalfWidth of
// half-width (WaterSimControl::SimConfig::pinRiverHalfWidth, the
// shader's brook exemption reads the same threshold): under it the
// baked ribbon stays drawn inside the sim window and the sim only
// films the relief. A river narrowed under that width in its rapids
// changed OWNER, not just width — its ribbon hung in the air over
// the gorge bed the sim's water ran down (12 % of the cuts, measured
// dev). So the narrowing floors a river at the pin width; a course
// that is a brook by its law keeps the published brook floor
// (FinalizeParams::brookMinHalfWidth, the brook's size knob).
constexpr f32 kSimPinHalfWidth = 4.0f;

f32 narrowFloor(f32 lawHalfWidth, f32 brookFloor) {
    return lawHalfWidth >= kSimPinHalfWidth ? kSimPinHalfWidth
                                            : brookFloor;
}

void HydroReleveling::narrowSteep() {
    constexpr f32 kNarrowFrom = 0.08f; // slope where it starts
    constexpr f32 kNarrowTo = 0.30f;   // fully narrowed
    constexpr f32 kNarrowMin = 0.3f;   // keep 30 % at steepest
    const f32 brookFloor = params.finalize.brookMinHalfWidth;
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count < 3) {
            continue;
        }
        for (size_t i = 0; i < count; ++i) {
            const size_t a = i >= 2 ? i - 2 : 0;
            const size_t b = glm::min(i + 2, count - 1);
            const f32 run = glm::max(
                std::hypot(river.points[b].x -
                               river.points[a].x,
                           river.points[b].z -
                               river.points[a].z),
                1.0f);
            const f32 slope =
                (river.points[a].surface -
                 river.points[b].surface) /
                run;
            const f32 t = glm::clamp(
                (slope - kNarrowFrom) /
                    (kNarrowTo - kNarrowFrom),
                0.0f, 1.0f);
            const f32 factor =
                1.0f - (1.0f - kNarrowMin) * t * t *
                           (3.0f - 2.0f * t);
            river.points[i].halfWidth = glm::max(
                river.points[i].halfWidth * factor,
                narrowFloor(river.points[i].halfWidth, brookFloor));
        }
    }
}

// The valley floor of a reach, walked across from the axis on one
// side (waterOwnsFloor): the ground within kFloorDeep under the water
// and kBankfull over it, crossing a bar no wider than kBarWidth and no
// higher than kBarHeight — or, within the carve's bank shoulder
// (shoulderReach), no higher than what the shoulder shaves
// (shoulderCut): a bump at the ribbon's edge is cut to the waterline
// by the carve either way, and the floor behind it was the second,
// parallel river. Stopped by a wall (surface + kValleyWall), by deeper
// water (another reach's level, a pool deeper than a pond) or by the
// probe. Returns the floor's extent (m) and its lowest ground.
struct FloorSide {
    f32 extent { 0.0f };
    f32 low { 1.0e30f };
};
constexpr f32 kFloorBankfull = 0.3f;
constexpr f32 kFloorDeep = 6.0f;
constexpr f32 kFloorBarWidth = 12.0f;
constexpr f32 kFloorBarHeight = 1.0f;
constexpr f32 kFloorWall = 8.0f;
constexpr f32 kFloorStep = 2.0f;

template <typename GroundAt>
FloorSide walkFloor(const GroundAt& groundAt, f32 x, f32 z, f32 px, f32 pz,
                    f32 dir, f32 surface, f32 probe, f32 shoulderReach,
                    f32 shoulderCut) {
    FloorSide out;
    f32 dry = 0.0f;
    for (f32 d = kFloorStep; d <= probe; d += kFloorStep) {
        const f32 h = groundAt(x + px * dir * d, z + pz * dir * d);
        if (h > surface + kFloorWall || h < surface - kFloorDeep) {
            break;
        }
        if (h > surface + kFloorBankfull) {
            const f32 barMax =
                d <= shoulderReach ? glm::max(shoulderCut, kFloorBarHeight)
                                   : kFloorBarHeight;
            if (h > surface + barMax) {
                break;
            }
            dry += kFloorStep;
            if (dry > kFloorBarWidth) {
                break;
            }
            continue;
        }
        dry = 0.0f;
        out.extent = d;
        out.low = glm::min(out.low, h);
    }
    return out;
}

constexpr f32 kWitnessReach = 150.0f; // m: a course point this close is the witness's
constexpr f32 kWitnessSpan = 200.0f;  // m each side: the cross-section dumped

i64 HydroReleveling::witnessPoint(size_t r) const {
    if (!params.witness.on || r >= rivers.size()) {
        return -1;
    }
    i64 best = -1;
    f32 bestD2 = kWitnessReach * kWitnessReach;
    const vector<RiverPoint>& pts = rivers[r].points;
    for (size_t i = 0; i < pts.size(); ++i) {
        const f32 dx = pts[i].x - params.witness.x;
        const f32 dz = pts[i].z - params.witness.z;
        const f32 d2 = dx * dx + dz * dz;
        if (d2 < bestD2) {
            bestD2 = d2;
            best = static_cast<i64>(i);
        }
    }
    return best;
}

// What the passes see at the witness: the nearest course point, its
// envelope, the walls and the floor walk as the valley fit reads them,
// and the fine ground across the course (left to right, metres over
// the surface, kFloorStep apart over +-kWitnessSpan).
void HydroReleveling::dumpWitness(const char* stage) const {
    if (!params.witness.on) {
        return;
    }
    const f32 wx = params.witness.x;
    const f32 wz = params.witness.z;
    size_t br = 0;
    i64 bi = -1;
    f32 bestD2 = 1.0e30f;
    for (size_t r = 0; r < rivers.size(); ++r) {
        const i64 i = witnessPoint(r);
        if (i < 0) {
            continue;
        }
        const RiverPoint& p = rivers[r].points[static_cast<size_t>(i)];
        const f32 d2 = (p.x - wx) * (p.x - wx) + (p.z - wz) * (p.z - wz);
        if (d2 < bestD2) {
            bestD2 = d2;
            br = r;
            bi = i;
        }
    }
    if (bi < 0) {
        LOG_INFO("witness ({:.0f}, {:.0f}) after {}: no course point within "
                 "{:.0f} m",
                 wx, wz, stage, kWitnessReach);
        return;
    }
    const River& river = rivers[br];
    const size_t count = river.points.size();
    const size_t i = static_cast<size_t>(bi);
    const RiverPoint& p = river.points[i];
    const RiverPoint& fw = river.points[i + 1 < count ? i + 1 : i];
    const RiverPoint& bw = river.points[i > 0 ? i - 1 : i];
    const f32 dx = fw.x - bw.x;
    const f32 dz = fw.z - bw.z;
    const f32 len = std::hypot(dx, dz);
    const f32 px = len > 0.01f ? -dz / len : 0.0f;
    const f32 pz = len > 0.01f ? dx / len : 1.0f;
    char lvText[32];
    if (lakeLvls.size() > br && lakeLvls[br].size() > i &&
        lakeLvls[br][i] > -1.0e17f) {
        std::snprintf(lvText, sizeof(lvText), "%.2f", lakeLvls[br][i]);
    } else {
        std::snprintf(lvText, sizeof(lvText), "none");
    }
    bool accepted = false;
    for (const Lake& lake : out.hydro.lakes) {
        if (lake.covers(p.x, p.z)) {
            accepted = true;
            break;
        }
    }
    const f32 probe = glm::clamp(4.0f * p.halfWidth, 96.0f, 200.0f);
    const f32 shoulderReach =
        p.halfWidth * (1.0f + (p.tier == 2 ? params.finalize.fleuveBankShoulder
                                           : params.finalize.bankShoulder));
    const auto ground = [&](f32 x, f32 z) { return fineAt(x, z); };
    f32 wall[2] = { p.halfWidth, p.halfWidth };
    char floorText[2][48];
    for (u32 s = 0; s < 2; ++s) {
        const f32 dir = s == 0 ? -1.0f : 1.0f;
        for (f32 d = kFloorStep; d < p.halfWidth; d += kFloorStep) {
            if (fineAt(p.x + px * dir * d, p.z + pz * dir * d) >
                p.surface + kFloorWall) {
                wall[s] = d;
                break;
            }
        }
        const FloorSide side =
            walkFloor(ground, p.x, p.z, px, pz, dir, p.surface, probe,
                      shoulderReach, params.finalize.shoulderCutMax);
        if (side.extent > 0.0f) {
            std::snprintf(floorText[s], sizeof(floorText[s]),
                          "%.0f m (low %+.2f)", side.extent,
                          side.low - p.surface);
        } else {
            std::snprintf(floorText[s], sizeof(floorText[s]), "none");
        }
    }
    LOG_INFO("witness ({:.0f}, {:.0f}) after {}: river {} pt {}/{} tier {} "
             "at ({:.1f}, {:.1f}), {:.0f} m off | surface {:.2f} hw {:.1f} "
             "axis ground {:+.2f} | lake level {} accepted lake {} | walls "
             "-{:.0f}/+{:.0f} | floor -{} / +{} (probe {:.0f}, shoulder reach "
             "{:.0f}, shoulder cut {:.1f})",
             wx, wz, stage, br, i, count, p.tier, p.x, p.z,
             std::sqrt(bestD2), p.surface, p.halfWidth,
             fineAt(p.x, p.z) - p.surface, lvText, accepted, wall[0], wall[1],
             floorText[0], floorText[1], probe, shoulderReach,
             params.finalize.shoulderCutMax);
    // Every course in reach: two courses side by side at the witness
    // are the split bed itself. A linked course's terminal run beside
    // its receiver (each point within the two half-widths of the
    // receiver's nearest point) is the water the receiver's ribbon
    // should own.
    for (size_t r = 0; r < rivers.size(); ++r) {
        const i64 wpi = witnessPoint(r);
        if (wpi < 0) {
            continue;
        }
        const vector<RiverPoint>& pts = rivers[r].points;
        const RiverPoint& q = pts[static_cast<size_t>(wpi)];
        char linkText[96];
        char runText[96];
        if (links.size() == rivers.size() && links[r].receiver >= 0) {
            const size_t rr = static_cast<size_t>(links[r].receiver);
            const vector<RiverPoint>& rp = rivers[rr].points;
            std::snprintf(linkText, sizeof(linkText),
                          "receiver river %zu idx %zu (surface %.2f, hw %.1f)",
                          rr, links[r].recvIdx, rp[links[r].recvIdx].surface,
                          rp[links[r].recvIdx].halfWidth);
            f32 run = 0.0f;
            size_t beside = 0;
            f32 lastGap = 0.0f;
            for (size_t i = pts.size(); i-- > 0;) {
                f32 bestD2 = 1.0e30f;
                f32 bestHw = 0.0f;
                for (const RiverPoint& o : rp) {
                    const f32 d2 = (o.x - pts[i].x) * (o.x - pts[i].x) +
                                   (o.z - pts[i].z) * (o.z - pts[i].z);
                    if (d2 < bestD2) {
                        bestD2 = d2;
                        bestHw = o.halfWidth;
                    }
                }
                const f32 dist = std::sqrt(bestD2);
                if (dist > pts[i].halfWidth + bestHw) {
                    break;
                }
                ++beside;
                lastGap = dist;
                if (i + 1 < pts.size()) {
                    run += std::hypot(pts[i + 1].x - pts[i].x,
                                      pts[i + 1].z - pts[i].z);
                }
            }
            std::snprintf(runText, sizeof(runText),
                          "beside its receiver over the last %zu pts, %.0f m "
                          "(axis gap at the first %.0f m)",
                          beside, run, lastGap);
        } else {
            std::snprintf(linkText, sizeof(linkText), "%s",
                          links.size() == rivers.size() ? "no receiver"
                                                        : "links not built");
            runText[0] = '\0';
        }
        LOG_INFO("  course river {} pt {}/{} tier {} at ({:.1f}, {:.1f}), "
                 "{:.0f} m off | surface {:.2f} hw {:.1f} axis ground {:+.2f} "
                 "area {:.1f} km2 | {} | {}{}",
                 r, wpi, pts.size(), q.tier, q.x, q.z,
                 std::hypot(q.x - wx, q.z - wz), q.surface, q.halfWidth,
                 fineAt(q.x, q.z) - q.surface, q.area / 1.0e6f, linkText,
                 runText, r == br ? " (the witness's)" : "");
    }
    const i32 span = static_cast<i32>(kWitnessSpan / kFloorStep);
    std::string row;
    char cell[24];
    for (i32 k = -span; k <= span; ++k) {
        if ((k + span) % 20 == 0) {
            if (!row.empty()) {
                LOG_INFO("{}", row);
            }
            std::snprintf(cell, sizeof(cell), "  %+5.0f m:",
                          static_cast<f32>(k) * kFloorStep);
            row = cell;
        }
        const f32 d = static_cast<f32>(k) * kFloorStep;
        std::snprintf(cell, sizeof(cell), " %+6.1f",
                      fineAt(p.x + px * d, p.z + pz * d) - p.surface);
        row += cell;
    }
    LOG_INFO("{}", row);
    // Along the witness's course, +-40 points every 4: where the
    // course goes, its water and the fine ground under it — a hairpin,
    // a knickpoint, a buried run read along the flow.
    if (std::string_view(stage) == "extract" ||
        std::string_view(stage) == "fill103" ||
        std::string_view(stage) == "valley") {
        LOG_INFO("  along river {} ({}): pt | x z | surface | axis ground - "
                 "surface | hw | distance to the witness | envelope floor, "
                 "bound, lake level (once built)",
                 br, stage);
        const size_t lo = i >= 40 ? i - 40 : 0;
        const size_t hi = glm::min(i + 40, count - 1);
        const bool env = floors.size() > br && floors[br].size() == count;
        for (size_t k = lo; k <= hi; k += 4) {
            const RiverPoint& q = river.points[k];
            char envText[64];
            if (env) {
                std::snprintf(envText, sizeof(envText), "%.2f %.2f %s",
                              floors[br][k], bounds[br][k],
                              lakeLvls[br][k] > -1.0e17f ? "lake" : "-");
            } else {
                std::snprintf(envText, sizeof(envText), "-");
            }
            LOG_INFO("    {:5} | {:7.1f} {:7.1f} | {:7.2f} | {:+7.2f} | {:5.1f} | "
                     "{:6.0f} | {}",
                     k, q.x, q.z, q.surface, fineAt(q.x, q.z) - q.surface,
                     q.halfWidth, std::hypot(q.x - wx, q.z - wz), envText);
        }
    }
    // At extraction, the same cut through the phase-A ground WITHOUT
    // the pierce notches: a valley present here was dug by the
    // erosion, one present only above by the outlet piercing.
    if (std::string_view(stage) == "extract") {
        // The routing's accumulation across the cut (km2 per window
        // cell): where the water actually runs.
        LOG_INFO("  the routing's drainage across the cut (km2 per 8 m cell):");
        row.clear();
        for (i32 k = -span; k <= span; ++k) {
            if ((k + span) % 20 == 0) {
                if (!row.empty()) {
                    LOG_INFO("{}", row);
                }
                std::snprintf(cell, sizeof(cell), "  %+5.0f m:",
                              static_cast<f32>(k) * kFloorStep);
                row = cell;
            }
            const f32 d = static_cast<f32>(k) * kFloorStep;
            const GridSpec::Cell c = out.window.cellOf(p.x + px * d, p.z + pz * d);
            f32 a = 0.0f;
            if (c.col >= 0 && c.row >= 0 && c.col < static_cast<i32>(out.window.n) &&
                c.row < static_cast<i32>(out.window.n) && !out.hydro.area.empty()) {
                a = out.hydro.area[static_cast<size_t>(c.row) * out.window.n +
                                   static_cast<size_t>(c.col)] / 1.0e6f;
            }
            std::snprintf(cell, sizeof(cell), " %6.1f", a);
            row += cell;
        }
        LOG_INFO("{}", row);
        LOG_INFO("  the same cut before the piercing (phase-A ground):");
        row.clear();
        for (i32 k = -span; k <= span; ++k) {
            if ((k + span) % 20 == 0) {
                if (!row.empty()) {
                    LOG_INFO("{}", row);
                }
                std::snprintf(cell, sizeof(cell), "  %+5.0f m:",
                              static_cast<f32>(k) * kFloorStep);
                row = cell;
            }
            const f32 d = static_cast<f32>(k) * kFloorStep;
            std::snprintf(cell, sizeof(cell), " %+6.1f",
                          this->ground.at(p.x + px * d, p.z + pz * d) -
                              p.surface);
            row += cell;
        }
        LOG_INFO("{}", row);
    }
}

// A tributary joins its receiver where it first comes alongside
// (tributaryJoinsEarly). Walking up from the tail, every point whose
// ribbon overlaps the receiver's (axis gap <= the two half-widths) is
// the parallel run: the routing led the tributary beside its receiver
// for 100-300 m, in its own valley, a level apart — the second, lower
// river of a split bed. The course ends at the run's first point and
// the outlet-piercing trench the routing dug along the removed run
// stays, a dry gully (tributaryJoinErasesTrench erases it — the pierce
// notch and the window ground back to the pre-pierce ground on the
// cells nearer the removed run than the receiver — and the depression
// the piercing drained ponds again, measured: off by default). A
// removed run whose floor lies under both its lips is such a pocket
// (joinPockets). Runs before the junction graph is built: the links
// read the new tails.
void HydroReleveling::joinTributariesEarly() {
    if (!params.finalize.tributaryJoinsEarly) {
        return;
    }
    const GridSpec& win = out.window;
    const auto underAnyLake = [&](f32 x, f32 z) {
        for (const Lake& lake : out.hydro.lakes) {
            if (lake.covers(x, z)) {
                return true;
            }
        }
        return false;
    };
    vector<size_t> nearIdx;
    vector<Vec2> fords;
    size_t candidates = 0, disconnected = 0;
    // The two floors CONNECT at a point when the saddle of the fine
    // ground between the two axes lies under the routed water of one
    // of them: the tributary's water, seated at its receiver's level,
    // flows across. A run beside the receiver behind a terrace (the
    // tributary 20 m down in its own trench, measured) has no earlier
    // mouth — cut there, its trench filled to a pond.
    const auto connected = [&](const RiverPoint& a, const RiverPoint& b) {
        const f32 dx = b.x - a.x;
        const f32 dz = b.z - a.z;
        const f32 len = std::hypot(dx, dz);
        f32 saddle = -1.0e30f;
        for (f32 d = 0.0f; d <= len; d += 4.0f) {
            const f32 t = len > 0.01f ? d / len : 0.0f;
            saddle = glm::max(saddle, fineAt(a.x + dx * t, a.z + dz * t));
        }
        return saddle <= glm::max(a.surface, b.surface) + 0.5f;
    };
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count < 6) {
            continue;
        }
        // The receiver, as the junction graph will find it.
        const RiverPoint& tail = river.points.back();
        i32 recv = -1;
        size_t recvIdx = 0;
        f32 bestD2 = 1.0e18f;
        for (size_t o = 0; o < riverCount; ++o) {
            if (o == r || rivers[o].points.empty()) {
                continue;
            }
            const vector<RiverPoint>& opts = rivers[o].points;
            for (size_t j = 0; j < opts.size(); ++j) {
                const f32 reach = glm::max(
                    (tail.halfWidth + opts[j].halfWidth) * 2.2f, 15.0f);
                const f32 dx = opts[j].x - tail.x;
                const f32 dz = opts[j].z - tail.z;
                const f32 d2 = dx * dx + dz * dz;
                if (d2 < bestD2 && d2 <= reach * reach) {
                    bestD2 = d2;
                    recv = static_cast<i32>(o);
                    recvIdx = j;
                }
            }
        }
        if (recv < 0) {
            continue;
        }
        const vector<RiverPoint>& rp = rivers[static_cast<size_t>(recv)].points;
        // The parallel run, from the tail up: `first` is the uppermost
        // beside point whose floor connects to the receiver's (the new
        // mouth), `top` the uppermost beside point at all.
        nearIdx.assign(count, 0);
        size_t first = count - 1;
        size_t top = count - 1;
        size_t jj = recvIdx;
        for (size_t i = count; i-- > 0;) {
            const RiverPoint& p = river.points[i];
            if (underAnyLake(p.x, p.z)) {
                break;
            }
            const size_t lo = jj >= 60 ? jj - 60 : 0;
            const size_t hi = glm::min(jj + 60, rp.size() - 1);
            f32 nd2 = 1.0e30f;
            size_t nj = jj;
            for (size_t k = lo; k <= hi; ++k) {
                const f32 dx = rp[k].x - p.x;
                const f32 dz = rp[k].z - p.z;
                const f32 d2 = dx * dx + dz * dz;
                if (d2 < nd2) {
                    nd2 = d2;
                    nj = k;
                }
            }
            if (std::sqrt(nd2) > p.halfWidth + rp[nj].halfWidth) {
                break;
            }
            jj = nj;
            nearIdx[i] = nj;
            top = i;
            if (i + 1 < count && connected(p, rp[nj])) {
                first = i;
            }
        }
        // At least two points removed, at least four kept.
        if (top + 2 <= count - 1 && top >= 3) {
            ++candidates;
        }
        if (first + 2 > count - 1 || first < 3) {
            disconnected += top + 2 <= count - 1 && top >= 3;
            continue;
        }
        // The trench along the removed run.
        const bool erase = params.finalize.tributaryJoinErasesTrench;
        f32 floorMin = 1.0e30f;
        for (size_t i = first + 1; i < count; ++i) {
            const RiverPoint& p = river.points[i];
            floorMin = glm::min(floorMin, ground.at(p.x, p.z));
            stats.joinedEarlyM += std::hypot(p.x - river.points[i - 1].x,
                                             p.z - river.points[i - 1].z);
            if (!erase) {
                continue;
            }
            const f32 rad = p.halfWidth + 2.0f * win.texelSize;
            const GridSpec::Cell c0 = win.cellOf(p.x - rad, p.z - rad);
            const GridSpec::Cell c1 = win.cellOf(p.x + rad, p.z + rad);
            const size_t j0 = nearIdx[i] >= 3 ? nearIdx[i] - 3 : 0;
            const size_t j1 = glm::min(nearIdx[i] + 3, rp.size() - 1);
            for (i32 row = glm::max(c0.row, 0);
                 row <= glm::min(c1.row, static_cast<i32>(win.n) - 1); ++row) {
                for (i32 col = glm::max(c0.col, 0);
                     col <= glm::min(c1.col, static_cast<i32>(win.n) - 1);
                     ++col) {
                    const size_t c = static_cast<size_t>(row) * win.n +
                                     static_cast<size_t>(col);
                    if (out.pierceDelta[c] > -0.01f) {
                        continue;
                    }
                    const f32 wx = win.x(static_cast<u32>(col));
                    const f32 wz = win.z(static_cast<u32>(row));
                    const f32 d1 = (wx - p.x) * (wx - p.x) + (wz - p.z) * (wz - p.z);
                    if (d1 > rad * rad) {
                        continue;
                    }
                    f32 d2 = 1.0e30f;
                    for (size_t k = j0; k <= j1; ++k) {
                        d2 = glm::min(d2, (wx - rp[k].x) * (wx - rp[k].x) +
                                              (wz - rp[k].z) * (wz - rp[k].z));
                    }
                    if (d1 < d2) {
                        out.pierceDelta[c] = 0.0f;
                        out.ground[c] = preGround[c];
                        ++stats.trenchErased;
                    }
                }
            }
        }
        const f32 lipUp = ground.at(river.points[first].x, river.points[first].z);
        const f32 lipDown = ground.at(rp[recvIdx].x, rp[recvIdx].z);
        if (floorMin < glm::min(lipUp, lipDown) - 1.0f) {
            ++stats.joinPockets;
        }
        river.points.resize(first + 1);
        fords.clear();
        for (const Vec2& ford : river.fords) {
            f32 best = 1.0e18f;
            for (size_t i = 0; i <= first; ++i) {
                const f32 dx = river.points[i].x - ford.x;
                const f32 dz = river.points[i].z - ford.y;
                best = glm::min(best, dx * dx + dz * dz);
            }
            if (best <= 144.0f) {
                fords.push_back(ford);
            }
        }
        river.fords.swap(fords);
        ++stats.joinedEarly;
    }
    LOG_INFO("tributaries joining early: {} runs beside a receiver, {} cut "
             "back at a connected mouth, {} left whole behind a sill, {} "
             "pockets",
             candidates, stats.joinedEarly, disconnected, stats.joinPockets);
}

// Fleuve points routed on a terrace: the lowest fine ground across the
// course within kValleyProbe lies outside the footprint (|offset| >
// halfWidth) and kValleyDrop under the axis ground. The master trace
// and the erosion's valley disagree there; the gorge cut then digs a
// second gorge beside the real one (measured: the visible split beds).
// Runs of kValleyRunMin and more are terraces; shorter ones are mostly
// confluences, where a tributary's valley enters the probe.
constexpr f32 kValleyProbe = 150.0f;
constexpr f32 kValleyDrop = 5.0f;
constexpr f32 kValleyRunMin = 160.0f;

void HydroReleveling::censusFleuveValleys(const char* stage) const {
    struct Run {
        f32 x, z, len, dropSum, offSum;
        size_t river, n;
    };
    vector<Run> runs;
    size_t pts = 0, off = 0, off10 = 0, off20 = 0;
    f64 km = 0.0, kmOff = 0.0, kmRuns = 0.0;
    size_t longRuns = 0;
    Run cur {};
    bool inRun = false;
    const auto closeRun = [&] {
        if (inRun) {
            runs.push_back(cur);
            if (cur.len >= kValleyRunMin) {
                ++longRuns;
                kmRuns += cur.len / 1000.0;
            }
        }
        inRun = false;
    };
    for (size_t r = 0; r < rivers.size(); ++r) {
        const vector<RiverPoint>& p = rivers[r].points;
        closeRun();
        for (size_t i = 0; i < p.size(); ++i) {
            if (p[i].tier != 2) {
                closeRun();
                continue;
            }
            bool lake = false;
            for (const Lake& l : out.hydro.lakes) {
                if (l.covers(p[i].x, p[i].z)) {
                    lake = true;
                    break;
                }
            }
            if (lake) {
                closeRun();
                continue;
            }
            const RiverPoint& fw = p[i + 1 < p.size() ? i + 1 : i];
            const RiverPoint& bw = p[i > 0 ? i - 1 : i];
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = std::hypot(dx, dz);
            if (len < 0.01f) {
                closeRun();
                continue;
            }
            const f32 px = -dz / len;
            const f32 pz = dx / len;
            const f32 seg = i > 0 ? std::hypot(p[i].x - p[i - 1].x,
                                               p[i].z - p[i - 1].z)
                                  : 0.0f;
            ++pts;
            km += seg / 1000.0;
            const f32 axis = fineAt(p[i].x, p[i].z);
            f32 low = axis;
            f32 lowD = 0.0f;
            const f32 probe = glm::max(kValleyProbe, 2.5f * p[i].halfWidth);
            for (f32 d = kFloorStep; d <= probe; d += kFloorStep) {
                for (const f32 dir : { -1.0f, 1.0f }) {
                    const f32 h = fineAt(p[i].x + px * dir * d,
                                         p[i].z + pz * dir * d);
                    if (h < low) {
                        low = h;
                        lowD = dir * d;
                    }
                }
            }
            const f32 drop = axis - low;
            const bool beside =
                std::abs(lowD) > p[i].halfWidth && drop >= kValleyDrop;
            if (!beside) {
                closeRun();
                continue;
            }
            ++off;
            off10 += drop >= 10.0f;
            off20 += drop >= 20.0f;
            kmOff += seg / 1000.0;
            if (!inRun) {
                cur = Run { p[i].x, p[i].z, 0.0f, 0.0f, 0.0f, r, 0 };
                inRun = true;
            } else {
                cur.len += seg;
            }
            cur.dropSum += drop;
            cur.offSum += std::abs(lowD);
            ++cur.n;
        }
    }
    closeRun();
    std::sort(runs.begin(), runs.end(),
              [](const Run& a, const Run& b) { return a.len > b.len; });
    std::string top;
    char buf[160];
    for (size_t k = 0; k < runs.size() && k < 5; ++k) {
        const Run& u = runs[k];
        std::snprintf(buf, sizeof(buf),
                      " | river %zu from (%.0f, %.0f) %.0f m, floor %.0f m "
                      "off, %.1f m under",
                      u.river, u.x, u.z, u.len,
                      u.offSum / static_cast<f32>(u.n),
                      u.dropSum / static_cast<f32>(u.n));
        top += buf;
    }
    LOG_INFO("fleuve valleys after {}: {} fleuve pts ({:.1f} km); floor "
             "beside the ribbon (> hw off, >= {:.0f} m under the axis, probe "
             "{:.0f} m) {} pts {:.1f} km, >= 10 m {}, >= 20 m {}; runs >= "
             "{:.0f} m: {} ({:.1f} km); longest{}",
             stage, pts, km, kValleyDrop, kValleyProbe, off, kmOff, off10,
             off20, kValleyRunMin, longRuns, kmRuns, top);
}

// The ribbon fits its valley: the width law reads the discharge,
// never the ground, so a fleuve's law width crossed gorges a fifth
// as wide — the carve shaved the walls to the waterline over the
// whole ribbon (the dev's "fleuve creuse la montagne") and, once
// bounded, left pre-carve terraces at the waterline inside it: the
// thin rock slivers between two channels (16 % of the fleuve cuts,
// measured). On each side the floor ends where the fine ground
// stands more than kValleyWall above the water. The ribbon is
// RE-SEATED in the middle of that floor (the routed axis hugs the
// wall foot: taking the narrower side alone shrank fleuves to 2 m
// against their walls, measured) and takes half its width, never
// more than the law's — the lateral shift is smoothed along the
// course and its step bounded so no kink appears, then the fit is
// checked against the walls again, eroded and averaged over 3 points
// (the result never exceeds the raw fit: no ribbon reaches its wall,
// the edge does not flicker texel to texel), floored at the law's
// minimum. Course ends, junction tails and points under a lake sheet
// stay put.
void HydroReleveling::fitValleys() {
    constexpr f32 kValleyWall = 8.0f; // m above the water = the wall
    constexpr f32 kStep = 2.0f;       // m across the ribbon
    constexpr f32 kMaxShiftStep = 0.5f; // m of shift per m of course
    constexpr size_t kFixedEnds = 2;
    const f32 brookFloor = params.finalize.brookMinHalfWidth;
    const bool ownsFloor = params.finalize.waterOwnsFloor;
    vector<f32> left, right, shift, px, pz, fit, eroded;
    vector<u8> wide; // the wet floor is wider than the ribbon: it grows
    // A point is held under a lake only while an ACCEPTED lake still
    // covers it: the frozen envelope remembers levels the later passes
    // dropped, and a fleuve reach under none of the published lakes
    // stayed the law's width in the middle of its flooded floor.
    const auto underAcceptedLake = [&](f32 x, f32 z) {
        for (const Lake& lake : out.hydro.lakes) {
            if (lake.covers(x, z)) {
                return true;
            }
        }
        return false;
    };
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        const i64 wi = witnessPoint(r);
        if (count < 2 * kFixedEnds + 3) {
            if (wi >= 0) {
                LOG_INFO("witness valley: river {} has {} points, too short "
                         "to fit",
                         r, count);
            }
            continue;
        }
        const vector<f32>& lv = lakeLvls[r];
        left.assign(count, 0.0f);
        right.assign(count, 0.0f);
        shift.assign(count, 0.0f);
        wide.assign(count, 0);
        px.assign(count, 0.0f);
        pz.assign(count, 0.0f);
        // Walls on each side, up to the law's half-width.
        for (size_t i = 0; i < count; ++i) {
            const RiverPoint& p = river.points[i];
            left[i] = right[i] = p.halfWidth;
            const RiverPoint& fw = river.points[i + 1 < count ? i + 1 : i];
            const RiverPoint& bw = river.points[i > 0 ? i - 1 : i];
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = std::hypot(dx, dz);
            if (len < 0.01f) {
                continue;
            }
            px[i] = -dz / len;
            pz[i] = dx / len;
            const bool lakeHeld = lv[i] > -1.0e17f &&
                                  (!ownsFloor || underAcceptedLake(p.x, p.z));
            if (lakeHeld || i < kFixedEnds || i + kFixedEnds >= count) {
                stats.valleyLakeFixed += lakeHeld;
                if (static_cast<i64>(i) == wi) {
                    LOG_INFO("witness valley: river {} pt {} held fixed ({}), "
                             "lake level {:.2f}, accepted lake {}",
                             r, i, lakeHeld ? "lake" : "course end", lv[i],
                             underAcceptedLake(p.x, p.z));
                }
                continue; // measured for nothing: fixed below
            }
            const f32 wall = p.surface + kValleyWall;
            for (f32 d = kStep; d < p.halfWidth; d += kStep) {
                if (fineAt(p.x - px[i] * d, p.z - pz[i] * d) > wall) {
                    left[i] = d;
                    break;
                }
            }
            for (f32 d = kStep; d < p.halfWidth; d += kStep) {
                if (fineAt(p.x + px[i] * d, p.z + pz[i] * d) > wall) {
                    right[i] = d;
                    break;
                }
            }
            const f32 wallLeft = left[i];
            const f32 wallRight = right[i];
            f32 wet[2] = { 0.0f, 0.0f };
            if (ownsFloor) {
                // The reach's floor on each side (walkFloor: within a
                // pond's depth under the water, bars crossed, walls
                // and deeper water stop it): wider than the ribbon, it
                // becomes the ribbon (waterOwnsFloor).
                const f32 probe = glm::clamp(4.0f * p.halfWidth, 96.0f, 200.0f);
                const auto ground = [&](f32 x, f32 z) { return fineAt(x, z); };
                const f32 shoulderReach =
                    p.halfWidth *
                    (1.0f + (p.tier == 2 ? params.finalize.fleuveBankShoulder
                                         : params.finalize.bankShoulder));
                for (u32 s = 0; s < 2; ++s) {
                    const f32 dir = s == 0 ? -1.0f : 1.0f;
                    wet[s] = walkFloor(ground, p.x, p.z, px[i], pz[i], dir,
                                       p.surface, probe, shoulderReach,
                                       params.finalize.shoulderCutMax)
                                 .extent;
                }
                if (wet[0] + wet[1] > 2.0f * p.halfWidth) {
                    left[i] = wet[0];
                    right[i] = wet[1];
                    wide[i] = 1;
                    ++stats.valleyWide;
                }
            }
            shift[i] = 0.5f * (right[i] - left[i]);
            if (static_cast<i64>(i) == wi) {
                LOG_INFO("witness valley: river {} pt {} tier {} law hw {:.1f} "
                         "surface {:.2f} | walls -{:.0f}/+{:.0f} | wet floor "
                         "-{:.0f}/+{:.0f} ({}) | raw shift {:+.1f}",
                         r, i, p.tier, p.halfWidth, p.surface, wallLeft,
                         wallRight, wet[0], wet[1],
                         wide[i] ? "wider than the ribbon: it grows"
                                 : "not wider: the law's width holds",
                         shift[i]);
            }
        }
        // Smooth the lateral shift and bound its step along the course.
        // A ribbon widened over its wet floor keeps its own shift: the
        // mean with a narrow neighbour's shift clipped its fit against
        // the near edge of the floor (measured: a fleuve stayed the
        // law's width over a 160 m wet floor).
        for (int pass = 0; pass < 2; ++pass) {
            fit = shift;
            for (size_t i = 1; i + 1 < count; ++i) {
                if (!wide[i]) {
                    shift[i] = (fit[i - 1] + fit[i] + fit[i + 1]) / 3.0f;
                }
            }
        }
        for (size_t i = 1; i < count; ++i) {
            const f32 ds = glm::max(
                std::hypot(river.points[i].x - river.points[i - 1].x,
                           river.points[i].z - river.points[i - 1].z),
                0.01f);
            shift[i] = glm::clamp(shift[i], shift[i - 1] - kMaxShiftStep * ds,
                                  shift[i - 1] + kMaxShiftStep * ds);
        }
        for (size_t i = count - 1; i-- > 0;) {
            const f32 ds = glm::max(
                std::hypot(river.points[i].x - river.points[i + 1].x,
                           river.points[i].z - river.points[i + 1].z),
                0.01f);
            shift[i] = glm::clamp(shift[i], shift[i + 1] - kMaxShiftStep * ds,
                                  shift[i + 1] + kMaxShiftStep * ds);
        }
        if (wi >= 0) {
            LOG_INFO("witness valley: river {} pt {} smoothed, step-bounded "
                     "shift {:+.1f}",
                     r, wi, shift[static_cast<size_t>(wi)]);
        }
        // Fixed points never move; the fit against the walls from the
        // re-seated axis.
        fit.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const RiverPoint& p = river.points[i];
            const bool lakeHeld = lv[i] > -1.0e17f &&
                                  (!ownsFloor || underAcceptedLake(p.x, p.z));
            if (lakeHeld || i < kFixedEnds || i + kFixedEnds >= count) {
                shift[i] = 0.0f;
                fit[i] = p.halfWidth;
                continue;
            }
            fit[i] = glm::min(left[i] + shift[i], right[i] - shift[i]);
            if (!wide[i]) {
                fit[i] = glm::min(p.halfWidth, fit[i]);
            }
        }
        eroded.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const size_t a = i > 0 ? i - 1 : i;
            const size_t b = i + 1 < count ? i + 1 : i;
            // A ribbon widened over its wet floor keeps its fit: the
            // erosion guards the walls, and the floor walk already
            // stopped at them.
            eroded[i] = wide[i] ? fit[i]
                                : glm::min(fit[i], glm::min(fit[a], fit[b]));
        }
        for (size_t i = 0; i < count; ++i) {
            const size_t a = i > 0 ? i - 1 : i;
            const size_t b = i + 1 < count ? i + 1 : i;
            const f32 mean = (eroded[a] + eroded[i] + eroded[b]) / 3.0f;
            RiverPoint& p = river.points[i];
            // Same floor as the narrowing: a river never leaves the
            // sim's ownership through its valley fit either. A wet
            // floor wider than the ribbon widens it (waterOwnsFloor).
            const f32 hw = glm::max(wide[i] ? mean : glm::min(p.halfWidth, mean),
                                    narrowFloor(p.halfWidth, brookFloor));
            if (hw < p.halfWidth - 0.01f || std::abs(shift[i]) > 0.01f) {
                ++stats.valleyFitted;
                stats.valleyShrink += glm::max(p.halfWidth - hw, 0.0f);
                stats.valleyShift += std::abs(shift[i]);
            }
            if (hw > p.halfWidth + 0.01f) {
                ++stats.valleyWidened;
                stats.valleyGrow += hw - p.halfWidth;
            }
            if (static_cast<i64>(i) == wi) {
                LOG_INFO("witness valley: river {} pt {} fit {:.1f} eroded "
                         "{:.1f} mean {:.1f} ({}) -> hw {:.1f} -> {:.1f}, "
                         "shift {:+.1f}",
                         r, i, fit[i], eroded[i], mean,
                         wide[i] ? "wide" : "narrow", p.halfWidth, hw,
                         shift[i]);
            }
            p.halfWidth = hw;
            p.x += px[i] * shift[i];
            p.z += pz[i] * shift[i];
        }
    }
}

// Tributaries were filled against their receiver's surface
// BEFORE the pool re-seat and the cascade coalescing moved it:
// a lowered stem left hanging lips at confluences. Re-clamp
// each linked course, receivers first — lowering ONLY, so the
// ramps and the re-seats the later passes produced survive.
void HydroReleveling::reclampTributaries() {
    for (const size_t r : order) {
        if (links[r].receiver < 0 || rivers[r].points.empty()) {
            continue;
        }
        River& river = rivers[r];
        const size_t count = river.points.size();
        const vector<f32>& f3 = floors[r];
        const vector<f32>& bound = bounds[r];
        const vector<f32>& lv = lakeLvls[r];
        f32 down =
            rivers[static_cast<size_t>(links[r].receiver)]
                .points[links[r].recvIdx]
                .surface;
        for (size_t k = count; k-- > 0;) {
            const f32 own =
                glm::max(glm::min(f3[k], bound[k]), lv[k]) -
                kEdgeTuck;
            const f32 cand = glm::max(
                glm::max(own, down), hydrology.seaLevel);
            if (river.points[k].surface <= cand + 0.001f) {
                break; // already at or under: upstream unchanged
            }
            river.points[k].surface = cand;
            down = cand;
        }
    }
}

// Seam softening: past the map rect, fineAt reads the
// NEIGHBOUR'S published ground — already carved — so the
// re-seat there dug under beds a second time and stepped the
// water at map lines. Blend the recomputed surface back to
// the routing surface over the overlap approach; the
// neighbour's own bake owns those points in ITS rect.
void HydroReleveling::softenMapSeams() {
    const f32 rectMinX =
        out.window.originX + params.waterMargin;
    const f32 rectMinZ =
        out.window.originZ + params.waterMargin;
    const f32 rectMaxX = winMaxX - params.waterMargin;
    const f32 rectMaxZ = winMaxZ - params.waterMargin;
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const vector<f32>& olds = oldSurfaces[r];
        for (size_t i = 0; i < river.points.size(); ++i) {
            RiverPoint& pt = river.points[i];
            const f32 dOut = glm::max(
                glm::max(rectMinX - pt.x, pt.x - rectMaxX),
                glm::max(rectMinZ - pt.z, pt.z - rectMaxZ));
            if (dOut <= 0.0f) {
                continue;
            }
            f32 w = glm::clamp(dOut / 96.0f, 0.0f, 1.0f);
            w = w * w * (3.0f - 2.0f * w);
            pt.surface =
                glm::mix(pt.surface, olds[i], w);
        }
    }
}

// Every dug pond was leveled from the pre-recompute surfaces
// (makePond: surface - 0.1) — hairpin ponds and orphaned
// junctions included, not just the re-linked tails: sweep ALL
// of them onto the lowest recomputed surface that actually
// runs through their footprint, so no pond disc floats above
// its own river.
void HydroReleveling::reseatPonds() {
    for (Lake& lake : out.hydro.lakes) {
        if (!lake.dug) {
            continue;
        }
        const f32 m = lake.maskTexel + 8.0f;
        f32 lo = 1.0e18f;
        for (const River& river : rivers) {
            for (const RiverPoint& pt : river.points) {
                if (pt.x < lake.minX - m || pt.x > lake.maxX + m ||
                    pt.z < lake.minZ - m ||
                    pt.z > lake.maxZ + m) {
                    continue;
                }
                lo = glm::min(lo, pt.surface);
            }
        }
        if (lo < 1.0e17f) {
            lake.level = glm::min(lake.level, lo - 0.1f);
        }
    }
}

// A ford on a rapids reach would cap the carve to a wading
// shelf mid-chute: fords stay on quiet water only.
void HydroReleveling::dropRapidsFords() {
    for (River& river : rivers) {
        if (river.fords.empty() || river.points.size() < 2) {
            continue;
        }
        const vector<RiverPoint>& pts = river.points;
        std::erase_if(river.fords, [&](const Vec2& ford) {
            for (size_t i = 0; i + 1 < pts.size(); ++i) {
                const f32 sx = pts[i + 1].x - pts[i].x;
                const f32 sz = pts[i + 1].z - pts[i].z;
                const f32 segLen2 =
                    glm::max(sx * sx + sz * sz, 1.0e-6f);
                const f32 slope =
                    (pts[i].surface - pts[i + 1].surface) /
                    std::sqrt(segLen2);
                if (slope <= 0.08f) {
                    continue;
                }
                const f32 t = glm::clamp(
                    ((ford.x - pts[i].x) * sx +
                     (ford.y - pts[i].z) * sz) /
                        segLen2,
                    0.0f, 1.0f);
                const f32 dx = ford.x - (pts[i].x + t * sx);
                const f32 dz = ford.y - (pts[i].z + t * sz);
                if (dx * dx + dz * dz < 12.0f * 12.0f) {
                    return true;
                }
            }
            return false;
        });
    }
}

// Saddle cut: a SHORT buried run (the course crosses a fine
// swell no other pass can fix — the hole-necklace read) gets
// the ground brought down to its water, with the pierce
// notch's own geometry (gentle V at the course gabarit, 0.7
// flanks — the lake-outlet gorges already use this language
// map-wide). Long or very deep runs stay buried: a cut there
// is a canyon trench through terrain the water should never
// have crossed. Dig-only, written through pierceDelta so the
// fine transfer and the S5c carve see it like any pierce.
// The river is master of its floor (PAYSAGE §7.8): every run of
// course points whose fine ground (as the carves will see it) stands
// above the water, outside the accepted lakes, is notched down to the
// water — a V at the course's gabarit with sloped flanks, written
// into pierceDelta like the pierce notches. The flank bound is LOCAL
// to each point: a cell beside the course loses at most what buries
// the course there — the fine pinch (fine ground over the water at
// the axis) or the ridge the window routed across (window ground
// before the pierce over the water), whichever is taller, plus a
// margin — so a wall the course runs ALONG stands and a ridge ACROSS
// it is opened to the gabarit (an unbounded notch cut 450 m walls
// from 30 m burials, most of a map's cut volume, measured). The
// walls steepen with the depth of the cut: a shallow saddle keeps the
// band's 0.7 flanks, a deep gorge rises at gorgeWallSlope. The band
// is the course's LAW gabarit (the width fits run after this pass,
// on the opened floor). Legacy (riverGorges off): only runs <= 160 m
// long and <= 32 m deep are cut, the rest tunnels under the ground.
void HydroReleveling::cutGorges() {
    constexpr f32 kSaddleMaxLen = 160.0f;   // legacy run limits
    constexpr f32 kSaddleMaxExcess = 32.0f;
    constexpr f32 kBuried = 2.0f;      // ribbon-buried gate
    constexpr f32 kFloor = 0.5f;       // notch under the waterline
    constexpr f32 kBenchSlope = 0.7f;  // the pierce band's flanks
    constexpr f32 kMargin = 2.0f;      // over the local burial
    const bool gorges = hydrology.riverGorges;
    const f32 wallSlope =
        glm::max(hydrology.gorgeWallSlope, kBenchSlope);
    const i32 n = static_cast<i32>(out.window.n);
    const auto underAcceptedLake = [&](f32 x, f32 z) {
        for (const Lake& lake : out.hydro.lakes) {
            if (lake.covers(x, z)) {
                return true;
            }
        }
        return false;
    };
    // `maxCut`: the local bound — no cell beside the course loses
    // more than that, fading past the band at the side slope
    // (boundedCut; the reach below is where it daylights). The
    // course's own texel always reaches the water.
    const auto notchAt = [&](const RiverPoint& pt, f32 maxCut,
                             f32 side) {
        const f32 level0 = pt.surface - kFloor;
        const f32 bandHalf =
            glm::clamp(pt.halfWidth * 1.6f, 6.0f, 48.0f);
        // Reach: band + enough flank to daylight the deepest
        // allowed cut at the side slope.
        const f32 reach = bandHalf + maxCut / side + 8.0f;
        const f32 texel = out.window.texelSize;
        const i32 cx = static_cast<i32>(
            std::floor((pt.x - out.window.originX) / texel));
        const i32 cz = static_cast<i32>(
            std::floor((pt.z - out.window.originZ) / texel));
        const i32 r =
            static_cast<i32>(std::ceil(reach / texel));
        for (i32 dz = -r; dz <= r; ++dz) {
            for (i32 dx = -r; dx <= r; ++dx) {
                const i32 px = cx + dx;
                const i32 pz = cz + dz;
                if (px < 0 || pz < 0 || px >= n || pz >= n) {
                    continue;
                }
                const size_t p =
                    static_cast<size_t>(pz) * out.window.n +
                    static_cast<size_t>(px);
                const f32 wx = out.window.x(
                    static_cast<u32>(px));
                const f32 wz = out.window.z(
                    static_cast<u32>(pz));
                const f32 dist =
                    std::hypot(wx - pt.x, wz - pt.z);
                const f32 inner = glm::min(dist, bandHalf);
                const f32 lateral =
                    glm::max(dist - bandHalf, 0.0f);
                const f32 target = level0 + 0.15f * inner +
                                   side * lateral;
                const f32 needed = preGround[p] - target;
                if (needed <= 0.0f) {
                    continue;
                }
                const f32 cut =
                    dist > texel
                        ? boundedCut(needed, maxCut, lateral, side,
                                     hydrology.carveBoundFade)
                        : needed;
                if (cut <= 0.0f) {
                    continue;
                }
                const f32 delta = -cut;
                if (delta < out.pierceDelta[p]) {
                    out.pierceDelta[p] = delta;
                    out.ground[p] = preGround[p] + delta;
                }
            }
        }
    };
    const auto windowAt = [&](f32 x, f32 z) {
        return bilinearWorld(out.window, preGround, x, z);
    };
    for (size_t r = 0; r < riverCount; ++r) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count < 3) {
            continue;
        }
        vector<u8> flag(count, 0);
        vector<f32> excess(count, 0.0f);
        vector<f32> burial(count, 0.0f);
        for (size_t i = 0; i < count; ++i) {
            const RiverPoint& pt = river.points[i];
            const f32 g = fineAt(pt.x, pt.z);
            excess[i] = g - pt.surface;
            burial[i] = glm::max(
                excess[i], windowAt(pt.x, pt.z) - pt.surface);
            flag[i] = excess[i] > kBuried &&
                              !underAcceptedLake(pt.x, pt.z)
                          ? 1
                          : 0;
        }
        size_t i = 0;
        while (i < count) {
            if (!flag[i]) {
                ++i;
                continue;
            }
            size_t j = i;
            f32 worst = excess[i];
            f32 runLen = 0.0f;
            while (j + 1 < count && flag[j + 1]) {
                runLen += std::hypot(
                    river.points[j + 1].x - river.points[j].x,
                    river.points[j + 1].z - river.points[j].z);
                ++j;
                worst = glm::max(worst, excess[j]);
            }
            if (gorges || (runLen <= kSaddleMaxLen &&
                           worst <= kSaddleMaxExcess)) {
                const size_t a = i > 0 ? i - 1 : i;
                const size_t b =
                    j + 1 < count ? j + 1 : j;
                for (size_t k = a; k <= b; ++k) {
                    // Local bound: the burial over k +- 2 points
                    // (the notch of a point reaches its neighbours'
                    // cells too).
                    f32 local = 0.0f;
                    for (size_t m = (k >= a + 2 ? k - 2 : a);
                         m <= glm::min(k + 2, b); ++m) {
                        local = glm::max(local, burial[m]);
                    }
                    const f32 maxCut = local + kMargin;
                    const f32 side =
                        gorges ? glm::mix(kBenchSlope, wallSlope,
                                          noise::smoothstep01(
                                              kSaddleMaxExcess * 0.5f,
                                              kSaddleMaxExcess * 1.5f,
                                              maxCut))
                               : kBenchSlope;
                    notchAt(river.points[k], maxCut, side);
                }
                ++stats.gorgeRuns;
                stats.gorgeDeepest =
                    glm::max(stats.gorgeDeepest, worst);
                stats.gorgeKm += runLen / 1000.0;
            }
            i = j + 1;
        }
    }
}

// The pass order IS the contract: each pass reads what the previous
// ones left (see the per-pass comments for who depends on whom). The
// clock name of a group is the historical phase name the logs carry.
struct RelevelPass {
    const char* name;
    void (*run)(HydroReleveling&);
};

// The ribbon descends into its gorge. The water profile is smoother
// than the ground under it (the pierce ramps and the gorge cuts dig
// 5 to 15 m under the fill level along a steep ramp, measured), and
// the carve then digs its bed from the GROUND, not from the surface
// (a surface-referenced dig never reached a hanging ground): the
// published water ends up hang + depth over its bed, a sheet in the
// air that the publication gate deletes — a hole in the course at
// every distance. Here the surface is lowered onto the ground of its
// footprint (the groove: the axis may sit on a flank of the V the
// carve will open) plus the carve's own waterline margin, so the carve
// digs exactly its depth law under the water. Held up only by the
// highest DOWNSTREAM sill (any point further down whose ground is
// higher: a pit fills to its lip) and by the mouth — a tributary at
// its receiver's seated surface, any other course at its own level,
// where the neighbour's bake or a sheet expects it. Lowering only, so
// the profile stays monotone and nothing new hangs; a point under a
// lake sheet keeps the sheet's level and so does its upstream.
// Receivers first (`order`): a tributary follows its stem into the
// gorge, or falls into it. Runs after the gorge cut (its notches are
// read live through fineAt) and before the width fits, which then
// measure the gorge floor at the seated water, not at the sheet.
void HydroReleveling::seatHangingRuns() {
    if (!params.finalize.ribbonSeatOnBed) {
        return;
    }
    constexpr f32 kOverBed = 0.3f; // the carve's waterline over the ground
    const bool ownsFloor = params.finalize.waterOwnsFloor;
    vector<f32> seat;
    struct Drop {
        f32 x, z, from, to;
    };
    vector<Drop> deepest;
    for (const size_t r : order) {
        River& river = rivers[r];
        const size_t count = river.points.size();
        if (count < 2) {
            continue;
        }
        const vector<f32>& lv = lakeLvls[r];
        const i64 wi = witnessPoint(r);
        seat.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const RiverPoint& p = river.points[i];
            const RiverPoint& fw = river.points[i + 1 < count ? i + 1 : i];
            const RiverPoint& bw = river.points[i > 0 ? i - 1 : i];
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = std::hypot(dx, dz);
            f32 g = fineAt(p.x, p.z);
            if (len > 0.01f) {
                const f32 px = -dz / len;
                const f32 pz = dx / len;
                if (ownsFloor) {
                    // The groove is the LOWEST ground of the reach's
                    // floor (walkFloor), not of the ribbon's footprint:
                    // a floor lower than the water beside the ribbon
                    // was a second river (waterOwnsFloor).
                    const f32 probe =
                        glm::clamp(4.0f * p.halfWidth, 96.0f, 200.0f);
                    const auto ground = [&](f32 x, f32 z) {
                        return fineAt(x, z);
                    };
                    const f32 shoulderReach =
                        p.halfWidth *
                        (1.0f + (p.tier == 2 ? params.finalize.fleuveBankShoulder
                                             : params.finalize.bankShoulder));
                    for (const f32 dir : { -1.0f, 1.0f }) {
                        const FloorSide side = walkFloor(
                            ground, p.x, p.z, px, pz, dir, p.surface, probe,
                            shoulderReach, params.finalize.shoulderCutMax);
                        g = glm::min(g, side.low);
                    }
                } else {
                    for (const f32 off : { -1.0f, -0.5f, 0.5f, 1.0f }) {
                        const f32 d = off * p.halfWidth;
                        g = glm::min(g, fineAt(p.x + px * d, p.z + pz * d));
                    }
                }
            }
            seat[i] = g + kOverBed;
            if (static_cast<i64>(i) == wi) {
                LOG_INFO("witness seat: river {} pt {} surface {:.2f} axis "
                         "ground {:.2f} floor low {:.2f} -> seat {:.2f}",
                         r, i, p.surface, fineAt(p.x, p.z), g, seat[i]);
            }
        }
        // The mouth holds: a tributary at its receiver's (seated)
        // surface, any other course at its own — it leaves the rect
        // or ends at a sheet, and the neighbour's bake or the sheet
        // expects it there (an unheld mouth drained whole courses to
        // the sea level, 260 m drops at map lines, measured).
        f32 sill = hydrology.seaLevel;
        if (links[r].receiver >= 0) {
            sill = glm::max(
                sill, rivers[static_cast<size_t>(links[r].receiver)]
                          .points[links[r].recvIdx]
                          .surface);
        } else {
            sill = glm::max(sill, river.points.back().surface);
        }
        for (size_t i = count; i-- > 0;) {
            sill = glm::max(sill, seat[i]);
            if (lv[i] > -1.0e17f) {
                sill = glm::max(sill, lv[i]);
            }
            RiverPoint& p = river.points[i];
            if (sill > seat[i] + 6.0f && p.surface > seat[i] + 6.0f) {
                ++stats.seatHeld;
            }
            if (static_cast<i64>(i) == wi) {
                LOG_INFO("witness seat: river {} pt {} sill {:.2f} (lake "
                         "level {}) surface {:.2f} -> {:.2f}",
                         r, i, sill, lv[i] > -1.0e17f ? lv[i] : -1.0f,
                         p.surface, glm::min(p.surface, sill));
            }
            if (p.surface > sill + 0.001f) {
                const f32 drop = p.surface - sill;
                ++stats.seated;
                stats.seatDrop += drop;
                stats.seatDeepest = glm::max(stats.seatDeepest, drop);
                if (drop > 30.0f && deepest.size() < 8) {
                    deepest.push_back({ p.x, p.z, p.surface, sill });
                }
                p.surface = sill;
            }
        }
    }
    for (const Drop& d : deepest) {
        LOG_INFO("  seat: ({:.0f}, {:.0f}) {:.1f} -> {:.1f} m ({:.0f} m "
                 "drop)",
                 d.x, d.z, d.from, d.to, d.from - d.to);
    }
}

const RelevelPass kRelevelPasses[] = {
    { "recenter", [](HydroReleveling& c) { c.recenterCourses(); } },
    { "retrace", [](HydroReleveling& c) { c.retraceBuriedRuns(); } },
    { "relakes", [](HydroReleveling& c) { c.reseatWindowLakes(); } },
    { "join", [](HydroReleveling& c) { c.joinTributariesEarly(); } },
    { "fill103",
      [](HydroReleveling& c) {
          c.buildEnvelopes();
          c.linkTributaries();
          c.fillProfiles();
      } },
    { "pools", [](HydroReleveling& c) { c.discoverPools(); } },
    { "cascade", [](HydroReleveling& c) { c.coalesceCascades(); } },
    { "slope", [](HydroReleveling& c) { c.capSlopes(); } },
    { "smooth", [](HydroReleveling& c) { c.smoothProfiles(); } },
    { "clamps",
      [](HydroReleveling& c) {
          c.reclampTributaries();
          c.softenMapSeams();
          c.reseatPonds();
          c.dropRapidsFords();
      } },
    // The gorge cut reads the FINAL surfaces (every pass above moves
    // them) and runs BEFORE the width fits: the valley fit measures
    // the ground the carves will see, so the floor must be open at
    // the course's gabarit first — fitted against the pinched slot
    // the gorge then opened, a 19 m fleuve shrank to a 1.2 m thread
    // through its own gorge (measured dev: ribbon interrupted, no
    // sim water under the pin width).
    { "gorge", [](HydroReleveling& c) { c.cutGorges(); } },
    { "seat", [](HydroReleveling& c) { c.seatHangingRuns(); } },
    { "narrow", [](HydroReleveling& c) { c.narrowSteep(); } },
    { "valley", [](HydroReleveling& c) { c.fitValleys(); } },
};

} // namespace

HydroRelevelStats relevelMapHydrology(
    const TileBakeParams& params, const HydrologyParams& hydrology,
    const MapGroundSampler& ground, const vector<f32>& preGround,
    MapHydrology& out, const std::function<void(const char*)>& lap) {
    HydroReleveling ctx { params, hydrology, ground, preGround, out };
    // Buried course length after each pass (axis ground over the
    // surface by > 2 / 10 / 30 m, outside the window lakes) against the
    // fine ground the carves will see — and at extraction against the
    // window ground the routing ran on: the window-vs-fine
    // disagreement is the first column, every pass's own share follows.
    f64 courseKm = 0.0;
    f64 buried10 = 0.0, buried30 = 0.0;
    const auto buriedKm = [&](bool windowGround) {
        f64 total = 0.0, buried = 0.0;
        buried10 = buried30 = 0.0;
        for (const River& river : out.hydro.rivers) {
            for (size_t i = 1; i < river.points.size(); ++i) {
                const RiverPoint& a = river.points[i - 1];
                const RiverPoint& b = river.points[i];
                const f32 len = std::hypot(b.x - a.x, b.z - a.z);
                total += len;
                bool inLake = false;
                for (const Lake& lake : out.hydro.lakes) {
                    if (lake.covers(b.x, b.z)) {
                        inLake = true;
                        break;
                    }
                }
                if (inLake) {
                    continue;
                }
                f32 g;
                if (windowGround) {
                    g = b.x >= out.window.originX && b.x <= ctx.winMaxX &&
                                b.z >= out.window.originZ && b.z <= ctx.winMaxZ
                            ? bilinearWorld(out.window, out.ground, b.x, b.z)
                            : b.surface;
                } else {
                    g = ctx.fineAt(b.x, b.z);
                }
                const f32 over = g - b.surface;
                buried += over > 2.0f ? len : 0.0f;
                buried10 += over > 10.0f ? len : 0.0f;
                buried30 += over > 30.0f ? len : 0.0f;
            }
        }
        courseKm = total / 1000.0;
        buried10 /= 1000.0;
        buried30 /= 1000.0;
        return buried / 1000.0;
    };
    char buf[128];
    const f64 fine2 = buriedKm(false);
    const f64 fine10 = buried10, fine30 = buried30;
    const f64 win2 = buriedKm(true);
    std::snprintf(buf, sizeof(buf),
                  "extract %.1f/%.1f/%.1f (window %.1f/%.1f/%.1f)", fine2,
                  fine10, fine30, win2, buried10, buried30);
    std::string trail = buf;
    ctx.dumpWitness("extract");
    ctx.censusFleuveValleys("extract");
    for (const RelevelPass& pass : kRelevelPasses) {
        pass.run(ctx);
        lap(pass.name);
        ctx.dumpWitness(pass.name);
        if (std::string_view(pass.name) == "recenter" ||
            std::string_view(pass.name) == "valley") {
            ctx.censusFleuveValleys(pass.name);
        }
        const f64 k2 = buriedKm(false);
        std::snprintf(buf, sizeof(buf), " | %s %.1f/%.1f/%.1f", pass.name,
                      k2, buried10, buried30);
        trail += buf;
    }
    LOG_INFO("releveling buried km > 2/10/30 m (of {:.1f}): {}", courseKm,
             trail);
    return ctx.stats;
}

} // namespace render::terraingen
