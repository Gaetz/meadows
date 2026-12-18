#include "engine/terrain/generation/Hydrology.hpp"

#include "engine/terrain/generation/GridOps.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>

#include <glm/glm.hpp>

#include "engine/core/DetMath.hpp"
#include "engine/core/Bezier.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Hash.hpp"
#include "engine/reflect/Fields.hpp"
#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/FluvialErosion.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"

namespace render::terraingen {

namespace {

vector<f32> hydroEpsScale(const GridSpec& spec) {
    vector<f32> out(spec.cells());
    core::parallelRows(spec.n, [&](u32 row) {
        for (u32 col = 0; col < spec.n; ++col) {
            out[static_cast<size_t>(row) * spec.n + col] =
                fillEpsJitterAt(spec.x(col), spec.z(row));
        }
    });
    return out;
}

} // namespace

namespace {

// Grid-traced courses are runs of 8 m steps in the 8 grid directions —
// straight lines with hard 45° corners. Simplify (drop the stair-steps),
// smooth through the remaining corners (core::smoothPolyline — the
// carve pass then follows the same curve as the surface), read the
// surface and width back from the raw trace by PROJECTION, and clamp
// the surface monotone downstream (the interpolating spline may
// overshoot on y).
void smoothRiver(River& river, const GridSpec& spec,
                 const vector<f32>& filled,
                 const HydrologyParams& params) {
    // Course PUBLICATION scale, deliberately NOT the window texel: the
    // published point spacing (kCourseTexel/2 = 8 m) is a downstream
    // contract (the point-indexed windows of the fine re-leveling, the
    // sim's pinRivers look-ahead, the .twb size), and the simplify/
    // spline tolerances must follow it or a finer routing grid keeps
    // its grid staircase in the polylines. Not a knob.
    constexpr f32 kCourseTexel = 16.0f;
    const f32 texel = kCourseTexel;
    (void)spec;
    if (river.points.size() < 3) {
        return;
    }
    vector<Vec3> raw;
    raw.reserve(river.points.size());
    vector<f32> rawWidth;
    for (const RiverPoint& pt : river.points) {
        raw.push_back({ pt.x, pt.surface, pt.z });
        rawWidth.push_back(pt.halfWidth);
    }
    // Simplify BELOW the publication scale (0.3 x kCourseTexel =
    // 4.8 m): the old course-scale tolerance (14.4 m) straightened the
    // polyline ACROSS the grooves the routing had just found — courses
    // re-buried under walls their own trace had avoided (measured:
    // buried-ribbon 11.25 % -> 8.7 % map-wide at 4.8 m, turns stable,
    // diminishing returns and lip counts creeping up past this point).
    vector<Vec3> simplified =
        core::simplifyPolylineXz(raw, texel * 0.3f);
    // Relaxation: the epsilon drainage wanders in tight sub-width
    // switchbacks on flat floors — a few Laplacian passes iron those out
    // while the large meanders (way above the window scale) survive.
    for (i32 pass = 0; pass < 3; ++pass) {
        vector<Vec3> next = simplified;
        for (size_t i = 1; i + 1 < simplified.size(); ++i) {
            next[i] = glm::mix(
                simplified[i],
                (simplified[i - 1] + simplified[i + 1]) * 0.5f, 0.55f);
        }
        simplified = std::move(next);
    }
    const vector<Vec3> smooth =
        core::smoothPolyline(simplified, texel * 0.5f);
    if (smooth.size() < 2) {
        return;
    }
    // Resample the smooth course at a regular step (a straight river
    // simplifies to two points — it still needs dense samples so the
    // ORIGINAL surface profile survives below). The y of the spline is
    // discarded: surface and width are re-read from the raw polyline at
    // each point's projection onto it, then the surface is clamped
    // monotone.
    const f32 stepLen = texel * 0.5f;
    // Resample at the publication step; segments up to `keepBelow`
    // long are kept whole (0 = every segment is cut to the step).
    const auto resample = [&](const vector<Vec3>& in, f32 keepBelow) {
        vector<Vec3> out;
        out.push_back(in.front());
        for (size_t i = 1; i < in.size(); ++i) {
            const Vec3& a = in[i - 1];
            const Vec3& b = in[i];
            const f32 len = dmath::hypot(b.x - a.x, b.z - a.z);
            const u32 divs =
                len <= keepBelow
                    ? 1u
                    : glm::max(1u,
                               static_cast<u32>(std::ceil(len / stepLen)));
            for (u32 s = 1; s <= divs; ++s) {
                const f32 t = static_cast<f32>(s) / static_cast<f32>(divs);
                out.push_back(glm::mix(a, b, t));
            }
        }
        return out;
    };
    // Projection onto the raw trace: the smoothed course stays within
    // a few metres of the trace it came from, so each published point
    // reads its level and width from the nearest raw vertex, searched
    // FORWARD from the previous match (monotone along the course), then
    // along that vertex's segment. Mapping by arc-length FRACTION slid
    // the profile along the course wherever the staircase trace and the
    // smooth curve differ in length ratio (a diagonal reach is 41 %
    // longer than its straightened curve): a gorge drop landed hundreds
    // of metres from its notch — water tens of metres under the ground
    // upstream, a sheet in the air downstream (measured: 27 km of a
    // map's courses mapped > 2 m off, 10 km > 10 m).
    const auto projectOnRaw = [&](const Vec3& p, size_t& seg, f32& t) {
        constexpr size_t kProjectWindow = 64;
        const size_t hiK = glm::min(seg + kProjectWindow, raw.size() - 1);
        f32 bestD2 = 1.0e30f;
        for (size_t k = seg; k <= hiK; ++k) {
            const f32 ddx = raw[k].x - p.x;
            const f32 ddz = raw[k].z - p.z;
            const f32 d2 = ddx * ddx + ddz * ddz;
            if (d2 < bestD2) {
                bestD2 = d2;
                seg = k;
            }
        }
        const size_t next = glm::min(seg + 1, raw.size() - 1);
        const f32 ax = raw[next].x - raw[seg].x;
        const f32 az = raw[next].z - raw[seg].z;
        const f32 l2 = ax * ax + az * az;
        t = l2 > 1.0e-3f
                ? glm::clamp(((p.x - raw[seg].x) * ax + (p.z - raw[seg].z) * az) /
                                 l2,
                             0.0f, 1.0f)
                : 0.0f;
    };
    vector<Vec3> course = resample(smooth, 0.0f);
    // Wall pull-back: a smoothed point that climbed out of its channel
    // (the fill at the point stands above the water it carries) slides
    // back toward its raw position until it reads wet again — the curve
    // stays smooth where the floor is wide and follows the trace where
    // the channel is one cell (ironing a switchback inside a slot put
    // the course on the slot's wall: 6 km of a map's courses stood
    // > 30 m above their own water at extraction, measured). Only the
    // steps the pull stretched past 1.5 x the publication step are
    // split again (a full resample put a third of the points back on
    // the corners between two pulled ones).
    {
        constexpr f32 kWall = 2.0f;
        size_t seg = 0;
        for (Vec3& p : course) {
            f32 t = 0.0f;
            projectOnRaw(p, seg, t);
            const size_t next = glm::min(seg + 1, raw.size() - 1);
            const f32 level = glm::mix(raw[seg].y, raw[next].y, t);
            const auto dry = [&](const Vec3& q) {
                return bilinearWorld(spec, filled, q.x, q.z) - level > kWall;
            };
            if (!dry(p)) {
                continue;
            }
            const Vec3 rawP = glm::mix(raw[seg], raw[next], t);
            if (dry(rawP)) {
                p = rawP;
                continue;
            }
            Vec3 lo = p;
            Vec3 hi = rawP;
            for (i32 it = 0; it < 6; ++it) {
                const Vec3 mid = (lo + hi) * 0.5f;
                if (dry(mid)) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
            p = hi;
        }
        course = resample(course, stepLen * 1.5f);
    }
    // Width character (rivers should not all look alike): a per-river
    // factor hashed from the head position plus a slow modulation along
    // the course — deterministic, so the cache stays reproducible.
    const u32 riverSeed = core::hashU32(
        static_cast<u32>(static_cast<i32>(raw.front().x)) * 73856093u ^
        static_cast<u32>(static_cast<i32>(raw.front().z)) * 19349663u);
    const f32 riverFactor =
        0.7f + 0.6f * (static_cast<f32>(riverSeed) *
                       (1.0f / 4294967295.0f));
    river.points.clear();
    river.points.reserve(course.size());
    f32 outArc = 0.0f;
    f32 level = raw.front().y;
    size_t seg = 0;
    for (size_t i = 0; i < course.size(); ++i) {
        f32 step = 0.0f;
        if (i > 0) {
            step = dmath::hypot(course[i].x - course[i - 1].x,
                              course[i].z - course[i - 1].z);
            outArc += step;
        }
        f32 t = 0.0f;
        projectOnRaw(course[i], seg, t);
        const size_t next = glm::min(seg + 1, raw.size() - 1);
        // Gradient ratchet: the raw level is a priority-flood surface —
        // flat across every filled stretch (they read as ponds). The
        // water must DESCEND through them (minGradient), while never
        // digging more than maxDrop below the flood level; both terms
        // are non-increasing downstream, so monotonicity holds.
        const f32 rawLevel = glm::mix(raw[seg].y, raw[next].y, t);
        level = glm::max(
            glm::min(level - params.riverMinGradient * step, rawLevel),
            rawLevel - params.riverReprofileMaxDrop);
        RiverPoint pt;
        pt.x = course[i].x;
        pt.z = course[i].z;
        pt.surface = level;
        const f32 alongMod =
            0.85f + 0.3f * noise::value(riverSeed ^ 0x9e3779b9u,
                                        outArc * 0.011f, 0.0f);
        // Spring taper: a channel head EMERGES — hairline for the first
        // meters, full torrent width after ~45 m. A lake-fed head is a
        // RESUME, not a spring: it keeps its width from the first meter.
        const f32 spring =
            river.lakeFed
                ? 1.0f
                : glm::max(noise::smoothstep01(0.0f, 45.0f, outArc),
                           0.10f);
        pt.halfWidth = glm::mix(rawWidth[seg], rawWidth[next], t) *
                       riverFactor * alongMod * spring;
        river.points.push_back(pt);
    }
}

// A pond disc at a trouble spot: level just under the local surface,
// mask = filled disc; the finalize pass digs the basin (Lake::dug).
Lake makePond(f32 x, f32 z, f32 surface, f32 radius, f32 texel) {
    Lake pond;
    pond.dug = 1;
    pond.level = surface - 0.1f;
    pond.minX = x - radius;
    pond.maxX = x + radius;
    pond.minZ = z - radius;
    pond.maxZ = z + radius;
    pond.maskTexel = texel;
    pond.maskWidth =
        static_cast<u32>(std::lround(2.0f * radius / texel)) + 1;
    pond.maskHeight = pond.maskWidth;
    pond.mask.assign(static_cast<size_t>(pond.maskWidth) *
                         pond.maskHeight,
                     0);
    for (u32 row = 0; row < pond.maskHeight; ++row) {
        for (u32 col = 0; col < pond.maskWidth; ++col) {
            const f32 px = pond.minX + static_cast<f32>(col) * texel;
            const f32 pz = pond.minZ + static_cast<f32>(row) * texel;
            if ((px - x) * (px - x) + (pz - z) * (pz - z) <=
                radius * radius) {
                pond.mask[static_cast<size_t>(row) * pond.maskWidth +
                          col] = 1;
                ++pond.cells;
            }
        }
    }
    return pond;
}

struct PondSpot {
    f32 x;
    f32 z;
    f32 surface;
    f32 radius;
};

// Proximity merge: a course that drifts within ribbon reach of an
// EARLIER course is truncated there and snapped onto it; the seam gets a
// pond spot. Run once on the raw traces AND once on the smoothed set —
// smoothing moves the courses, creating overlaps the raw pass never saw.
void mergeByProximity(vector<River>& rivers, f32 reachFactor,
                      vector<PondSpot>& spots) {
    struct HashedPoint {
        f32 x;
        f32 z;
        f32 halfWidth;
        f32 surface;
    };
    std::unordered_map<u64, vector<HashedPoint>> hash;
    constexpr f32 kHashCell = 24.0f;
    const auto hashKey = [](i32 hx, i32 hz) {
        return (static_cast<u64>(static_cast<u32>(hx)) << 32) |
               static_cast<u64>(static_cast<u32>(hz));
    };
    for (River& river : rivers) {
        size_t cutAt = river.points.size();
        for (size_t p = 0;
             p < river.points.size() && cutAt == river.points.size();
             ++p) {
            const RiverPoint& pt = river.points[p];
            const i32 hx = static_cast<i32>(std::floor(pt.x / kHashCell));
            const i32 hz = static_cast<i32>(std::floor(pt.z / kHashCell));
            for (i32 dz = -1; dz <= 1 && cutAt == river.points.size();
                 ++dz) {
                for (i32 dx = -1;
                     dx <= 1 && cutAt == river.points.size(); ++dx) {
                    const auto it = hash.find(hashKey(hx + dx, hz + dz));
                    if (it == hash.end()) {
                        continue;
                    }
                    for (const HashedPoint& other : it->second) {
                        const f32 reach = (pt.halfWidth +
                                           other.halfWidth) *
                                          reachFactor;
                        if (dmath::hypot(pt.x - other.x, pt.z - other.z) <
                            reach) {
                            cutAt = p;
                            RiverPoint snap = pt;
                            snap.x = other.x;
                            snap.z = other.z;
                            snap.surface =
                                glm::min(pt.surface, other.surface);
                            river.points.resize(p + 1);
                            river.points.push_back(snap);
                            // Pool-sized, never puddle-sized (see the
                            // hairpin spot below).
                            spots.push_back(
                                { snap.x, snap.z, snap.surface,
                                  glm::clamp((snap.halfWidth +
                                              other.halfWidth) *
                                                 2.2f,
                                             15.0f, 40.0f) });
                            break;
                        }
                    }
                }
            }
        }
        for (const RiverPoint& pt : river.points) {
            const i32 hx = static_cast<i32>(std::floor(pt.x / kHashCell));
            const i32 hz = static_cast<i32>(std::floor(pt.z / kHashCell));
            hash[hashKey(hx, hz)].push_back(
                { pt.x, pt.z, pt.halfWidth, pt.surface });
        }
    }
}

} // namespace

vector<Lake> extractLakes(const GridSpec& spec, const vector<f32>& height,
                          const vector<f32>& filled,
                          const HydrologyParams& params,
                          vector<f32>* lakeDepthOut) {
    const size_t cells = spec.cells();
    // Lakes: connected components of filled-above-ground, flood-fill
    // labelled. The component's lowest routing height is the spill level
    // (the epsilon ramp only rises from there).
    vector<f32> lakeDepth(cells, 0.0f);
    for (size_t i = 0; i < cells; ++i) {
        const f32 depth = filled[i] - height[i];
        if (depth > params.minLakeDepth && height[i] > params.seaLevel) {
            lakeDepth[i] = depth;
        }
    }
    vector<Lake> lakes;
    vector<u32> label(cells, 0);
    const i32 n = static_cast<i32>(spec.n);
    u32 nextLabel = 0;
    vector<u32> stack;
    vector<u32> component;
    for (size_t seed = 0; seed < cells; ++seed) {
        if (lakeDepth[seed] <= 0.0f || label[seed] != 0) {
            continue;
        }
        ++nextLabel;
        Lake lake;
        lake.level = filled[seed];
        lake.minX = lake.maxX = spec.x(static_cast<u32>(seed % spec.n));
        lake.minZ = lake.maxZ = spec.z(static_cast<u32>(seed / spec.n));
        stack.assign(1, static_cast<u32>(seed));
        component.clear();
        label[seed] = nextLabel;
        while (!stack.empty()) {
            const u32 i = stack.back();
            stack.pop_back();
            component.push_back(i);
            ++lake.cells;
            const i32 cx = static_cast<i32>(i % spec.n);
            const i32 cz = static_cast<i32>(i / spec.n);
            const f32 wx = spec.x(static_cast<u32>(cx));
            const f32 wz = spec.z(static_cast<u32>(cz));
            lake.level = glm::min(lake.level, filled[i]);
            lake.minX = glm::min(lake.minX, wx);
            lake.maxX = glm::max(lake.maxX, wx);
            lake.minZ = glm::min(lake.minZ, wz);
            lake.maxZ = glm::max(lake.maxZ, wz);
            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    const i32 px = cx + dx;
                    const i32 pz = cz + dz;
                    if (px < 0 || pz < 0 || px >= n || pz >= n) {
                        continue;
                    }
                    const size_t p = static_cast<size_t>(pz) * spec.n +
                                     static_cast<size_t>(px);
                    if (lakeDepth[p] > 0.0f && label[p] == 0) {
                        label[p] = nextLabel;
                        stack.push_back(static_cast<u32>(p));
                    }
                }
            }
        }
        if (static_cast<f32>(lake.cells) * spec.texelSize *
                spec.texelSize >=
            params.minLakeArea) {
            // Bbox-local basin mask (the render/query footprint).
            lake.maskTexel = spec.texelSize;
            lake.maskWidth =
                static_cast<u32>(std::lround((lake.maxX - lake.minX) /
                                             spec.texelSize)) +
                1;
            lake.maskHeight =
                static_cast<u32>(std::lround((lake.maxZ - lake.minZ) /
                                             spec.texelSize)) +
                1;
            lake.mask.assign(static_cast<size_t>(lake.maskWidth) *
                                 lake.maskHeight,
                             0);
            for (const u32 i : component) {
                const f32 wx = spec.x(i % spec.n);
                const f32 wz = spec.z(i / spec.n);
                const u32 mx = static_cast<u32>(std::lround(
                    (wx - lake.minX) / spec.texelSize));
                const u32 mz = static_cast<u32>(std::lround(
                    (wz - lake.minZ) / spec.texelSize));
                lake.mask[static_cast<size_t>(mz) * lake.maskWidth + mx] =
                    1;
            }
            lakes.push_back(std::move(lake));
        }
    }
    if (lakeDepthOut) {
        *lakeDepthOut = std::move(lakeDepth);
    }
    return lakes;
}

