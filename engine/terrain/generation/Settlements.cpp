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

namespace {

// The village's form, hand-tuned: the footprint is an ellipse wider
// across its axis; past it the cut fades into the natural ground over
// the skirt; a bank between two terraces is a slope as thick as it is
// high and a half.
constexpr f32 kAspect = 1.2f;
constexpr f32 kSkirt = 1.3f;
constexpr f32 kBankMin = 3.0f;
constexpr f32 kBankMax = 6.0f;
constexpr f32 kWarp = 14.0f;
constexpr f32 kWarpWavelength = 110.0f;
constexpr f32 kRadiusMin = 50.0f;
constexpr f32 kRadiusMax = 68.0f;
constexpr f32 kHamletRadiusMin = 26.0f;
constexpr f32 kHamletRadiusMax = 34.0f;
// A stair follows its slope: one terrace per few meters the ground
// rises across the footprint (the rise drawn per village), none
// shallower than a street and its houses.
constexpr f32 kRiseLow = 2.6f;
constexpr f32 kRiseHigh = 3.4f;
constexpr f32 kStepMin = 0.8f;
constexpr f32 kStepMax = 4.5f;
constexpr f32 kTerraceDepthMin = 17.0f;
// The main street: its half-width, and the grade it slants across the
// slope to keep.
constexpr f32 kSpineHalf = 2.8f;
constexpr f32 kSpineGrade = 0.14f;
constexpr f32 kSpineSlantMin = 0.25f;
constexpr f32 kSpineSlantMax = 0.8f;
constexpr f32 kSurveyTexel = 16.0f;
constexpr u32 kSaltVillage = 0x51be0001u;
constexpr u32 kSaltHamlet = 0x51be0002u;


f32 roll01(u32 h, u32 k) {
    return static_cast<f32>(core::hashU32(h + k * 0x9e3779b9u)) *
           (1.0f / 4294967295.0f);
}

struct Local {
    f32 u, v; // meters along / across the axis
    f32 n;    // elliptic distance, 1 on the footprint's edge
};

Local localOf(const Village& v, f32 x, f32 z) {
    const f32 ct = dmath::cos(v.theta);
    const f32 st = dmath::sin(v.theta);
    // The outline and the banks wander: the point is read through a
    // slow warp, so no village is a ruled ellipse.
    const f32 wx = x + (noise::fbm(v.hash ^ 0x0a11ce01u, x, z,
                                   1.0f / kWarpWavelength, 2, 2.0f, 0.5f) -
                        0.5f) *
                           2.0f * kWarp;
    const f32 wz = z + (noise::fbm(v.hash ^ 0x0a11ce02u, x, z,
                                   1.0f / kWarpWavelength, 2, 2.0f, 0.5f) -
                        0.5f) *
                           2.0f * kWarp;
    Local l;
    l.u = ct * (wx - v.x) + st * (wz - v.z);
    l.v = -st * (wx - v.x) + ct * (wz - v.z);
    l.n = dmath::hypot(l.u / v.radius, l.v / (kAspect * v.radius));
    return l;
}

// Where a point of the village's frame lies among its terraces, as a
// continuous coordinate: k + 0.5 on the middle of terrace k.
f32 terraceCoord(const Village& v, f32 u, f32 across) {
    const f32 levels = static_cast<f32>(v.levels);
    return v.mound ? (1.0f - dmath::hypot(u / v.radius,
                                        across / (kAspect * v.radius))) *
                         levels
                   : (u + v.radius) / (2.0f * v.radius) * levels;
}

// The main street's level where it stands at `coord`: each terrace's own
// level where its lane leaves, an even climb from one to the next.
f32 spineLevel(const Village& v, f32 coord) {
    const f32 x = glm::clamp(coord - villageLaneAt(v), 0.0f,
                             static_cast<f32>(v.levels - 1));
    const u32 k = glm::min(static_cast<u32>(x), v.levels - 1);
    const f32 f = glm::clamp((x - static_cast<f32>(k) - 0.1f) / 0.8f, 0.0f, 1.0f);
    return glm::mix(v.level[k], v.level[glm::min(k + 1, v.levels - 1)], f);
}

// Summed-area table over an n x n grid.
struct Sat {
    u32 n;
    vector<f64> s;
    Sat(u32 size, const vector<f32>& v)
        : n { size }, s(static_cast<size_t>(size + 1) * (size + 1), 0.0) {
        for (u32 r = 0; r < n; ++r) {
            f64 row = 0.0;
            for (u32 c = 0; c < n; ++c) {
                row += v[static_cast<size_t>(r) * n + c];
                s[static_cast<size_t>(r + 1) * (n + 1) + c + 1] =
                    s[static_cast<size_t>(r) * (n + 1) + c + 1] + row;
            }
        }
    }
    // Sum over rows [r0, r1), columns [c0, c1).
    f64 sum(u32 r0, u32 c0, u32 r1, u32 c1) const {
        const auto at = [&](u32 r, u32 c) {
            return s[static_cast<size_t>(r) * (n + 1) + c];
        };
        return at(r1, c1) - at(r0, c1) - at(r1, c0) + at(r0, c0);
    }
};

} // namespace
vector<f32> pathing::distanceTo(const vector<u8>& mask, u32 n, f32 step) {
    constexpr u32 kFar = 1u << 28;
    vector<u32> d(mask.size(), kFar);
    for (size_t i = 0; i < mask.size(); ++i) {
        if (mask[i]) {
            d[i] = 0;
        }
    }
    const auto relax = [&](u32 r, u32 c, i32 dr, i32 dc, u32 w) {
        const i32 rr = static_cast<i32>(r) + dr, cc = static_cast<i32>(c) + dc;
        if (rr < 0 || cc < 0 || rr >= static_cast<i32>(n) ||
            cc >= static_cast<i32>(n)) {
            return;
        }
        u32& here = d[static_cast<size_t>(r) * n + c];
        here = glm::min(here, d[static_cast<size_t>(rr) * n + cc] + w);
    };
    for (u32 r = 0; r < n; ++r) {
        for (u32 c = 0; c < n; ++c) {
            relax(r, c, 0, -1, 3);
            relax(r, c, -1, 0, 3);
            relax(r, c, -1, -1, 4);
            relax(r, c, -1, 1, 4);
        }
    }
    for (u32 r = n; r-- > 0;) {
        for (u32 c = n; c-- > 0;) {
            relax(r, c, 0, 1, 3);
            relax(r, c, 1, 0, 3);
            relax(r, c, 1, 1, 4);
            relax(r, c, 1, -1, 4);
        }
    }
    vector<f32> out(d.size());
    for (size_t i = 0; i < d.size(); ++i) {
        out[i] = d[i] >= kFar ? 1.0e9f : static_cast<f32>(d[i]) / 3.0f * step;
    }
    return out;
}

