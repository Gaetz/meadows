#include "engine/core/DetMath.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/terrain/generation/Settlements.hpp"
#include "engine/terrain/generation/PathRouting.hpp"

#include <cmath>
#include <utility>

#include <glm/glm.hpp>

#include "engine/core/Math.hpp"
#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/GridOps.hpp"

namespace render::terraingen {

using namespace pathing;

void surveyPathCountry(vector<MapPath>& paths, const GroundRead& groundAt) {
    constexpr f32 kBase = 4.0f; // m each way: the grain of the fine ground
    for (MapPath& path : paths) {
        const size_t count = path.points.size();
        path.country.assign(count, 0.0f);
        core::parallelRows(static_cast<u32>(count), [&](u32 i) {
            // A village's terraces and the water make their own ground.
            if (i < path.footing.size() && !benched(path.footing[i])) {
                return;
            }
            const Vec3& p = path.points[i];
            const f32 gx = (groundAt(p.x + kBase, p.z) - groundAt(p.x - kBase, p.z)) /
                           (2.0f * kBase);
            const f32 gz = (groundAt(p.x, p.z + kBase) - groundAt(p.x, p.z - kBase)) /
                           (2.0f * kBase);
            path.country[i] = 1.0f - 1.0f / std::sqrt(1.0f + gx * gx + gz * gz);
        }, 64);
        for (u32 pass = 0; pass < 2; ++pass) {
            vector<f32> smooth = path.country;
            for (size_t i = 1; i + 1 < count; ++i) {
                smooth[i] = 0.25f * path.country[i - 1] + 0.5f * path.country[i] +
                            0.25f * path.country[i + 1];
            }
            path.country.swap(smooth);
        }
    }
}

vector<PathRun> pathRunsOf(const vector<MapPath>& paths) {
    // A sentier is trodden by few and kept by no one: a thin strip
    // the grass breaks into patches.
    constexpr f32 kSentierPresence = 0.35f;
    // A wet run with no crossing near it (a pool the route skirted
    // through) is judged by its length: a ford is a few steps wide.
    constexpr f32 kCrossingReach = 24.0f;
    constexpr f32 kFordLength = 24.0f;
    vector<PathRun> runs;
    for (const MapPath& path : paths) {
        const size_t count = path.points.size();
        vector<u8> blocked(count, 0);
        for (size_t i = 0; i < count;) {
            const PathFooting flag =
                i < path.footing.size() ? path.footing[i] : PathFooting::Bench;
            if (benched(flag)) {
                ++i;
                continue;
            }
            size_t end = i;
            f32 length = 0.0f;
            while (end + 1 < count && end + 1 < path.footing.size() &&
                   path.footing[end + 1] == flag) {
                length += glm::distance(path.points[end], path.points[end + 1]);
                ++end;
            }
            bool cut = flag == PathFooting::Terrace;
            if (!cut) {
                i32 tier = -1;
                for (const MapPath::Crossing& crossing : path.crossings) {
                    for (size_t k = i; k <= end; ++k) {
                        const Vec2 delta { path.points[k].x - crossing.at.x,
                                           path.points[k].z - crossing.at.z };
                        if (glm::length(delta) < kCrossingReach) {
                            tier = glm::max(tier,
                                            static_cast<i32>(crossing.tier));
                            break;
                        }
                    }
                }
                cut = tier >= 2 || (tier < 0 && length > kFordLength);
            }
            if (cut) {
                for (size_t k = i; k <= end; ++k) {
                    blocked[k] = 1;
                }
            }
            i = end + 1;
        }
        PathRun run;
        const auto flush = [&](bool joins) {
            if (run.points.size() >= 3) {
                run.presence = path.tier == 0 ? kSentierPresence : 1.0f;
                run.fadeEnd = !joins;
                runs.push_back(std::move(run));
            }
            run = PathRun {};
        };
        for (size_t i = 0; i < count; ++i) {
            if (blocked[i]) {
                flush(false);
            } else {
                run.points.push_back({ path.points[i].x, path.points[i].z });
                if (path.country.size() == count) {
                    run.country.push_back(path.country[i]);
                }
            }
        }
        // A sentier ends ON the path it joins, a path that leaves the
        // map on the line its neighbour's goes on from.
        flush(path.tier == 0 || path.to == path.from);
    }
    return runs;
}

void carvePaths(const GridSpec& fine, vector<f32>& height,
                const vector<MapPath>& paths, const FinalizeParams& params,
                vector<f32>* floor) {
    if (floor != nullptr) {
        floor->assign(height.size(), -1.0e30f);
    }
    if (paths.empty() || params.pathHalfWidth <= 0.0f) {
        return;
    }
    const auto halfOf = [&](const MapPath& path) {
        return path.tier == 0 ? params.sentierHalfWidth : params.pathHalfWidth;
    };
    const auto cutOf = [&](const MapPath& path) {
        return path.tier == 0 ? params.sentierCutMax : params.pathCutMax;
    };
    const auto steepOf = [&](const MapPath& path) {
        return path.tier == 0 ? params.sentierSteepMax : params.pathSteepMax;
    };
    const auto groundAt = [&](f32 x, f32 z) {
        const i32 last = static_cast<i32>(fine.n) - 1;
        const i32 col = glm::clamp(
            static_cast<i32>(std::lround((x - fine.originX) / fine.texelSize)), 0,
            last);
        const i32 row = glm::clamp(
            static_cast<i32>(std::lround((z - fine.originZ) / fine.texelSize)), 0,
            last);
        return height[static_cast<size_t>(row) * fine.n + static_cast<size_t>(col)];
    };
    // The bank: the bench's edge runs back into the slope at ~40
    // degrees, so its reach follows the cut.
    constexpr f32 kBankRun = 1.2f;
    constexpr f32 kBankFoot = 2.0f;
    // The trodden strip inside the bench: the hollow dies out here.
    constexpr f32 kHollowHalf = 2.6f;
    // The nearest dry segment of any path per texel, its level there and
    // whether it is a sentier's.
    vector<f32> nearest(height.size(), 1.0e30f), target(height.size(), 0.0f);
    vector<u8> narrow(height.size(), 0);
    // Whether the texel's bench may cut past the cut bound.
    vector<u8> deep(height.size(), 0);
    const f32 maxX = fine.x(fine.n - 1);
    const f32 maxZ = fine.z(fine.n - 1);
    for (const MapPath& path : paths) {
        const bool steep = steepOf(path) > 0.0f;
        for (size_t k = 0; k + 1 < path.points.size(); ++k) {
            // No bench in the water nor on a terrace; a walkable profile
            // runs its bench down to the water's edge.
            const PathFooting fp = path.footing[k], fq = path.footing[k + 1];
            const bool terrace =
                fp == PathFooting::Terrace || fq == PathFooting::Terrace;
            const bool bothOff = !benched(fp) && !benched(fq);
            const bool oneOff = !benched(fp) || !benched(fq);
            if (bothOff || terrace || (oneOff && !steep)) {
                continue;
            }
            const Vec3& p = path.points[k];
            const Vec3& q = path.points[k + 1];
            // The bank's reach follows the cut the stretch needs.
            f32 cut = cutOf(path);
            if (steep) {
                for (const f32 t : { 0.0f, 0.5f, 1.0f }) {
                    cut = glm::max(cut, glm::min(groundAt(glm::mix(p.x, q.x, t),
                                                          glm::mix(p.z, q.z, t)) -
                                                     glm::mix(p.y, q.y, t),
                                                 params.steepCutMax));
                }
            }
            const f32 reach = halfOf(path) + kBankFoot + kBankRun * cut;
            if (glm::max(p.x, q.x) < fine.originX - reach ||
                glm::min(p.x, q.x) > maxX + reach ||
                glm::max(p.z, q.z) < fine.originZ - reach ||
                glm::min(p.z, q.z) > maxZ + reach) {
                continue;
            }
            const GridSpec::CellRange range = fine.cellRange(
                glm::min(p.x, q.x) - reach, glm::min(p.z, q.z) - reach,
                glm::max(p.x, q.x) + reach, glm::max(p.z, q.z) + reach);
            const f32 dx = q.x - p.x;
            const f32 dz = q.z - p.z;
            const f32 len2 = dx * dx + dz * dz;
            for (i32 row = glm::max(range.r0, 0);
                 row <= glm::min(range.r1, static_cast<i32>(fine.n) - 1); ++row) {
                for (i32 col = glm::max(range.c0, 0);
                     col <= glm::min(range.c1, static_cast<i32>(fine.n) - 1); ++col) {
                    const f32 x = fine.x(static_cast<u32>(col));
                    const f32 z = fine.z(static_cast<u32>(row));
                    const f32 t =
                        len2 > 0.0f
                            ? glm::clamp(((x - p.x) * dx + (z - p.z) * dz) / len2,
                                         0.0f, 1.0f)
                            : 0.0f;
                    const f32 d = dmath::hypot(x - (p.x + dx * t), z - (p.z + dz * t));
                    const size_t i = static_cast<size_t>(row) * fine.n +
                                     static_cast<size_t>(col);
                    if (d < reach && d < nearest[i]) {
                        nearest[i] = d;
                        target[i] = glm::mix(p.y, q.y, t);
                        narrow[i] = path.tier == 0;
                        deep[i] = steep;
                    }
                }
            }
        }
    }
    for (size_t i = 0; i < height.size(); ++i) {
        if (nearest[i] > 1.0e29f) {
            continue;
        }
        const f32 half =
            narrow[i] ? params.sentierHalfWidth : params.pathHalfWidth;
        const f32 cutMax = narrow[i] ? params.sentierCutMax : params.pathCutMax;
        const f32 hollowHalf = kHollowHalf * half / params.pathHalfWidth;
        const f32 delta = glm::clamp(target[i] - height[i],
                                     deep[i] ? -params.steepCutMax - kBankFoot
                                             : -cutMax - kBankFoot,
                                     cutMax + kBankFoot);
        const f32 outer = half + kBankFoot + kBankRun * std::abs(delta);
        height[i] += delta * (1.0f - ss(half, outer, nearest[i]));
        // The worn hollow: where many feet pass the ground sinks, never
        // evenly — long swells along the way, shorter dips inside them.
        if (params.pathHollow > 0.0f && nearest[i] < hollowHalf) {
            const u32 col = static_cast<u32>(i % fine.n);
            const u32 row = static_cast<u32>(i / fine.n);
            const f32 x = fine.x(col);
            const f32 z = fine.z(row);
            const f32 wear =
                0.6f * noise::fbm(0x9a7b0110u, x, z, 1.0f / 34.0f, 2, 2.0f,
                                  0.5f) +
                0.4f * noise::fbm(0x9a7b0111u, x, z, 1.0f / 9.0f, 1, 2.0f,
                                  0.5f);
            height[i] -= params.pathHollow * ss(0.25f, 0.85f, wear) *
                         (1.0f - ss(hollowHalf * 0.3f, hollowHalf,
                                    nearest[i]));
        }
        if (floor != nullptr && nearest[i] <= half + kBankFoot) {
            (*floor)[i] = height[i];
        }
    }
}

} // namespace render::terraingen