namespace {

// The meander cutoff (HydrologyParams::neckMaxWidth and the neck
// params) on the pierced
// ground: a flood and a routing, the candidates (findThinNecks), then
// the notches thinnest first, each loop once (cutThinNeck). A loop
// nested in a breached one waits for the next pass (the routing is
// read again on the cut ground); the loop ends the first quiet pass.
struct NeckCand {
    u32 c, d;       // the upstream and the downstream channel cell
    f32 neck, loop; // m across, m of course between them
    f32 rise;       // the fin over both waters, m
    f32 axisCut;    // the deepest cut on the notch's axis, m
};

// Every channel cell (area >= neckMinArea, bed within minLakeDepth of
// the surface — the pierce's basin test: a flow path over a standing
// water loops around peninsulas no current cuts, a 144 m notch through
// a lake's headland, measured on the golden map) walks its receivers;
// the nearest cell of its own path further than neckMinLoop along it
// and within neckMaxWidth across (the loop at least neckLoopRatio
// times the neck) names a candidate when the ground on the straight
// line between them stands neckMinRise over both waters. Thinnest
// first.
vector<NeckCand> findThinNecks(const GridSpec& spec, const vector<f32>& ground,
                               const vector<f32>& filled,
                               const FlowRouting& flow,
                               const HydrologyParams& params, u32 maxSteps) {
    const size_t cells = spec.cells();
    const i32 n = static_cast<i32>(spec.n);
    const auto xOf = [&](u32 i) { return spec.x(i % spec.n); };
    const auto zOf = [&](u32 i) { return spec.z(i / spec.n); };
    const auto groundAt = [&](f32 x, f32 z) {
        const GridSpec::Cell c = spec.cellOf(x, z);
        const i32 cx = glm::clamp(c.col, 0, n - 1);
        const i32 cz = glm::clamp(c.row, 0, n - 1);
        return ground[static_cast<size_t>(cz) * spec.n + static_cast<size_t>(cx)];
    };
    const auto channel = [&](u32 i) {
        return filled[i] - ground[i] <= params.minLakeDepth;
    };
    vector<NeckCand> cands;
    for (size_t c = 0; c < cells; ++c) {
        if (flow.area[c] < params.neckMinArea ||
            ground[c] <= params.seaLevel || !channel(static_cast<u32>(c))) {
            continue;
        }
        const f32 cx = xOf(static_cast<u32>(c));
        const f32 cz = zOf(static_cast<u32>(c));
        u32 cur = static_cast<u32>(c);
        f32 s = 0.0f;
        NeckCand best {};
        bool found = false;
        for (u32 step = 0; step < maxSteps; ++step) {
            const u32 next = flow.receiver[cur];
            if (next == cur) {
                break;
            }
            s += flow.recvDist[cur];
            cur = next;
            if (s < params.neckMinLoop) {
                continue;
            }
            const f32 neck = dmath::hypot(xOf(cur) - cx, zOf(cur) - cz);
            if (neck > params.neckMaxWidth ||
                s < params.neckLoopRatio * neck || !channel(cur)) {
                continue;
            }
            if (!found || neck < best.neck) {
                best = { static_cast<u32>(c), cur, neck, s, 0.0f, 0.0f };
                found = true;
            }
        }
        if (!found) {
            continue;
        }
        const f32 water = glm::max(filled[c], filled[best.d]);
        const f32 dx = xOf(best.d) - cx;
        const f32 dz = zOf(best.d) - cz;
        const f32 len = glm::max(best.neck, 1.0f);
        f32 rise = -1.0e30f;
        f32 axisCut = 0.0f;
        const f32 bedA = ground[c];
        const f32 bedB = glm::min(ground[best.d], bedA);
        for (f32 t = 0.0f; t <= len; t += 0.5f * spec.texelSize) {
            const f32 g = groundAt(cx + dx * t / len, cz + dz * t / len);
            rise = glm::max(rise, g - water);
            axisCut = glm::max(axisCut, g - glm::mix(bedA, bedB, t / len));
        }
        if (rise < params.neckMinRise) {
            continue;
        }
        best.rise = rise;
        best.axisCut = axisCut;
        cands.push_back(best);
    }
    std::sort(cands.begin(), cands.end(),
              [](const NeckCand& a, const NeckCand& b) {
                  // A total order: neck lengths come in texel steps and
                  // tie often, and the cuts are made in this order.
                  return a.neck < b.neck || (a.neck == b.neck && a.c < b.c);
              });
    return cands;
}

struct NeckCut {
    f32 deepest { 0.0f }; // the largest cut of one cell, m
    u32 cells { 0 };      // cells lowered
};

// The notch across one neck: straight, at the course's gabarit (the
// pierce band's V floor), the bed a ramp from the upstream bed to the
// downstream one, the flanks at the gorge wall slope. Only cells whose
// projection falls on the neck are touched, and the flank bound is
// LOCAL as the gorge cut's (boundedCut: no cell loses more than the
// notch cuts on its axis, fading at the wall slope with the distance
// past the band and past the segment's ends), so the loop's outer
// walls stand and the fin between the arms goes.
NeckCut cutThinNeck(const GridSpec& spec, vector<f32>& ground,
                    const FlowRouting& flow, const HydrologyParams& params,
                    const NeckCand& k, const vector<f32>* cutFloor) {
    NeckCut out;
    const i32 n = static_cast<i32>(spec.n);
    const f32 ax = spec.x(k.c % spec.n), az = spec.z(k.c / spec.n);
    const f32 bx = spec.x(k.d % spec.n), bz = spec.z(k.d / spec.n);
    const f32 len = glm::max(k.neck, 1.0f);
    const f32 ux = (bx - ax) / len;
    const f32 uz = (bz - az) / len;
    const f32 bedA = ground[k.c];
    const f32 bedB = glm::min(ground[k.d], bedA);
    const f32 bandHalf = glm::clamp(
        riverLawHalfWidth(params.widthLaw(), flow.area[k.c]),
        1.25f * spec.texelSize, 6.0f * spec.texelSize);
    const f32 side = glm::max(params.gorgeWallSlope, 0.1f);
    const f32 flankBound = k.axisCut + 2.0f;
    const f32 reach = bandHalf + flankBound / side + spec.texelSize;
    const GridSpec::CellRange range = spec.cellRange(
        glm::min(ax, bx) - reach, glm::min(az, bz) - reach,
        glm::max(ax, bx) + reach, glm::max(az, bz) + reach);
    const i32 c0 = glm::max(range.c0, 0);
    const i32 c1 = glm::min(range.c1, n - 1);
    const i32 r0 = glm::max(range.r0, 0);
    const i32 r1 = glm::min(range.r1, n - 1);
    for (i32 row = r0; row <= r1; ++row) {
        for (i32 col = c0; col <= c1; ++col) {
            const f32 px = spec.x(static_cast<u32>(col)) - ax;
            const f32 pz = spec.z(static_cast<u32>(row)) - az;
            const f32 t = px * ux + pz * uz;
            if (t < -bandHalf || t > len + bandHalf) {
                continue;
            }
            const f32 q = std::abs(px * -uz + pz * ux);
            const f32 lateral = glm::max(q - bandHalf, 0.0f) +
                                glm::max(glm::max(-t, t - len), 0.0f);
            const f32 bed = glm::mix(bedA, bedB, glm::clamp(t / len, 0.0f, 1.0f));
            const f32 target =
                notchTarget(bed, glm::min(q, bandHalf), lateral, side);
            const size_t p = static_cast<size_t>(row) * spec.n +
                             static_cast<size_t>(col);
            const f32 needed = ground[p] - target;
            if (needed <= 0.0f) {
                continue;
            }
            f32 cut = boundedCut(needed, flankBound, lateral, side);
            if (cutFloor) {
                cut = glm::min(cut, glm::max(ground[p] - (*cutFloor)[p], 0.0f));
            }
            if (cut > 0.0f) {
                out.deepest = glm::max(out.deepest, cut);
                ground[p] -= cut;
                ++out.cells;
            }
        }
    }
    return out;
}

// The fill of a ground that the passes only ever cut, carried from one
// reading to the next: the first floods the window, the next ones lower
// the fill from the cells cut since (priorityFloodLower — the same
// bytes as a flood of the cut ground). A cell found raised floods the
// window again.
class CarriedFill {
public:
    CarriedFill(const GridSpec& spec, const HydrologyParams& params,
                const vector<f32>& epsScale)
        : spec_(spec), params_(params), epsScale_(epsScale) {}