namespace {

// Fits a village at (x, z) to the window's ground: the axis up the
// fitted plane and a stair whose terraces sit at the mean ground they
// cover (cut = fill), as many as the slope asks for; on level ground a
// single terrace or a low mound. False when the cut would move a point
// of the footprint by more than `cutMax`.
bool fitVillage(const GridSpec& window, const vector<f32>& ground, f32 cutMax,
                Village& v) {
    for (f32& level : v.level) {
        level = 0.0f;
    }
    // The plane through the footprint: least squares on (dx, dz).
    f64 sxx = 0.0, szz = 0.0, sxz = 0.0, sxh = 0.0, szh = 0.0, sh = 0.0;
    f64 sx = 0.0, sz = 0.0;
    u32 count = 0;
    const f32 reach = kAspect * v.radius;
    const f32 step = glm::max(window.texelSize, 8.0f);
    const auto forEach = [&](const auto& fn) {
        for (f32 dz = -reach; dz <= reach; dz += step) {
            for (f32 dx = -reach; dx <= reach; dx += step) {
                if (dx * dx + dz * dz <= reach * reach) {
                    fn(dx, dz, bilinearWorld(window, ground, v.x + dx, v.z + dz));
                }
            }
        }
    };
    forEach([&](f32 dx, f32 dz, f32 h) {
        sxx += dx * dx;
        szz += dz * dz;
        sxz += dx * dz;
        sxh += dx * h;
        szh += dz * h;
        sh += h;
        sx += dx;
        sz += dz;
        ++count;
    });
    if (count < 16) {
        return false;
    }
    // About the samples' own centre: they are not laid out evenly about
    // the village's, and the ground's height times that offset would
    // read as a slope.
    const f64 mean = sh / count;
    sxx -= sx * sx / count;
    szz -= sz * sz / count;
    sxz -= sx * sz / count;
    sxh -= sx * mean;
    szh -= sz * mean;
    const f64 det = sxx * szz - sxz * sxz;
    const f64 gx = det > 1.0 ? (sxh * szz - szh * sxz) / det : 0.0;
    const f64 gz = det > 1.0 ? (szh * sxx - sxh * sxz) / det : 0.0;
    const f32 slope = static_cast<f32>(std::sqrt(gx * gx + gz * gz));
    const u32 wanted = static_cast<u32>(glm::clamp(
        static_cast<i32>(std::lround(
            slope * 2.0f * v.radius /
            glm::mix(kRiseLow, kRiseHigh, roll01(v.hash, 3)))),
        1,
        v.hamlet ? 2
                 : glm::min(static_cast<i32>(Village::kMaxLevels),
                            static_cast<i32>(2.0f * v.radius /
                                             kTerraceDepthMin))));
    v.mound = !v.hamlet && wanted == 1 && roll01(v.hash, 4) < 0.5f;
    if (v.mound) {
        v.theta = roll01(v.hash, 1) * core::kTau;
        // Two levels: a ring deep enough for a lane and its houses, the
        // top for the place.
        v.levels = 2;
        const f32 rise = glm::mix(1.8f, 2.8f, roll01(v.hash, 2));
        for (u32 k = 0; k < v.levels; ++k) {
            v.level[k] = static_cast<f32>(mean) + rise * static_cast<f32>(k);
        }
    } else {
        v.theta = dmath::atan2(static_cast<f32>(gz), static_cast<f32>(gx));
        v.levels = wanted;
        // Each terrace at the mean ground it covers, the rises held
        // between a step and a wall, the whole stair then re-centred on
        // the footprint's mean ground.
        f64 sum[Village::kMaxLevels] = {};
        u32 cells[Village::kMaxLevels] = {};
        forEach([&](f32 dx, f32 dz, f32 h) {
            const i32 t = villageTerraceAt(v, v.x + dx, v.z + dz);
            if (t >= 0) {
                sum[t] += h;
                ++cells[t];
            }
        });
        f32 natural[Village::kMaxLevels] = {};
        for (u32 k = 0; k < v.levels; ++k) {
            if (cells[k] == 0) {
                return false;
            }
            natural[k] = static_cast<f32>(sum[k] / cells[k]);
        }
        v.level[0] = 0.0f;
        f32 stairMean = 0.0f, naturalMean = natural[0];
        for (u32 k = 1; k < v.levels; ++k) {
            v.level[k] = v.level[k - 1] +
                         glm::clamp(natural[k] - natural[k - 1], kStepMin, kStepMax);
            stairMean += v.level[k];
            naturalMean += natural[k];
        }
        const f32 shift = (naturalMean - stairMean) / static_cast<f32>(v.levels);
        for (u32 k = 0; k < v.levels; ++k) {
            v.level[k] += shift;
        }
    }
    f32 worst = 0.0f;
    forEach([&](f32 dx, f32 dz, f32 h) {
        f32 weight = 0.0f;
        const f32 target = villageGroundAt(v, v.x + dx, v.z + dz, weight);
        worst = glm::max(worst, weight * std::abs(target - h));
    });
    return worst <= cutMax;
}

} // namespace

