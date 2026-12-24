#include "engine/render/landscape/TreeWood.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"
#include "engine/render/MeshBuilder.hpp"

namespace render {

using core::hashU32;
using core::HashRng;

// Wood: chain-decimated tapered tubes. `detail` picks the twig-culling
// radius floor (past the near level, sub-centimeter wood reads as noise
// and costs like geometry) and derives the look knobs: tubeSides applies
// at full detail (low twin one less, ultra always 3), curvePreserve
// tightens the decimation so the growth trajectory's bends survive
// (halved on the low twin, off on ultra), curveSubdiv rounds the elbows
// with Catmull-Rom points (same LOD ladder).
void appendWood(MeshData& mesh, const vector<WoodNode>& nodes, u32 detail,
                const WoodStyle& style, u32 seed) {
    const Vec3 barkColor = style.colour;
    const f32 segment = style.segment;
    const i32 baseSides = glm::clamp(style.tubeSides, 3, 12);
    // detail 3 = the hero-near twin (camera chunk only): DOUBLE ring
    // sides + one more curve subdivision — build-time tessellation
    // (MoltenVK has no usable hardware tessellation).
    const u32 tubeSides =
        detail >= 3 ? static_cast<u32>(glm::min(baseSides * 2, 24))
        : detail == 2 ? static_cast<u32>(baseSides)
        : detail == 1 ? static_cast<u32>(glm::max(baseSides - 1, 3))
                      : 3u;
    const f32 preserve =
        glm::clamp(style.curvePreserve, 0.0f, 1.0f) *
        (detail >= 2 ? 1.0f : detail == 1 ? 0.5f : 0.0f);
    const i32 subdiv =
        detail >= 3   ? glm::clamp(style.curveSubdiv, 0, 3) + 1
        : detail == 2 ? glm::clamp(style.curveSubdiv, 0, 3)
        : detail == 1 ? glm::clamp(style.curveSubdiv, 0, 3) / 2
                      : 0;
    // Decimation collapses near-collinear single-child runs; preserve
    // raises the alignment bar and shortens the run cap, keeping the
    // real growth wiggle in the polyline.
    const f32 alignThreshold = glm::mix(0.95f, 0.9995f, preserve);
    const f32 runCap = glm::mix(1.1f, 0.3f, preserve) * style.runScale;
    const f32 minRadius =
        style.thinnest[glm::min(detail, 2u)];
    const f32 pathJitter = glm::clamp(style.pathJitter, 0.0f, 1.0f) *
                           (detail == 0 ? 0.0f : 1.0f);
    const f32 ringIrregularity =
        glm::clamp(style.ringIrregularity, 0.0f, 1.0f);
    const f32 sideMinFraction =
        glm::clamp(style.sideMinFraction, 0.25f, 1.0f);
    const f32 rootRadius = glm::max(nodes[0].radius, 1e-4f);

    // Deterministic per-POINT hash (quantized original position, mm):
    // every LOD keeps a subset of the same nodes, so the kinks agree.
    const auto positionHash = [](const Vec3& p) {
        u32 h = 0x9e3779b9u;
        h = hashU32(h ^ static_cast<u32>(
                        static_cast<i32>(std::lround(p.x * 1000.0f))));
        h = hashU32(h ^ static_cast<u32>(
                        static_cast<i32>(std::lround(p.y * 1000.0f))));
        h = hashU32(h ^ static_cast<u32>(
                        static_cast<i32>(std::lround(p.z * 1000.0f))));
        return h;
    };
    // Ring-count taper by HALVING: each time a chain's base radius drops
    // below half the previous threshold, the ring count halves (an even
    // tubeSides halves cleanly: 12 -> 6 -> 3, 8 -> 4) — face width stays
    // roughly constant since the perimeter halves too. The fraction knob
    // is the floor; at 1 the loop never runs (constant count).
    const auto sidesFor = [&](f32 radius) {
        const i32 floorSides = glm::max(
            3, static_cast<i32>(std::lround(static_cast<f32>(tubeSides) *
                                            sideMinFraction)));
        i32 sides = static_cast<i32>(tubeSides);
        f32 threshold = rootRadius * 0.5f;
        while (sides / 2 >= floorSides && radius < threshold) {
            sides /= 2;
            threshold *= 0.5f;
        }
        return static_cast<u32>(glm::max(sides, 3));
    };

    // Root flare (the SpeedTree "flares" idea): near the ground the
    // trunk widens into buttress lobes — a radial multiplier on the
    // ROOT chain's ring vertices, angular harmonics x squared height
    // falloff. Phases roll from the TREE seed, and the tube basis is
    // parallel-transported (no twist), so the lobes stay vertically
    // continuous and every LOD agrees.
    const f32 flareAmount = glm::clamp(style.flareAmount, 0.0f, 3.0f);
    const f32 flareHeight = glm::max(style.flareHeight, 0.01f);
    const f32 flareLobes =
        static_cast<f32>(glm::clamp(style.flareLobes, 1, 8));
    HashRng flareRng { hashU32(seed ^ 0xf1a2e001u) };
    const f32 flarePhase1 = flareRng.next() * core::kTau;
    const f32 flarePhase2 = flareRng.next() * core::kTau;
    const f32 flareBaseY = nodes[0].position.y;
    const auto flareMult = [&](const Vec3& center, const Vec3& dir) {
        const f32 h =
            glm::clamp((center.y - flareBaseY) / flareHeight, 0.0f, 1.0f);
        if (h >= 1.0f) {
            return 1.0f;
        }
        const f32 decay = (1.0f - h) * (1.0f - h);
        const f32 theta = dmath::atan2(dir.z, dir.x);
        const f32 profile =
            0.5f + 0.35f * dmath::sin(flareLobes * theta + flarePhase1) +
            0.15f * dmath::sin(flareLobes * 2.0f * theta + flarePhase2);
        return 1.0f + flareAmount * decay * profile;
    };

    struct PathPoint {
        Vec3 position;
        f32 radius;
    };
    vector<PathPoint> path;    // one chain, tip -> root order
    vector<PathPoint> refined; // after Catmull-Rom rounding
    vector<TubePoint> tube;    // root -> tip, welded-ring emission
    vector<TubePoint> dense;   // flare ring densification scratch

    // Walk each chain from a branching point (or tip) down to the previous
    // branching point, collecting the decimated polyline, then emit one
    // tapered tube per (refined) segment.
    for (u32 n = 1; n < nodes.size(); ++n) {
        const bool chainEnd =
            nodes[n].childCount != 1; // tip or branching point
        if (!chainEnd) {
            continue;
        }
        path.clear();
        path.push_back({ nodes[n].position, nodes[n].radius });
        // Ascend toward the root until the previous chain end.
        u32 cursor = n;
        while (cursor != 0) {
            // Collapse while the parent is a pass-through node whose
            // direction stays aligned and the run stays short.
            u32 runTop = cursor;
            f32 runLength = segment;
            while (nodes[runTop].parent > 0) {
                const u32 next = static_cast<u32>(nodes[runTop].parent);
                if (nodes[next].childCount != 1 ||
                    glm::dot(nodes[runTop].direction,
                             nodes[next].direction) < alignThreshold ||
                    runLength > runCap) {
                    break;
                }
                runTop = next;
                runLength += segment;
            }
            const u32 top =
                nodes[runTop].parent >= 0
                    ? static_cast<u32>(nodes[runTop].parent)
                    : 0u;
            path.push_back({ nodes[top].position, nodes[top].radius });
            cursor = top;
            if (nodes[cursor].childCount > 1 || cursor == 0) {
                break; // the parent chain is someone else's walk
            }
        }
        const bool flaredChain = cursor == 0 && flareAmount > 0.0f;

        // Trajectory kinks: displace the kept INTERIOR points (chain
        // ends anchor junctions and the foliage SDF, they never move).
        // Deterministic per original position, scaled by the growth
        // step — sharp breaks as-is, waves once subdivision rounds them.
        if (pathJitter > 0.0f && path.size() > 2) {
            for (size_t i = 1; i + 1 < path.size(); ++i) {
                HashRng jitterRng { positionHash(path[i].position) };
                const Vec3 offset { jitterRng.next() * 2.0f - 1.0f,
                                    jitterRng.next() * 2.0f - 1.0f,
                                    jitterRng.next() * 2.0f - 1.0f };
                path[i].position += offset * (pathJitter * 0.25f * segment);
            }
        }

        // Catmull-Rom rounding: interior samples per segment bend the
        // elbows; the original points stay put (junctions weld). Radii
        // lerp inside a segment.
        const vector<PathPoint>* emitted = &path;
        if (subdiv > 0 && path.size() >= 3) {
            refined.clear();
            refined.push_back(path[0]);
            const auto at = [&](i32 i) -> const Vec3& {
                return path[static_cast<size_t>(glm::clamp(
                                i, 0, static_cast<i32>(path.size()) - 1))]
                    .position;
            };
            for (i32 j = 0; j + 1 < static_cast<i32>(path.size()); ++j) {
                const Vec3& p0 = at(j - 1);
                const Vec3& p1 = at(j);
                const Vec3& p2 = at(j + 1);
                const Vec3& p3 = at(j + 2);
                for (i32 k = 1; k <= subdiv; ++k) {
                    const f32 t = static_cast<f32>(k) /
                                  static_cast<f32>(subdiv + 1);
                    const f32 t2 = t * t;
                    const f32 t3 = t2 * t;
                    const Vec3 position =
                        0.5f * ((2.0f * p1) + (-p0 + p2) * t +
                                (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) *
                                    t2 +
                                (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
                    const f32 radius =
                        glm::mix(path[static_cast<size_t>(j)].radius,
                                 path[static_cast<size_t>(j) + 1].radius,
                                 t);
                    refined.push_back({ position, radius });
                }
                refined.push_back(path[static_cast<size_t>(j) + 1]);
            }
            emitted = &refined;
        }
        // Twig cull: drop the tip-side points below the radius floor
        // (radii grow rootward along a chain — pipe model), then emit
        // the WHOLE chain as one welded tube: shared mitered rings close
        // every bend exactly. Ring count and angular jitter are
        // per-chain (welded rings must match vertex for vertex); the
        // jitter seed is the chain tip — stable across LODs.
        size_t start = 0;
        while (start < emitted->size() &&
               (*emitted)[start].radius < minRadius) {
            ++start;
        }
        if (emitted->size() - start < 2) {
            continue;
        }
        tube.clear();
        for (size_t i = emitted->size(); i > start; --i) {
            const PathPoint& point = (*emitted)[i - 1];
            if (!tube.empty() &&
                glm::distance(tube.back().position, point.position) <
                    1e-5f) {
                continue; // degenerate duplicate (jittered coincidence)
            }
            tube.push_back({ point.position, point.radius });
        }
        if (tube.size() >= 2) {
            // Decimation collapses the straight base into meter-long
            // runs — too coarse for the flare's height profile. Insert
            // lerped rings (~0.25 m spacing) below flareHeight; the
            // insertion is a pure function of positions, so LODs agree
            // (skipped on the 3-sided ultra twin, sub-texel there).
            if (flaredChain && detail >= 1) {
                dense.clear();
                for (size_t i = 0; i + 1 < tube.size(); ++i) {
                    const TubePoint& a = tube[i];
                    const TubePoint& b = tube[i + 1];
                    dense.push_back(a);
                    if (a.position.y - flareBaseY < flareHeight) {
                        const i32 cuts = static_cast<i32>(
                            glm::distance(a.position, b.position) / 0.25f);
                        for (i32 c = 1; c <= cuts; ++c) {
                            const f32 t = static_cast<f32>(c) /
                                          static_cast<f32>(cuts + 1);
                            dense.push_back(
                                { glm::mix(a.position, b.position, t),
                                  glm::mix(a.radius, b.radius, t) });
                        }
                    }
                }
                dense.push_back(tube.back());
            }
            const vector<TubePoint>& emitTube =
                flaredChain && detail >= 1 ? dense : tube;
            appendPolylineTube(mesh, emitTube,
                               sidesFor(tube.front().radius), barkColor,
                               ringIrregularity,
                               positionHash(path[0].position),
                               flaredChain ? TubeRadialFn(flareMult)
                                           : TubeRadialFn {});
        }
    }

    // Fork knuckles: sibling chains meet a branching node with rings in
    // different planes (and possibly different counts after halving) —
    // a small faceted knot at the node's radius fills the lens-shaped
    // openings and reads as the natural fork bulge. Skipped on the
    // ultra twin (3-sided distant wood, sub-texel at its range).
    if (detail >= 1) {
        for (u32 n = 1; n < nodes.size(); ++n) {
            if (nodes[n].childCount >= 2 && nodes[n].radius >= minRadius &&
                nodes[n].radius >= style.knotsAbove) {
                appendBlob(mesh, positionHash(nodes[n].position),
                           nodes[n].position, nodes[n].radius * 1.05f,
                           0.04f, barkColor, 0);
            }
        }
    }
}

} // namespace render