    // The fill of `ground` as it stands now.
    const vector<f32>& of(const vector<f32>& ground) {
        bool flood = fill_.empty();
        if (!flood) {
            cut_.clear();
            for (size_t i = 0; i < ground.size(); ++i) {
                if (ground[i] != stood_[i]) {
                    cut_.push_back(static_cast<u32>(i));
                    flood = flood || !(ground[i] < stood_[i]);
                }
            }
        }
        if (flood) {
            fill_ = priorityFloodFill(spec_, ground, params_.seaLevel,
                                      params_.minSlope, &epsScale_);
        } else if (!cut_.empty()) {
            priorityFloodLower(spec_, ground, params_.seaLevel,
                               params_.minSlope, &epsScale_, cut_, fill_);
        }
        stood_ = ground;
        return fill_;
    }
    // The ground the fill was last read on.
    const vector<f32>& ground() const { return stood_; }

private:
    const GridSpec& spec_;
    const HydrologyParams& params_;
    const vector<f32>& epsScale_;
    vector<f32> fill_;
    vector<f32> stood_;
    vector<u32> cut_;
};

u32 breachThinNecksPass(const GridSpec& spec, vector<f32>& ground,
                        const HydrologyParams& params, CarriedFill& carried,
                        u32 pass, const vector<f32>* cutFloor) {
    constexpr f32 kWalk = 2048.0f; // m of course walked per cell
    const auto start = std::chrono::steady_clock::now();
    const vector<f32>& filled = carried.of(ground);
    const FlowRouting flow =
        routeFlowUnordered(spec, filled, ground, params.seaLevel);
    const u32 maxSteps = static_cast<u32>(std::lround(kWalk / spec.texelSize));
    const vector<NeckCand> cands =
        findThinNecks(spec, ground, filled, flow, params, maxSteps);
    vector<u8> taken(spec.cells(), 0);
    vector<u32> path;
    u32 breached = 0, skipped = 0, cutCells = 0;
    f32 deepest = 0.0f;
    f64 neckSum = 0.0, loopSum = 0.0, riseSum = 0.0;
    std::string top;
    for (const NeckCand& k : cands) {
        path.clear();
        u32 cur = k.c;
        bool clash = false;
        for (u32 step = 0; step <= maxSteps; ++step) {
            if (taken[cur]) {
                clash = true;
                break;
            }
            path.push_back(cur);
            if (cur == k.d) {
                break;
            }
            const u32 next = flow.receiver[cur];
            if (next == cur) {
                clash = true;
                break;
            }
            cur = next;
        }
        if (clash || cur != k.d) {
            ++skipped;
            continue;
        }
        for (const u32 p : path) {
            taken[p] = 1;
        }
        const NeckCut cut =
            cutThinNeck(spec, ground, flow, params, k, cutFloor);
        deepest = glm::max(deepest, cut.deepest);
        cutCells += cut.cells;
        ++breached;
        neckSum += k.neck;
        loopSum += k.loop;
        riseSum += k.rise;
        if (top.size() < 700) {
            char buf[128];
            std::snprintf(buf, sizeof(buf),
                          " | (%.0f, %.0f) neck %.0f m, loop %.0f m, fin +%.0f m, "
                          "%.1f km2",
                          0.5f * (spec.x(k.c % spec.n) + spec.x(k.d % spec.n)),
                          0.5f * (spec.z(k.c / spec.n) + spec.z(k.d / spec.n)),
                          k.neck, k.loop, k.rise, flow.area[k.c] / 1.0e6f);
            top += buf;
        }
    }
    LOG_INFO("neck breach pass {} ({:.0f} m grid): {} candidates, {} necks "
             "breached (neck mean {:.0f} m, loop mean {:.0f} m, fin mean "
             "+{:.0f} m, deepest cut {:.0f} m, {} cells), {} skipped on a "
             "breached loop | {:.2f} s{}",
             pass, spec.texelSize, cands.size(), breached,
             breached ? neckSum / breached : 0.0,
             breached ? loopSum / breached : 0.0,
             breached ? riseSum / breached : 0.0, deepest, cutCells, skipped,
             std::chrono::duration<f64>(std::chrono::steady_clock::now() - start)
                 .count(),
             top);
    return breached;
}

void breachThinNecks(const GridSpec& spec, vector<f32>& ground,
                     const HydrologyParams& params, CarriedFill& carried,
                     const vector<f32>* cutFloor = nullptr) {
    for (u32 pass = 0; pass < 4; ++pass) {
        if (breachThinNecksPass(spec, ground, params, carried, pass,
                                cutFloor) == 0) {
            break;
        }
    }
}

} // namespace