Vec2 villageLocalAt(const Village& village, f32 x, f32 z) {
    const Local l = localOf(village, x, z);
    return { l.u, l.v };
}

i32 villageTerraceAt(const Village& village, f32 x, f32 z) {
    const Local l = localOf(village, x, z);
    if (l.n >= 1.0f) {
        return -1;
    }
    const f32 levels = static_cast<f32>(village.levels);
    const f32 t = village.mound
                      ? 1.0f - l.n
                      : (l.u + village.radius) / (2.0f * village.radius);
    return glm::clamp(static_cast<i32>(t * levels), 0,
                      static_cast<i32>(village.levels) - 1);
}

f32 villageLaneAt(const Village& village) {
    const f32 depth = (village.mound ? 1.0f : 2.0f) * village.radius /
                      static_cast<f32>(village.levels);
    return depth >= 30.0f ? 0.5f : glm::clamp(6.5f / depth, 0.2f, 0.5f);
}

VillageSpine villageSpine(const Village& village) {
    VillageSpine spine;
    const f32 levels = static_cast<f32>(village.levels);
    if (village.mound) {
        // Across the mound, rim to rim through its top.
        const f32 bearing = roll01(village.hash, 20) * core::kTau;
        spine.dir = { dmath::cos(bearing), dmath::sin(bearing) };
        spine.half = (1.0f - villageLaneAt(village) / levels) /
                     dmath::hypot(spine.dir.x / village.radius,
                                spine.dir.y / (kAspect * village.radius));
    } else {
        // Up the stair, from the middle of its lowest terrace to the
        // middle of its highest, slanting as much as its grade asks.
        const f32 run = 2.0f * village.radius * (1.0f - 1.0f / levels);
        const f32 rise = village.level[village.levels - 1] - village.level[0];
        const f32 stretch =
            run > 0.0f ? glm::max(rise / (kSpineGrade * run), 1.0f) : 1.0f;
        const f32 slant =
            glm::clamp(std::sqrt(stretch * stretch - 1.0f), kSpineSlantMin,
                       kSpineSlantMax) *
            (roll01(village.hash, 20) < 0.5f ? -1.0f : 1.0f);
        spine.dir = glm::normalize(Vec2 { 1.0f, slant });
        spine.half = 0.5f * (run + 2.0f * village.radius / levels) *
                     std::sqrt(1.0f + slant * slant);
    }
    return spine;
}