void pierceLakeOutlets(const GridSpec& spec, vector<f32>& ground,
                       const HydrologyParams& params,
                       const vector<f32>* cutFloor,
                       const std::atomic<bool>* cancel) {
    if (!params.lakePiercing) {
        return;
    }
    const size_t cells = spec.cells();
    const i32 n = static_cast<i32>(spec.n);
    const vector<f32> epsScalePierce = hydroEpsScale(spec);
    // The fill of the ground, carried from pass to pass and on to the
    // necks.
    CarriedFill carried { spec, params, epsScalePierce };
    // A drained bowl can reveal the next basin downstream: iterate,
    // bounded (the whole loop ends early the first quiet pass).
    for (u32 pass = 0; pass < 16; ++pass) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            return;
        }
        // Pass clock: pierce passes dominate the map hydrology budget
        // (each one re-floods and re-routes the whole window) — the
        // per-pass line is what sizes the perf levers.
        const auto passStart = std::chrono::steady_clock::now();
        const vector<f32>& filled = carried.of(ground);
        const auto floodEnd = std::chrono::steady_clock::now();
        // The basins of a pass are read on the pass-START ground, the
        // surface `filled` was computed from; the notches land on
        // `ground`. Reading the live ground made every cell a ramp had
        // just lowered look like a basin hundreds of metres deep (its
        // filled level still the old one) — pierced in turn with
        // another 3 km ramp: ramps begat basins begat ramps, a mean
        // 18 m cut over a map, order- and window-dependent (the
        // trenches and cliffs on the map lines, measured).
        const vector<f32>& passGround = carried.ground();
        // Accumulation on this pass's surface: the notch band is cut
        // at the LAW gabarit of the discharge crossing the gate — the
        // course that will run there (sizing it on the basin's cell
        // count cut 60 m beds for 16 m rivers, measured dev). LAZY:
        // the route is the pass's dominant cost and only pierced
        // gates read it — a quiet pass (and every floor-skipped
        // basin) never pays it.
        vector<f32> passArea;
        f64 routeSec = 0.0;
        const auto areaAt = [&](size_t i) -> f32 {
            if (passArea.empty()) {
                const auto t0 = std::chrono::steady_clock::now();
                passArea =
                    routeFlowUnordered(spec, filled, passGround,
                                       params.seaLevel)
                        .area;
                routeSec += std::chrono::duration<f64>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
            }
            return passArea[i];
        };
        vector<u32> label(cells, 0);
        u32 nextLabel = 0;
        u32 pierced = 0;
        u32 gorges = 0; // locks at/over lakeDeepPierce — the gorge cuts
        u32 rampsRun = 0, rampStepsAll = 0, rampStepsMax = 0;
        f64 rampSlopeSum = 0.0;
        f32 deepestLock = 0.0f;
        // Ridge cells: a course cell cut deeper than the basin's lock
        // (a ridge across the ramp). The band is bounded by the lock
        // alone: a one-cell slot (the flank cells counted as left).
        u32 slotCells = 0, slotRamps = 0, slotFlanksSkipped = 0;
        f32 slotDeepest = 0.0f;
        bool rampHadSlot = false;
        vector<u32> stack;
        vector<u32> component;
        for (size_t seed = 0; seed < cells; ++seed) {
            if (label[seed] != 0 ||
                filled[seed] - passGround[seed] <= params.minLakeDepth ||
                passGround[seed] <= params.seaLevel) {
                continue;
            }
            ++nextLabel;
            stack.assign(1, static_cast<u32>(seed));
            label[seed] = nextLabel;
            component.clear();
            f32 level = filled[seed];
            f32 floor = passGround[seed];
            while (!stack.empty()) {
                const u32 i = stack.back();
                stack.pop_back();
                component.push_back(i);
                level = glm::min(level, filled[i]);
                floor = glm::min(floor, passGround[i]);
                const i32 cx = static_cast<i32>(i % spec.n);
                const i32 cz = static_cast<i32>(i / spec.n);
                for (i32 dz = -1; dz <= 1; ++dz) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const i32 px = cx + dx;
                        const i32 pz = cz + dz;
                        if (px < 0 || pz < 0 || px >= n || pz >= n) {
                            continue;
                        }
                        const size_t p =
                            static_cast<size_t>(pz) * spec.n +
                            static_cast<size_t>(px);
                        if (label[p] == 0 &&
                            filled[p] - passGround[p] >
                                params.minLakeDepth &&
                            passGround[p] > params.seaLevel) {
                            label[p] = nextLabel;
                            stack.push_back(static_cast<u32>(p));
                        }
                    }
                }
            }
            const f32 lockDepth = level - floor;
            const f32 areaWorld = static_cast<f32>(component.size()) *
                                  spec.texelSize * spec.texelSize;
            // Pierce floor: a micro-bowl (small AND shallow) is left
            // as a filled flat — extraction ignores it (minLakeArea)
            // and the profile fill bridges it.
            if (areaWorld < params.pierceMinArea &&
                lockDepth < params.pierceMinDepth) {
                continue;
            }
            if (lockDepth >= params.lakeKeepDepth &&
                lockDepth < params.lakeDeepPierce &&
                areaWorld >= params.lakeKeepArea) {
                continue; // earns its lake (see the band in the hpp)
            }
            // The SPILL: the outside neighbour the flood pours into
            // (the lowest filled beside the rim). Notch the gate down
            // to just above the basin floor, then ramp the notch
            // downstream along the steepest filled descent until the
            // ground takes over.
            size_t gate = cells;
            size_t pour = cells;
            f32 best = 1.0e30f;
            for (const u32 i : component) {
                const i32 cx = static_cast<i32>(i % spec.n);
                const i32 cz = static_cast<i32>(i / spec.n);
                for (i32 dz = -1; dz <= 1; ++dz) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const i32 px = cx + dx;
                        const i32 pz = cz + dz;
                        if (px < 0 || pz < 0 || px >= n || pz >= n) {
                            continue;
                        }
                        const size_t p =
                            static_cast<size_t>(pz) * spec.n +
                            static_cast<size_t>(px);
                        if (label[p] == nextLabel) {
                            continue;
                        }
                        if (filled[p] < best) {
                            best = filled[p];
                            gate = i;
                            pour = p;
                        }
                    }
                }
            }
            if (pour >= cells) {
                continue;
            }
            f32 ramp = floor + 0.3f;
            // The notch is a BAND at the gabarit of the course it
            // will carry, with ~35-degree sides — a one-cell slot
            // was invisible to the bilinear fine transfer and the
            // smoothed polylines left it (half the fleuve points sat
            // 16+ m under the published walls, measured).
            const f32 bandHalf = glm::clamp(
                riverLawHalfWidth(params.widthLaw(), areaAt(gate)),
                1.25f * 16.0f, 6.0f * 16.0f);
            // A cut never goes under the cell's floor (the line lock).
            const auto floored = [&](size_t p, f32 level) {
                return cutFloor ? glm::max(level, (*cutFloor)[p]) : level;
            };
            const auto lowerBand = [&](size_t center, f32 level0) {
                const i32 cx = static_cast<i32>(center % spec.n);
                const i32 cz = static_cast<i32>(center / spec.n);
                const f32 centreCut = passGround[center] - level0;
                if (centreCut > lockDepth + 2.0f) {
                    ++slotCells;
                    rampHadSlot = true;
                    slotDeepest = glm::max(slotDeepest, centreCut);
                }
                const f32 flankBound = lockDepth + 2.0f;
                // The loop reaches where the fading bound daylights.
                const i32 reachR = static_cast<i32>(std::ceil(
                                       (bandHalf + flankBound / 0.7f) /
                                       spec.texelSize)) +
                                   1;
                for (i32 dz = -reachR; dz <= reachR; ++dz) {
                    for (i32 dx = -reachR; dx <= reachR; ++dx) {
                        const i32 px = cx + dx;
                        const i32 pz = cz + dz;
                        if (px < 0 || pz < 0 || px >= n || pz >= n) {
                            continue;
                        }
                        const f32 dist =
                            std::sqrt(static_cast<f32>(dx * dx +
                                                       dz * dz)) *
                            spec.texelSize;
                        const f32 inner = glm::min(dist, bandHalf);
                        const f32 lateral =
                            glm::max(dist - bandHalf, 0.0f);
                        const f32 target =
                            notchTarget(level0, inner, lateral, 0.7f);
                        const size_t p =
                            static_cast<size_t>(pz) * spec.n +
                            static_cast<size_t>(px);
                        // The band drains a basin lockDepth deep: no
                        // cell beside the course loses more than that.
                        // Unbounded, the band (up to
                        // 192 m wide) carved every canyon wall its ramp
                        // ran along down to the ramp — 300 m cuts from
                        // 20 m basins, half the cut volume of a map
                        // (measured). The course cell itself always
                        // reaches the ramp.
                        const f32 needed = passGround[p] - target;
                        if (needed <= 0.0f) {
                            continue;
                        }
                        if (dist > 0.0f) {
                            const f32 cut =
                                boundedCut(needed, flankBound, lateral, 0.7f);
                            slotFlanksSkipped +=
                                cut < needed && centreCut > lockDepth + 2.0f;
                            if (cut > 0.0f) {
                                ground[p] = glm::min(
                                    ground[p],
                                    floored(p, passGround[p] - cut));
                            }
                            continue;
                        }
                        ground[p] = glm::min(ground[p], floored(p, target));
                    }
                }
            };
            if (lockDepth >= params.lakeDeepPierce) {
                ++gorges;
                deepestLock = glm::max(deepestLock, lockDepth);
            }
            rampHadSlot = false;
            lowerBand(gate, ramp);
            // ~3 km of downstream ramp in world length, texel-free.
            const u32 maxRampSteps = static_cast<u32>(
                std::lround(3072.0f / spec.texelSize));
            const f32 minGradient =
                glm::max(params.riverMinGradient, 1.0e-3f);
            f32 rampSlope = minGradient;
            if (params.pierceRampSlope > minGradient) {
                // The landing: walk the steepest filled descent (the
                // ramp's own path below) and take the STEEPEST straight
                // line from the notch down to a cell of it — the ramp
                // lands on the ground as early as the cap allows
                // instead of trenching at the minimum gradient toward
                // a far daylight. Steeper than the cap: the cap (a
                // reduced fall where the ground first dips under it).
                f32 steepest = -1.0e30f;
                size_t probe = pour;
                for (u32 step = 1; step <= maxRampSteps; ++step) {
                    const f32 run = static_cast<f32>(step) * spec.texelSize;
                    steepest = glm::max(steepest, (ramp - ground[probe]) / run);
                    if (steepest >= params.pierceRampSlope) {
                        break;
                    }
                    const i32 cx = static_cast<i32>(probe % spec.n);
                    const i32 cz = static_cast<i32>(probe / spec.n);
                    size_t next = probe;
                    f32 lowest = filled[probe];
                    for (i32 dz = -1; dz <= 1; ++dz) {
                        for (i32 dx = -1; dx <= 1; ++dx) {
                            const i32 px = cx + dx;
                            const i32 pz = cz + dz;
                            if (px < 0 || pz < 0 || px >= n || pz >= n) {
                                continue;
                            }
                            const size_t p =
                                static_cast<size_t>(pz) * spec.n +
                                static_cast<size_t>(px);
                            if (filled[p] < lowest) {
                                lowest = filled[p];
                                next = p;
                            }
                        }
                    }
                    if (next == probe) {
                        break;
                    }
                    probe = next;
                }
                rampSlope = glm::clamp(steepest, minGradient,
                                       params.pierceRampSlope);
            }
            size_t cur = pour;
            u32 rampSteps = 0;
            for (u32 step = 0; step < maxRampSteps; ++step) {
                ramp -= rampSlope * spec.texelSize;
                if (ground[cur] <= ramp) {
                    break; // daylight: the land already falls away
                }
                lowerBand(cur, ramp);
                ++rampSteps;
                const i32 cx = static_cast<i32>(cur % spec.n);
                const i32 cz = static_cast<i32>(cur / spec.n);
                size_t next = cur;
                f32 lowest = filled[cur];
                for (i32 dz = -1; dz <= 1; ++dz) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const i32 px = cx + dx;
                        const i32 pz = cz + dz;
                        if (px < 0 || pz < 0 || px >= n || pz >= n) {
                            continue;
                        }
                        const size_t p =
                            static_cast<size_t>(pz) * spec.n +
                            static_cast<size_t>(px);
                        if (filled[p] < lowest) {
                            lowest = filled[p];
                            next = p;
                        }
                    }
                }
                if (next == cur) {
                    break; // a pit on the way: the next pass sees it
                }
                cur = next;
            }
            ++pierced;
            slotRamps += rampHadSlot ? 1 : 0;
            if (rampSteps > 0) {
                ++rampsRun;
                rampStepsAll += rampSteps;
                rampStepsMax = glm::max(rampStepsMax, rampSteps);
                rampSlopeSum += rampSlope;
            }
        }
        // What the pass actually lowered. A pass that lowered nothing
        // leaves the next one the same ground, hence the same flood, the
        // same basins and the same refused cuts (a basin whose notch the
        // line lock forbids pierces forever): the loop is over.
        u32 lowered = 0;
        for (size_t i = 0; i < cells; ++i) {
            lowered += ground[i] != passGround[i];
        }
        LOG_INFO("pierce pass {}: {} basins, {} pierced, {} cell(s) lowered "
                 "({} gorges, "
                 "deepest lock {:.0f} m), ramps {} (mean {:.0f} m, longest "
                 "{:.0f} m, slope mean {:.1f} %) | ridges: {} ramps, {} "
                 "cells, deepest {:.0f} m, {} flank cells left | flood "
                 "{:.2f} s, route {:.2f} s",
                 pass, nextLabel, pierced, lowered, gorges, deepestLock,
                 rampsRun,
                 rampsRun ? static_cast<f32>(rampStepsAll) * spec.texelSize /
                                static_cast<f32>(rampsRun)
                          : 0.0f,
                 static_cast<f32>(rampStepsMax) * spec.texelSize,
                 rampsRun ? 100.0 * rampSlopeSum / rampsRun : 0.0,
                 slotRamps, slotCells, slotDeepest, slotFlanksSkipped,
                 std::chrono::duration<f64>(floodEnd - passStart)
                     .count(),
                 routeSec);
        if (pierced == 0 || lowered == 0) {
            break;
        }
        if (pass == 15) {
            LOG_WARN("pierce: pass budget exhausted with {} basins "
                     "still piercing — a stable un-drainable set",
                     pierced);
        }
    }
    // The drained ground is final: cut the meander necks it left.
    breachThinNecks(spec, ground, params, carried, cutFloor);
}

vector<f32> drainageArea(const GridSpec& spec,
                         const vector<f32>& height,
                         const HydrologyParams& params) {
    const vector<f32> epsScale = hydroEpsScale(spec);
    const vector<f32> filled = priorityFloodFill(
        spec, height, params.seaLevel, params.minSlope, &epsScale);
    return routeFlowUnordered(spec, filled, height, params.seaLevel).area;
}

HydrologyResult extractHydrology(const GridSpec& spec,
                                 const vector<f32>& height,
                                 const HydrologyParams& params) {
    const size_t cells = spec.cells();
    HydrologyResult out;
    const vector<f32> epsScale = hydroEpsScale(spec);
    out.filled = priorityFloodFill(spec, height, params.seaLevel,
                                   params.minSlope, &epsScale);
    const FlowRouting flow =
        routeFlowUnordered(spec, out.filled, height, params.seaLevel);
    out.area = flow.area;
    out.lakes =
        extractLakes(spec, height, out.filled, params, &out.lakeDepth);
    const i32 n = static_cast<i32>(spec.n);

    // Rivers: channel cells (area over threshold, on land, not lake),
    // traced downstream from channel heads. A trace ends at the sea,
    // at base level, or when it merges into an already-traced channel
    // (the junction point is appended so ribbons connect). NO lake
    // breaks a course here: the trace rides the filled spill surface
    // across every basin, accepted lakes included, and the S5c carve
    // keeps the bed below it. Which points the published ribbon drops
    // is decided at SLICE emission, against the RECONCILED lakes —
    // cutting here against the window lakes left kilometre-long dry
    // gaps wherever the final ground shrank a window lake (measured:
    // ~40 gaps per map, audit 2026-10-12).
    vector<u8> acceptedLake(cells, 0);
    // Index of the accepted lake under each cell (-1 = none): the head
    // of an outlet course names its source lake (E5), and the lake's
    // catchment is the biggest accumulation its basin carries (the
    // spill routes it all through).
    vector<i32> lakeLabel(cells, -1);
    for (size_t lakeIdx = 0; lakeIdx < out.lakes.size(); ++lakeIdx) {
        Lake& lake = out.lakes[lakeIdx];
        for (u32 mz = 0; mz < lake.maskHeight; ++mz) {
            for (u32 mx = 0; mx < lake.maskWidth; ++mx) {
                if (!lake.mask[static_cast<size_t>(mz) * lake.maskWidth +
                               mx]) {
                    continue;
                }
                const i32 col = static_cast<i32>(std::lround(
                    (lake.minX + static_cast<f32>(mx) * spec.texelSize -
                     spec.originX) /
                    spec.texelSize));
                const i32 row = static_cast<i32>(std::lround(
                    (lake.minZ + static_cast<f32>(mz) * spec.texelSize -
                     spec.originZ) /
                    spec.texelSize));
                if (col >= 0 && row >= 0 && col < n && row < n) {
                    const size_t idx =
                        static_cast<size_t>(row) * spec.n +
                        static_cast<size_t>(col);
                    acceptedLake[idx] = 1;
                    lakeLabel[idx] = static_cast<i32>(lakeIdx);
                    lake.catchment =
                        glm::max(lake.catchment, out.area[idx]);
                }
            }
        }
    }
    vector<u8> channel(cells, 0);
    // Raw-trace floor in WORLD length (the trace drops one point per
    // cell): the shortest course worth keeping is ~96 m whatever the
    // window texel.
    const u32 minRawPoints = glm::max(
        3u, static_cast<u32>(std::lround(96.0f / spec.texelSize)));
    // Who claimed each channel cell (river index + 1): the junction
    // tests must ignore the CURRENT trace's own cells (the predecessor
    // is always an adjacent claimed cell).
    vector<u32> claimedBy(cells, 0);
    for (size_t i = 0; i < cells; ++i) {
        channel[i] = out.area[i] >= params.riverArea &&
                             height[i] > params.seaLevel &&
                             !acceptedLake[i]
                         ? 1
                         : 0;
    }
    // Channel heads: channel cells with no channel donor.
    vector<u8> hasChannelDonor(cells, 0);
    for (size_t i = 0; i < cells; ++i) {
        if (channel[i] && flow.receiver[i] != i) {
            hasChannelDonor[flow.receiver[i]] |= channel[i];
        }
    }
    const auto pointAt = [&](u32 i) {
        RiverPoint pt;
        const u32 cx = i % spec.n;
        const u32 cz = i / spec.n;
        pt.x = spec.x(cx);
        pt.z = spec.z(cz);
        pt.surface = out.filled[i];
        // Width: sub-sqrt growth of the drainage area, NARROWED by the
        // local slope — a steep torrent carries the same water fast and
        // stays a torrent; only the flats spread into wide rivers.
        const f32 base =
            params.widthCoef *
            dmath::pow(glm::max(out.area[i], 0.0f), params.widthExponent);
        const u32 xm = cx > 0 ? cx - 1 : 0;
        const u32 xp = glm::min(cx + 1, spec.n - 1);
        const u32 zm = cz > 0 ? cz - 1 : 0;
        const u32 zp = glm::min(cz + 1, spec.n - 1);
        const f32 gx = (height[static_cast<size_t>(cz) * spec.n + xp] -
                        height[static_cast<size_t>(cz) * spec.n + xm]) /
                       (static_cast<f32>(xp - xm) * spec.texelSize);
        const f32 gz = (height[static_cast<size_t>(zp) * spec.n + cx] -
                        height[static_cast<size_t>(zm) * spec.n + cx]) /
                       (static_cast<f32>(zp - zm) * spec.texelSize);
        const f32 slope = std::sqrt(gx * gx + gz * gz);
        const f32 narrow = glm::mix(
            1.0f, 0.45f,
            glm::clamp((slope - 0.05f) / (0.28f - 0.05f), 0.0f, 1.0f));
        // Raw floor of the trace only: the PUBLISHED brook floor
        // (FinalizeParams::brookMinHalfWidth) is applied by the fine
        // re-leveling, which floors every point of every course.
        pt.halfWidth = glm::max(base * narrow, 1.2f);
        pt.area = out.area[i];
        return pt;
    };
    vector<PondSpot> spots;
    const auto junctionPond = [&](const RiverPoint& at, f32 other) {
        // Pool-sized, never puddle-sized (see the hairpin spot below).
        // Capped: a confluence pool covers the SEAM — fleuve-sized
        // widths made 250 m discs whose dish carved semicircular
        // benches into every hillside junction (measured dev).
        spots.push_back({ at.x, at.z, at.surface,
                          glm::clamp((at.halfWidth + other) * 2.2f,
                                     15.0f, 40.0f) });
    };
    // Phase 1 — raw traces. A junction fires when the current cell OR
    // any 8-neighbour is already claimed: two courses one cell apart
    // (epsilon drainage follows the grid on flat floors) MERGE instead
    // of running side by side forever.
    vector<River> raw;
    for (size_t head = 0; head < cells; ++head) {
        if (!channel[head] || hasChannelDonor[head]) {
            continue;
        }
        River river;
        {
            const i32 hx = static_cast<i32>(head % spec.n);
            const i32 hz = static_cast<i32>(head / spec.n);
            // ~32 m reach: the fill jitter (E8) can start the outlet
            // off the shore mask — still that lake's river.
            const i32 rLake = glm::max(
                1, static_cast<i32>(
                       std::lround(32.0f / spec.texelSize)));
            for (i32 dz = -rLake; dz <= rLake && !river.lakeFed; ++dz) {
                for (i32 dx = -rLake; dx <= rLake && !river.lakeFed;
                     ++dx) {
                    const i32 px = hx + dx;
                    const i32 pz = hz + dz;
                    if (px >= 0 && pz >= 0 && px < n && pz < n &&
                        acceptedLake[static_cast<size_t>(pz) * spec.n +
                                     static_cast<size_t>(px)]) {
                        river.lakeFed = 1;
                        river.sourceLake =
                            lakeLabel[static_cast<size_t>(pz) * spec.n +
                                      static_cast<size_t>(px)];
                    }
                }
            }
        }
        const u32 myId = static_cast<u32>(raw.size()) + 1;
        u32 i = static_cast<u32>(head);
        while (true) {
            river.points.push_back(pointAt(i));
            if (claimedBy[i] != 0 && claimedBy[i] != myId) {
                junctionPond(river.points.back(),
                             river.points.back().halfWidth);
                break;
            }
            claimedBy[i] = myId;
            // Own cells only (the shared junction cell would leak the
            // RECEIVING river's drainage into a tributary's tier).
            river.mouthArea = glm::max(river.mouthArea, out.area[i]);
            const i32 cx = static_cast<i32>(i % spec.n);
            const i32 cz = static_cast<i32>(i / spec.n);
            u32 neighbourJunction = 0;
            bool hasNeighbour = false;
            // ~16 m junction reach whatever the texel: two parallel
            // courses one LEGACY cell apart must still merge.
            const i32 rJ = glm::max(
                1, static_cast<i32>(
                       std::lround(16.0f / spec.texelSize)));
            for (i32 dz = -rJ; dz <= rJ && !hasNeighbour; ++dz) {
                for (i32 dx = -rJ; dx <= rJ && !hasNeighbour; ++dx) {
                    if (dx == 0 && dz == 0) {
                        continue;
                    }
                    const i32 px = cx + dx;
                    const i32 pz = cz + dz;
                    if (px < 0 || pz < 0 || px >= n || pz >= n) {
                        continue;
                    }
                    const size_t p = static_cast<size_t>(pz) * spec.n +
                                     static_cast<size_t>(px);
                    if (claimedBy[p] != 0 && claimedBy[p] != myId &&
                        channel[p] &&
                        flow.receiver[i] != static_cast<u32>(p)) {
                        neighbourJunction = static_cast<u32>(p);
                        hasNeighbour = true;
                    }
                }
            }
            if (hasNeighbour) {
                river.points.push_back(pointAt(neighbourJunction));
                junctionPond(river.points.back(),
                             river.points.back().halfWidth);
                break;
            }
            const u32 r = flow.receiver[i];
            if (r == i || height[r] <= params.seaLevel) {
                if (r != i) {
                    river.points.push_back(pointAt(r)); // reach the shore
                }
                break;
            }
            i = r;
        }
        if (river.points.size() >= minRawPoints) {
            raw.push_back(std::move(river));
        }
    }
    // Phase 2 — proximity merge on the RAW traces.
    mergeByProximity(raw, 1.25f, spots);
    // Phase 3 — smooth every survivor.
    vector<River> smoothed;
    for (River& river : raw) {
        if (river.points.size() < minRawPoints) {
            continue;
        }
        smoothRiver(river, spec, out.filled, params);
        smoothed.push_back(std::move(river));
    }
    // Phase 4 — GLOBAL merge on the final smoothed set: smoothing MOVES
    // the courses, creating tangencies/crossings the raw pass never saw
    // (complex junctions used to slip through here, ribbons stabbing
    // each other with no pond and no tail dissolve).
    mergeByProximity(smoothed, 1.1f, spots);
    // Phase 5 — hairpin ponds on what remains.
    for (River& river : smoothed) {
        if (river.points.size() < params.minRiverPoints) {
            continue;
        }
        for (size_t p = 2; p + 2 < river.points.size(); p += 2) {
            const auto dir = [&](size_t a, size_t b) {
                const f32 dx = river.points[b].x - river.points[a].x;
                const f32 dz = river.points[b].z - river.points[a].z;
                const f32 len = dmath::hypot(dx, dz);
                return len > 1.0e-3f ? Vec2 { dx / len, dz / len }
                                     : Vec2 { 1.0f, 0.0f };
            };
            const Vec2 in = dir(p - 2, p);
            const Vec2 outDir = dir(p, p + 2);
            const f32 turn = dmath::acos(
                glm::clamp(in.x * outDir.x + in.y * outDir.y, -1.0f,
                           1.0f));
            if (turn > params.hairpinTurn) {
                const RiverPoint& at = river.points[p];
                // Pool-sized, never puddle-sized: a junction pond under
                // ~15 m radius reads as a puddle in the landscape (the
                // few-meter basins the landscape review flagged) — the
                // fix spot must look like a natural river pool.
                spots.push_back({ at.x, at.z, at.surface,
                                  glm::clamp(at.halfWidth * 3.0f,
                                             15.0f, 40.0f) });
            }
        }
        out.rivers.push_back(std::move(river));
    }
    // Through-lake tracing puts junctions and hairpins INSIDE lake
    // sheets: those spots never become ponds (a dug pond under a
    // nappe is redundant water with its own level).
    std::erase_if(spots, [&](const PondSpot& spot) {
        const i32 col = static_cast<i32>(
            std::lround((spot.x - spec.originX) / spec.texelSize));
        const i32 row = static_cast<i32>(
            std::lround((spot.z - spec.originZ) / spec.texelSize));
        return col >= 0 && row >= 0 && col < n && row < n &&
               acceptedLake[static_cast<size_t>(row) * spec.n +
                            static_cast<size_t>(col)] != 0;
    });
    // Ponds: dedup close spots, dig-flagged lakes; tributary TAILS inside
    // a pond are trimmed (their ribbon dies under the flat surface).
    vector<Lake> ponds;
    for (const PondSpot& spot : spots) {
        bool merged = false;
        for (const Lake& existing : ponds) {
            const f32 cx = (existing.minX + existing.maxX) * 0.5f;
            const f32 cz = (existing.minZ + existing.maxZ) * 0.5f;
            const f32 r = (existing.maxX - existing.minX) * 0.5f;
            if (dmath::hypot(spot.x - cx, spot.z - cz) < (r + spot.radius)) {
                merged = true;
                break;
            }
        }
        if (!merged) {
            Lake pond = makePond(spot.x, spot.z, spot.surface,
                                 spot.radius, spec.texelSize);
            // A pond only exists where the ground can HOLD its sheet:
            // the disc is clipped to cells at or under the level (a
            // junction pond born in a pierce trench overflowed its
            // 30 m gorge onto the plateau — a 200 m sheet buried 40 m
            // under the published ground, measured).
            u32 wet = 0;
            for (u32 mz = 0; mz < pond.maskHeight; ++mz) {
                for (u32 mx = 0; mx < pond.maskWidth; ++mx) {
                    u8& m = pond.mask[static_cast<size_t>(mz) *
                                          pond.maskWidth +
                                      mx];
                    if (!m) {
                        continue;
                    }
                    const f32 px = pond.minX +
                                   (static_cast<f32>(mx) + 0.5f) *
                                       pond.maskTexel;
                    const f32 pz = pond.minZ +
                                   (static_cast<f32>(mz) + 0.5f) *
                                       pond.maskTexel;
                    const i32 col = static_cast<i32>(std::lround(
                        (px - spec.originX) / spec.texelSize));
                    const i32 row = static_cast<i32>(std::lround(
                        (pz - spec.originZ) / spec.texelSize));
                    if (col < 0 || row < 0 || col >= n || row >= n ||
                        height[static_cast<size_t>(row) * spec.n +
                               col] > pond.level + 0.5f) {
                        m = 0;
                        continue;
                    }
                    ++wet;
                }
            }
            pond.cells = wet;
            // Relief gate: a pond whose held cells span metres of
            // ground is a sheet draped across a SLOPE — on steep
            // junctions the dish carved the downhill half only, a
            // semicircular bench (the dev's "gradins"). A confluence
            // pool lives on quasi-flat water.
            f32 gMin = 1.0e18f;
            f32 gMax = -1.0e18f;
            for (u32 mz = 0; mz < pond.maskHeight; ++mz) {
                for (u32 mx = 0; mx < pond.maskWidth; ++mx) {
                    if (!pond.mask[static_cast<size_t>(mz) *
                                       pond.maskWidth +
                                   mx]) {
                        continue;
                    }
                    const f32 px = pond.minX +
                                   (static_cast<f32>(mx) + 0.5f) *
                                       pond.maskTexel;
                    const f32 pz = pond.minZ +
                                   (static_cast<f32>(mz) + 0.5f) *
                                       pond.maskTexel;
                    const i32 col = static_cast<i32>(std::lround(
                        (px - spec.originX) / spec.texelSize));
                    const i32 row = static_cast<i32>(std::lround(
                        (pz - spec.originZ) / spec.texelSize));
                    if (col < 0 || row < 0 || col >= n || row >= n) {
                        continue;
                    }
                    const f32 g =
                        height[static_cast<size_t>(row) * spec.n +
                               col];
                    gMin = glm::min(gMin, g);
                    gMax = glm::max(gMax, g);
                }
            }
            if (static_cast<f32>(wet) * pond.maskTexel *
                        pond.maskTexel >=
                    1024.0f &&
                gMax - gMin <= 5.0f) {
                ponds.push_back(std::move(pond));
            }
        }
    }
    for (River& river : out.rivers) {
        while (river.points.size() > 2) {
            const RiverPoint& tail = river.points.back();
            bool inPond = false;
            for (const Lake& pond : ponds) {
                const f32 cx = (pond.minX + pond.maxX) * 0.5f;
                const f32 cz = (pond.minZ + pond.maxZ) * 0.5f;
                const f32 r = (pond.maxX - pond.minX) * 0.5f;
                if (dmath::hypot(tail.x - cx, tail.z - cz) < r * 0.7f) {
                    inPond = true;
                    break;
                }
            }
            if (!inPond) {
                break;
            }
            river.points.pop_back();
        }
    }
    // Smoothing MOVED the points without resampling their water: a
    // course hugging a gorge rim gets its bend cut THROUGH the gorge
    // while keeping the rim's surface — a flat sheet over 100 m of
    // air (measured). The surface is re-bounded by the FILL at the
    // point's final position: only overhangs are cut, pools and flat
    // reaches keep their level.
    u32 reBound = 0;
    for (River& river : out.rivers) {
        for (RiverPoint& pt : river.points) {
            const f32 cap =
                bilinearWorld(spec, out.filled, pt.x, pt.z) + 0.3f;
            if (pt.surface > cap + 5.0f) {
                ++reBound;
            }
            pt.surface = glm::min(pt.surface, cap);
        }
    }
    LOG_INFO("hydrology: {} smoothed course points re-bounded > 5 m",
             reBound);
    // Where the published points stand against the routing grid they
    // came from: course length whose surface lies > 2 m under the
    // ground at the point, under the lowest cell within 1 and 2 cells
    // (lateral tolerance 8 / 16 m), and under the FILL at the point
    // (the profile slid along the course or the ratchet dug).
    {
        f64 total = 0.0, underCell = 0.0, under1 = 0.0, under2 = 0.0,
            underFill = 0.0;
        const auto lowestAround = [&](f32 x, f32 z, i32 r) {
            const i32 cx = static_cast<i32>(std::lround(
                (x - spec.originX) / spec.texelSize));
            const i32 cz = static_cast<i32>(std::lround(
                (z - spec.originZ) / spec.texelSize));
            f32 lo = 1.0e30f;
            for (i32 dz = -r; dz <= r; ++dz) {
                for (i32 dx = -r; dx <= r; ++dx) {
                    const i32 px = cx + dx;
                    const i32 pz = cz + dz;
                    if (px < 0 || pz < 0 || px >= n || pz >= n) {
                        continue;
                    }
                    lo = glm::min(lo, height[static_cast<size_t>(pz) * spec.n +
                                             static_cast<size_t>(px)]);
                }
            }
            return lo;
        };
        for (const River& river : out.rivers) {
            for (size_t i = 1; i < river.points.size(); ++i) {
                const RiverPoint& a = river.points[i - 1];
                const RiverPoint& b = river.points[i];
                const f32 len = dmath::hypot(b.x - a.x, b.z - a.z);
                total += len;
                if (acceptedLake[static_cast<size_t>(glm::clamp(
                        static_cast<i32>(std::lround((b.z - spec.originZ) / spec.texelSize)), 0, n - 1)) * spec.n +
                                 static_cast<size_t>(glm::clamp(
                        static_cast<i32>(std::lround((b.x - spec.originX) / spec.texelSize)), 0, n - 1))]) {
                    continue;
                }
                const f32 g = bilinearWorld(spec, height, b.x, b.z) - b.surface;
                const f32 f = bilinearWorld(spec, out.filled, b.x, b.z) - b.surface;
                underCell += g > 2.0f ? len : 0.0f;
                under1 += lowestAround(b.x, b.z, 1) - b.surface > 2.0f ? len : 0.0f;
                under2 += lowestAround(b.x, b.z, 2) - b.surface > 2.0f ? len : 0.0f;
                underFill += f > 2.0f ? len : 0.0f;
            }
        }
        LOG_INFO("hydrology: published courses {:.1f} km — surface > 2 m "
                 "under the ground at the point {:.1f} km, under the lowest "
                 "cell within 1 cell {:.1f} km, within 2 cells {:.1f} km, "
                 "under the fill at the point {:.1f} km",
                 total / 1000.0, underCell / 1000.0, under1 / 1000.0,
                 under2 / 1000.0, underFill / 1000.0);
    }
    out.lakes.insert(out.lakes.end(),
                     std::make_move_iterator(ponds.begin()),
                     std::make_move_iterator(ponds.end()));
    return out;
}