f32 villageGroundAt(const Village& village, f32 x, f32 z, f32& weight) {
    const Local l = localOf(village, x, z);
    weight = 1.0f - ss(1.0f, kSkirt, l.n);
    f32 h = village.level[0];
    for (u32 k = 1; k < village.levels; ++k) {
        const f32 rise = village.level[k] - village.level[k - 1];
        // Rings on a mound (the bank stands at n = 1 - k / levels), bands
        // on a stair (at u = -R + k * 2R / levels).
        const f32 edge =
            village.mound
                ? (1.0f - static_cast<f32>(k) / static_cast<f32>(village.levels) -
                   l.n) *
                      village.radius
                : l.u - (-village.radius +
                         static_cast<f32>(k) * 2.0f * village.radius /
                             static_cast<f32>(village.levels));
        const f32 half =
            0.5f * glm::clamp(kBankRun * std::abs(rise), kBankMin, kBankMax);
        h += rise * ss(-half, half, edge);
    }
    // The main street, benched through the terraces at its own level; its
    // shoulders run back into them, further where the cut is deeper.
    const VillageSpine spine = villageSpine(village);
    const Vec2 local { l.u, l.v };
    const Vec2 on = spine.dir * glm::clamp(glm::dot(local, spine.dir),
                                           -spine.half, spine.half);
    const f32 delta =
        spineLevel(village, terraceCoord(village, on.x, on.y)) - h;
    const f32 outer = kSpineHalf + 1.0f + 1.3f * std::abs(delta);
    h += delta * (1.0f - ss(kSpineHalf, outer, glm::distance(local, on)));
    return h;
}