void classifyRivers(vector<River>& rivers, const HydrologyParams& params,
                    u32 seed, const vector<MasterRiver>& master) {
    const RiverWidthLaw law = params.widthLaw();
    constexpr f32 kMatchDist = 260.0f;
    // The carrier of each master node: of the courses with a point
    // within kMatchDist of it, the one with the largest routed mouth
    // area — a node is read by ONE course (docs/PAYSAGE.md §7.7). Every
    // course reading every node within reach made a tributary running
    // beside the master trace for its last 300 m inherit the fleuve's
    // discharge, tier and width: a second, parallel fleuve (27 of 29
    // parallel tier-2 pairs carried the same area twice on one map,
    // measured).
    size_t nodeCount = 0;
    for (const MasterRiver& mr : master) {
        nodeCount += mr.nodes.size();
    }
    vector<i32> claim(nodeCount, -1);
    vector<f32> claimArea(nodeCount, -1.0f);
    for (size_t r = 0; r < rivers.size(); ++r) {
        const River& river = rivers[r];
        if (river.points.size() < 2) {
            continue;
        }
        size_t n = 0;
        for (const MasterRiver& mr : master) {
            for (const MasterNode& node : mr.nodes) {
                if (river.mouthArea > claimArea[n]) {
                    for (const RiverPoint& pt : river.points) {
                        const f32 dx = node.x - pt.x;
                        const f32 dz = node.z - pt.z;
                        if (dx * dx + dz * dz < kMatchDist * kMatchDist) {
                            claimArea[n] = river.mouthArea;
                            claim[n] = static_cast<i32>(r);
                            break;
                        }
                    }
                }
                ++n;
            }
        }
    }
    for (size_t r = 0; r < rivers.size(); ++r) {
        River& river = rivers[r];
        if (river.points.size() < 2) {
            continue;
        }
        const u32 baseTier =
            river.mouthArea >= params.riviereArea ? 1u : 0u;
        // Tier and width floor PER POINT from the nearest master
        // node's effective discharge (the tile window truncates areas —
        // a big course cannot be known locally, only recognized): one
        // course is a wadeable rivière in its mountains and the
        // obstacle fleuve in its plain. WORLD-stable (the master's
        // qAreas grow downstream wherever the window truncates the
        // local ones, so neighbours agree) and MONOTONE via the
        // running max: an obstacle never pinches back into a
        // crossable brook. The fleuve GRAND read is the law's own
        // discharge ramp now — no whole-course scale, no hard floor.
        f32 runningHalf = 0.0f;
        u32 runningTier = 0;
        u32 maxTier = baseTier;
        bool headTyped = river.sourceLake >= 0;
        if (headTyped) {
            // A named outlet IS its typology, whatever the climate.
            river.headType =
                static_cast<u32>(RiverHeadType::LakeOutlet);
        }
        for (size_t p = 0; p < river.points.size(); ++p) {
            RiverPoint& pt = river.points[p];
            f32 best = kMatchDist * kMatchDist;
            f32 q = 0.0f;
            u32 nearType = 0;
            size_t n = 0;
            for (const MasterRiver& mr : master) {
                for (const MasterNode& node : mr.nodes) {
                    const size_t id = n++;
                    if (claim[id] != static_cast<i32>(r)) {
                        continue; // another course carries this node
                    }
                    const f32 dx = node.x - pt.x;
                    const f32 dz = node.z - pt.z;
                    const f32 d = dx * dx + dz * dz;
                    if (d < best) {
                        best = d;
                        q = node.qArea;
                        nearType = node.headType;
                    }
                }
            }
            if (q > 0.0f) {
                pt.area = q; // the master's truth beats the window's
                if (!headTyped) {
                    // The course's source reads the matched master
                    // course's typology (E6) — upstream-most match.
                    river.headType = nearType;
                    headTyped = true;
                }
                const u32 t = q >= params.fleuveArea      ? 2u
                              : q >= params.riviereArea   ? 1u
                                                          : 0u;
                runningTier = glm::max(runningTier, t);
                f32 floorHalf = riverLawHalfWidth(law, q);
                if (runningTier >= 2u) {
                    // The obstacle guarantee: a fleuve point never
                    // reads narrower than the crossable maximum.
                    floorHalf = glm::max(floorHalf,
                                         params.tier2MinHalfWidth);
                }
                runningHalf = glm::max(runningHalf, floorHalf);
            }
            pt.tier = glm::max(baseTier, runningTier);
            pt.halfWidth = glm::max(pt.halfWidth, runningHalf);
            maxTier = glm::max(maxTier, pt.tier);
        }
        river.tier = static_cast<u8>(maxTier);
        // Fords on the tier-1 REACHES only: candidates on a jittered
        // WORLD grid (tile-independent by construction — the guarantee
        // is the grid's, like the landmark layers), adopted where the
        // course passes within reach. Ruisseau reaches need none
        // (wadeable), fleuve reaches get none (the obstacle:
        // crossings are bridge sites).
        river.fords.clear();
        if (maxTier < 1) {
            continue;
        }
        f32 minX = 1.0e30f;
        f32 minZ = 1.0e30f;
        f32 maxX = -1.0e30f;
        f32 maxZ = -1.0e30f;
        for (const RiverPoint& pt : river.points) {
            minX = glm::min(minX, pt.x);
            maxX = glm::max(maxX, pt.x);
            minZ = glm::min(minZ, pt.z);
            maxZ = glm::max(maxZ, pt.z);
        }
        const f32 cell = params.fordSpacing;
        const i32 gx0 = static_cast<i32>(
            std::floor((minX - params.fordReach) / cell));
        const i32 gx1 = static_cast<i32>(
            std::floor((maxX + params.fordReach) / cell));
        const i32 gz0 = static_cast<i32>(
            std::floor((minZ - params.fordReach) / cell));
        const i32 gz1 = static_cast<i32>(
            std::floor((maxZ + params.fordReach) / cell));
        for (i32 gz = gz0; gz <= gz1; ++gz) {
            for (i32 gx = gx0; gx <= gx1; ++gx) {
                const u32 h = core::hashU32(
                    (seed ^ 0x5f3d92c1u) ^
                    static_cast<u32>(gx) * 0x9e3779b9u ^
                    static_cast<u32>(gz) * 0x85ebca6bu);
                const f32 jx = (static_cast<f32>(h & 0xffffu) *
                                    (1.0f / 65535.0f) -
                                0.5f) *
                               0.7f;
                const f32 jz = (static_cast<f32>((h >> 16) & 0xffffu) *
                                    (1.0f / 65535.0f) -
                                0.5f) *
                               0.7f;
                const f32 cx =
                    (static_cast<f32>(gx) + 0.5f + jx) * cell;
                const f32 cz =
                    (static_cast<f32>(gz) + 0.5f + jz) * cell;
                f32 best = params.fordReach * params.fordReach;
                Vec2 spot { 0.0f, 0.0f };
                bool found = false;
                for (const RiverPoint& pt : river.points) {
                    if (pt.tier != 1u) {
                        continue; // only the rivière reach fords
                    }
                    const f32 dx = pt.x - cx;
                    const f32 dz = pt.z - cz;
                    const f32 d = dx * dx + dz * dz;
                    if (d < best) {
                        best = d;
                        spot = { pt.x, pt.z };
                        found = true;
                    }
                }
                if (found) {
                    river.fords.push_back(spot);
                }
            }
        }
    }
}

u64 hashKey(const HydrologyParams& p) {
    core::Fnv64 h;
    reflect::hashReflected(HydrologyParams::staticTypeInfo(), &p, h);
    return h.value;
}

} // namespace render::terraingen