void stampVillages(const GridSpec& fine, vector<f32>& height,
                   const vector<Village>& villages) {
    for (const Village& v : villages) {
        const f32 reach = kSkirt * kAspect * v.radius;
        const GridSpec::CellRange range =
            fine.cellRange(v.x - reach, v.z - reach, v.x + reach, v.z + reach);
        for (i32 row = glm::max(range.r0, 0);
             row <= glm::min(range.r1, static_cast<i32>(fine.n) - 1); ++row) {
            for (i32 col = glm::max(range.c0, 0);
                 col <= glm::min(range.c1, static_cast<i32>(fine.n) - 1); ++col) {
                f32 weight = 0.0f;
                const f32 target =
                    villageGroundAt(v, fine.x(static_cast<u32>(col)),
                                    fine.z(static_cast<u32>(row)), weight);
                if (weight > 0.0f) {
                    f32& h = height[static_cast<size_t>(row) * fine.n +
                                    static_cast<size_t>(col)];
                    h = glm::mix(h, target, weight);
                }
            }
        }
    }
}


vector<Village> pathing::placeSites(const GridSpec& window, const vector<f32>& ground,
                           const HydrologyResult& hydro, f32 seaLevel,
                           f32 minX, f32 minZ, f32 size,
                           const FinalizeParams& params, u32 seed,
                           bool hamlets, const vector<Village>& settled,
                           u32 standing, const vector<MapPath>& paths,
                           const vector<Vec2>& barred) {
    vector<Village> out;
    if (window.n < 8) {
        return out;
    }
    // The survey grid: the window at 16 m.
    const u32 stride = glm::max(
        1u, static_cast<u32>(std::lround(kSurveyTexel / window.texelSize)));
    const u32 n = (window.n - 1) / stride + 1;
    const f32 step = window.texelSize * static_cast<f32>(stride);
    const size_t cells = static_cast<size_t>(n) * n;
    const auto gx = [&](u32 c) { return window.originX + static_cast<f32>(c) * step; };
    const auto gz = [&](u32 r) { return window.originZ + static_cast<f32>(r) * step; };
    vector<f32> h(cells);
    for (u32 r = 0; r < n; ++r) {
        for (u32 c = 0; c < n; ++c) {
            h[static_cast<size_t>(r) * n + c] =
                ground[static_cast<size_t>(r * stride) * window.n + c * stride];
        }
    }
    // Water: the sea, the lakes, the courses with a ribbon (their
    // banks' shoulder included). `major` = a rivière, a fleuve, a lake.
    vector<u8> wet(cells, 0), major(cells, 0);
    for (u32 r = 0; r < n; ++r) {
        for (u32 c = 0; c < n; ++c) {
            const size_t i = static_cast<size_t>(r) * n + c;
            if (h[i] < seaLevel + 0.5f) {
                wet[i] = 1;
            } else if (lakeCovering(hydro.lakes, gx(c), gz(r))) {
                wet[i] = 1;
                major[i] = 1;
            }
        }
    }
    for (const River& river : hydro.rivers) {
        for (const RiverPoint& p : river.points) {
            if (p.halfWidth < 0.5f) {
                continue;
            }
            const f32 radius = glm::max(3.0f * p.halfWidth, 12.0f) + step;
            const i32 c0 = static_cast<i32>(std::floor((p.x - radius - window.originX) / step));
            const i32 c1 = static_cast<i32>(std::ceil((p.x + radius - window.originX) / step));
            const i32 r0 = static_cast<i32>(std::floor((p.z - radius - window.originZ) / step));
            const i32 r1 = static_cast<i32>(std::ceil((p.z + radius - window.originZ) / step));
            for (i32 r = glm::max(r0, 0); r <= glm::min(r1, static_cast<i32>(n) - 1); ++r) {
                for (i32 c = glm::max(c0, 0); c <= glm::min(c1, static_cast<i32>(n) - 1); ++c) {
                    if (dmath::hypot(gx(static_cast<u32>(c)) - p.x,
                                   gz(static_cast<u32>(r)) - p.z) <= radius) {
                        const size_t i = static_cast<size_t>(r) * n + static_cast<size_t>(c);
                        wet[i] = 1;
                        major[i] = major[i] || p.tier >= 1;
                    }
                }
            }
        }
    }
    vector<f32> slope(cells, 0.0f), wetF(cells, 0.0f);
    for (u32 r = 1; r + 1 < n; ++r) {
        for (u32 c = 1; c + 1 < n; ++c) {
            const size_t i = static_cast<size_t>(r) * n + c;
            const f32 hx = h[i + 1] - h[i - 1];
            const f32 hz = h[i + n] - h[i - n];
            slope[i] = dmath::atan(std::sqrt(hx * hx + hz * hz) / (2.0f * step)) *
                       57.29578f;
            wetF[i] = wet[i] ? 1.0f : 0.0f;
        }
    }
    const Sat slopeSat { n, slope }, wetSat { n, wetF };
    const vector<f32> dWet = distanceTo(wet, n, step);
    const vector<f32> dMajor = distanceTo(major, n, step);

    // The candidates: a dry square of the footprint's size, gentle
    // enough, with water within reach of its edge; scored by flatness
    // and by the water (a brook counts less than a rivière or a lake).
    struct Candidate {
        f32 score;
        u32 row, col;
        f32 radius;
        u32 hash;
    };
    struct Tier {
        bool hamlet;
        u32 salt;
        f32 radiusMin, radiusMax;
        f32 spacing, slopeMax, waterReach, cutMax;
        u32 most;
    };
    const auto place = [&](const Tier& tier) {
        vector<Candidate> candidates;
        const f32 inset = kSkirt * kAspect * tier.radiusMax + 32.0f;
        for (u32 r = 0; r < n; r += 2) {
            for (u32 c = 0; c < n; c += 2) {
                const f32 x = gx(c);
                const f32 z = gz(r);
                if (x < minX + inset || x > minX + size - inset ||
                    z < minZ + inset || z > minZ + size - inset) {
                    continue;
                }
                const u32 hash = core::hashU32(
                    seed ^ tier.salt ^
                    core::hashU32(
                        static_cast<u32>(static_cast<i32>(std::lround(x))) ^
                        (static_cast<u32>(static_cast<i32>(std::lround(z))) *
                         0x85ebca6bu)));
                const f32 radius =
                    glm::mix(tier.radiusMin, tier.radiusMax, roll01(hash, 0));
                const u32 half =
                    static_cast<u32>(std::ceil(kAspect * radius / step)) + 1;
                if (r < half || c < half || r + half + 1 > n ||
                    c + half + 1 > n) {
                    continue;
                }
                const u32 r0 = r - half, c0 = c - half, r1 = r + half + 1,
                          c1 = c + half + 1;
                if (wetSat.sum(r0, c0, r1, c1) > 0.0) {
                    continue;
                }
                const f32 mean = static_cast<f32>(
                    slopeSat.sum(r0, c0, r1, c1) /
                    (static_cast<f64>(r1 - r0) * (c1 - c0)));
                const size_t i = static_cast<size_t>(r) * n + c;
                const f32 toWater = glm::max(dWet[i] - kAspect * radius, 0.0f);
                if (mean > tier.slopeMax || toWater > tier.waterReach) {
                    continue;
                }
                const f32 water = (1.0f - toWater / tier.waterReach) *
                                  (dMajor[i] <= dWet[i] + 64.0f ? 1.0f : 0.7f);
                candidates.push_back(
                    { 0.5f * (1.0f - mean / tier.slopeMax) + 0.5f * water, r, c,
                      radius, hash });
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b) {
                      return a.score > b.score ||
                             (a.score == b.score &&
                              (a.row < b.row ||
                               (a.row == b.row && a.col < b.col)));
                  });
        u32 placed = 0, refused = 0;
        const auto siteOf = [&](const Candidate& cand) {
            Village v;
            v.x = gx(cand.col);
            v.z = gz(cand.row);
            v.radius = cand.radius;
            v.hash = cand.hash;
            v.hamlet = tier.hamlet;
            return v;
        };
        if (!tier.hamlet) {
            // The best sites first, spaced.
            for (const Candidate& cand : candidates) {
                Village v = siteOf(cand);
                bool free = true;
                for (const Village& other : out) {
                    if (dmath::hypot(other.x - v.x, other.z - v.z) < tier.spacing) {
                        free = false;
                        break;
                    }
                }
                if (!free) {
                    continue;
                }
                if (!fitVillage(window, ground, tier.cutMax, v)) {
                    ++refused;
                    continue;
                }
                out.push_back(v);
                ++placed;
            }
        } else {
            // The emptiest site first: how far a candidate stands from
            // everything already there. A path and a map line count
            // double (a hamlet may stand nearer to a path than to a
            // village; past the line the neighbour map draws its own).
            vector<f32> open(candidates.size());
            for (size_t i = 0; i < candidates.size(); ++i) {
                const f32 x = gx(candidates[i].col);
                const f32 z = gz(candidates[i].row);
                f32 d = 2.0f * glm::min(glm::min(x - minX, minX + size - x),
                                        glm::min(z - minZ, minZ + size - z));
                for (const Village& other : settled) {
                    d = glm::min(d, dmath::hypot(other.x - x, other.z - z));
                }
                for (const MapPath& path : paths) {
                    for (size_t k = 0; k < path.points.size(); k += 4) {
                        d = glm::min(d, 2.0f * dmath::hypot(path.points[k].x - x,
                                                          path.points[k].z - z));
                    }
                }
                for (const Vec2& site : barred) {
                    if (dmath::hypot(site.x - x, site.y - z) < 0.5f * tier.spacing) {
                        d = -1.0f;
                    }
                }
                open[i] = d;
            }
            while (placed + standing < tier.most) {
                size_t pick = candidates.size();
                f32 best = 0.0f;
                for (size_t i = 0; i < candidates.size(); ++i) {
                    // The site's own worth tips the choice between two
                    // equally empty ones.
                    const f32 worth =
                        open[i] * (0.75f + 0.25f * candidates[i].score);
                    if (open[i] >= tier.spacing && worth > best) {
                        best = worth;
                        pick = i;
                    }
                }
                if (pick == candidates.size()) {
                    break;
                }
                Village v = siteOf(candidates[pick]);
                open[pick] = -1.0f;
                if (!fitVillage(window, ground, tier.cutMax, v)) {
                    ++refused;
                    continue;
                }
                for (size_t i = 0; i < candidates.size(); ++i) {
                    open[i] = glm::min(open[i],
                                       dmath::hypot(gx(candidates[i].col) - v.x,
                                                  gz(candidates[i].row) - v.z));
                }
                out.push_back(v);
                ++placed;
            }
        }
        LOG_INFO("{}: {} placed out of {} candidate positions ({} fits "
                 "refused: a cut over {:.0f} m; {} sites barred)",
                 tier.hamlet ? "hamlets" : "villages", placed,
                 candidates.size(), refused, tier.cutMax, barred.size());
    };
    if (hamlets) {
        place({ true, kSaltHamlet, kHamletRadiusMin, kHamletRadiusMax,
                params.hamletSpacing, params.hamletSlopeMax,
                params.hamletWaterReach, params.hamletCutMax,
                params.hamletMax });
    } else {
        place({ false, kSaltVillage, kRadiusMin, kRadiusMax,
                params.villageSpacing, params.villageSlopeMax,
                params.villageWaterReach, params.villageCutMax, 0xffffffffu });
    }
    return out;
}


vector<Village> placeVillages(const GridSpec& window, const vector<f32>& ground,
                              const HydrologyResult& hydro, f32 seaLevel,
                              f32 minX, f32 minZ, f32 size,
                              const FinalizeParams& params, u32 seed) {
    if (params.villageSpacing <= 0.0f) {
        return {};
    }
    return placeSites(window, ground, hydro, seaLevel, minX, minZ, size, params,
                      seed, false, {}, 0, {}, {});
}

} // namespace render::terraingen
