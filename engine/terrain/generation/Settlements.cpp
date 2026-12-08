#include "engine/core/DetMath.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/terrain/generation/Settlements.hpp"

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

namespace {

// The village's form, hand-tuned: the footprint is an ellipse wider
// across its axis; past it the cut fades into the natural ground over
// the skirt; a bank between two terraces is a slope as thick as it is
// high and a half.
constexpr f32 kAspect = 1.2f;
constexpr f32 kSkirt = 1.3f;
constexpr f32 kBankMin = 3.0f;
constexpr f32 kBankMax = 6.0f;
constexpr f32 kBankRun = 1.6f; // m of bank per m of rise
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

f32 ss(f32 lo, f32 hi, f32 x) { return noise::smoothstep01(lo, hi, x); }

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

// Meters from every cell to the nearest set cell (3-4 chamfer).
vector<f32> distanceTo(const vector<u8>& mask, u32 n, f32 step) {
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

namespace {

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

} // namespace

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

namespace {

// The walker's costs, hand-tuned, in meters of flat walk. A step at
// the path's grade costs twice its length; past it the price climbs
// steeply (a step half as steep again costs ten times its length), so
// the route takes a slope in switchbacks rather than straight up.
// Ground over 30 degrees is a bench to cut; a course is entered at its
// tier's price (a brook is stepped over, a rivière wants its ford, a
// fleuve one of its own — off them it is a bridge to build, dear enough
// that a path walks kilometers to a ford) and walked in at its tier's
// drag; a lake or the sea is swum.
constexpr f32 kCliffSlope = 0.5774f;
constexpr f32 kCliffMul = 4.0f;
constexpr f32 kEnter[4] = { 0.0f, 20.0f, 400.0f, 10000.0f };
constexpr f32 kFordEnter = 30.0f;
constexpr f32 kFleuveFordEnter = 60.0f;
// A fleuve is forded where it runs quiet, wide open and shallow on its
// own: at most one ford per kFleuveFordSpacing of course, the section
// with the lowest banks among those under kFleuveFordSlope whose ground
// lies no deeper than kFleuveFordBed under the water and whose banks
// stand no higher than kFleuveFordBank over it (the walker prices the
// way down to it). A ford caps the carve, it never fills a bed: a
// fleuve in its gorge or under a lake has none. Only the fords a path
// walks are cut (TileBake).
constexpr f32 kFleuveFordSpacing = 1000.0f;
constexpr f32 kFleuveFordSlope = 0.02f;
constexpr f32 kFleuveFordBed = 0.4f;
constexpr f32 kFleuveFordBank = 30.0f;
constexpr f32 kFleuveFordReach = 32.0f; // the reach its slope is read on
constexpr f32 kWadeMul[4] = { 1.0f, 2.0f, 8.0f, 40.0f };
constexpr f32 kSwimMul = 40.0f;
constexpr f32 kRouteMargin = 1500.0f;
constexpr f32 kRouteTexel = 8.0f;
// Who walks the route: the grade held, the share of it that triples the
// excess price, the meters of walk a radian of turn costs, the meters
// of route its grade is read over (FinalizeParams::routeGradeBaseline).
// A cart wants long legs; a walker turns short and holds the grade
// harder. `steepMax` and `cutMax` are its bench's: the steepest its
// profile climbs and the bound of its cut and of its fill.
struct Walker {
    f32 gradeMax;
    f32 overGrade;
    f32 turnCost;
    f32 baseline;
    f32 steepMax;
    f32 cutMax;
};
constexpr f32 kCartOverGrade = 0.4f, kCartTurnCost = 40.0f;
// The deepest a profile cuts to stay walkable (gradeProfile's steepMax,
// carvePaths): a ledge, a bank, a brook's notch. Deeper, the route is
// wrong there — legs stacked up a wall — and the stretch stays steep.
constexpr f32 kSteepCutMax = 15.0f;
constexpr f32 kFootOverGrade = 0.2f, kFootTurnCost = 40.0f;
// The meters of walk a full turn back costs (hand-tuned).
constexpr f32 kHairpinCost = 2500.0f;
enum WaterClass : u8 { Dry = 0, Brook = 1, Riviere = 2, Fleuve = 3, Still = 4 };

// The sixteen moves of the route: the eight neighbours and the eight
// knight moves — headings 22.5 degrees apart, so a traverse can hold a
// grade on any slope (eight headings left 45 degree steps: no gentle
// line across most hillsides).
constexpr i32 kMoves[16][2] = {
    { 1, 0 },  { -1, 0 }, { 0, 1 },  { 0, -1 }, { 1, 1 },  { 1, -1 },
    { -1, 1 }, { -1, -1 }, { 2, 1 }, { 2, -1 }, { -2, 1 }, { -2, -1 },
    { 1, 2 },  { 1, -2 }, { -1, 2 }, { -1, -2 },
};

// The window at the route texel: its ground (and the same ground
// smoothed over 24 m, what the grade of a step is read on — the path
// is benched, it does not follow every bump), its water by class, its
// fords.
struct RouteField {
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
    vector<u8> water;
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
    bool brookAt(f32 wx, f32 wz, f32& water) const {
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
                water = glm::mix(seg.surfaceA, seg.surfaceB, t);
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
                      f32 minZ, f32 size, const FinalizeParams& params) {
    RouteField f;
    f.rectX = minX;
    f.rectZ = minZ;
    f.rectSize = size;
    const u32 stride = glm::max(
        1u, static_cast<u32>(std::lround(kRouteTexel / window.texelSize)));
    f.n = (window.n - 1) / stride + 1;
    f.step = window.texelSize * static_cast<f32>(stride);
    f.originX = window.originX;
    f.originZ = window.originZ;
    const size_t cells = static_cast<size_t>(f.n) * f.n;
    f.h.resize(cells);
    f.water.assign(cells, Dry);
    f.ford.assign(cells, 0);
    f.fleuveFord.assign(cells, 0);
    f.surface.assign(cells, 1.0e30f);
    f.brook.assign(cells, 0);
    vector<f32> brookAway(cells, 1.0e30f);
    for (u32 r = 0; r < f.n; ++r) {
        for (u32 c = 0; c < f.n; ++c) {
            f.h[static_cast<size_t>(r) * f.n + c] =
                ground[static_cast<size_t>(r * stride) * window.n + c * stride];
        }
    }
    f.smooth = f.h;
    for (u32 r = 1; r + 1 < f.n; ++r) {
        for (u32 c = 1; c + 1 < f.n; ++c) {
            f32 sum = 0.0f;
            for (i32 dr = -1; dr <= 1; ++dr) {
                for (i32 dc = -1; dc <= 1; ++dc) {
                    sum += f.h[static_cast<size_t>(static_cast<i32>(r) + dr) * f.n +
                               static_cast<size_t>(static_cast<i32>(c) + dc)];
                }
            }
            f.smooth[static_cast<size_t>(r) * f.n + c] = sum / 9.0f;
        }
    }
    f.cliff.assign(cells, 0);
    for (u32 r = 1; r + 1 < f.n; ++r) {
        for (u32 c = 1; c + 1 < f.n; ++c) {
            const size_t i = static_cast<size_t>(r) * f.n + c;
            const f32 hx = f.smooth[i + 1] - f.smooth[i - 1];
            const f32 hz = f.smooth[i + f.n] - f.smooth[i - f.n];
            f.cliff[i] =
                std::sqrt(hx * hx + hz * hz) / (2.0f * f.step) > kCliffSlope;
        }
    }
    // Still water: the sea, and the lakes through their bounds first
    // (lakeCovering walks every lake).
    for (u32 r = 0; r < f.n; ++r) {
        for (u32 c = 0; c < f.n; ++c) {
            const size_t i = static_cast<size_t>(r) * f.n + c;
            if (f.h[i] < seaLevel + 0.5f) {
                f.water[i] = Still;
            }
        }
    }
    for (const Lake& lake : hydro.lakes) {
        const i32 c0 = static_cast<i32>(std::floor((lake.minX - f.originX) / f.step));
        const i32 c1 = static_cast<i32>(std::ceil((lake.maxX - f.originX) / f.step));
        const i32 r0 = static_cast<i32>(std::floor((lake.minZ - f.originZ) / f.step));
        const i32 r1 = static_cast<i32>(std::ceil((lake.maxZ - f.originZ) / f.step));
        for (i32 r = glm::max(r0, 0); r <= glm::min(r1, static_cast<i32>(f.n) - 1); ++r) {
            for (i32 c = glm::max(c0, 0); c <= glm::min(c1, static_cast<i32>(f.n) - 1); ++c) {
                if (lake.covers(f.x(static_cast<u32>(c)), f.z(static_cast<u32>(r)))) {
                    const size_t i = static_cast<size_t>(r) * f.n + static_cast<size_t>(c);
                    f.water[i] = Still;
                    f.surface[i] = glm::min(f.surface[i], lake.level);
                }
            }
        }
    }
    const auto stamp = [&](auto& grid, bool courses, f32 x, f32 z, f32 radius,
                           auto v) {
        const i32 c0 = static_cast<i32>(std::floor((x - radius - f.originX) / f.step));
        const i32 c1 = static_cast<i32>(std::ceil((x + radius - f.originX) / f.step));
        const i32 r0 = static_cast<i32>(std::floor((z - radius - f.originZ) / f.step));
        const i32 r1 = static_cast<i32>(std::ceil((z + radius - f.originZ) / f.step));
        for (i32 r = glm::max(r0, 0); r <= glm::min(r1, static_cast<i32>(f.n) - 1); ++r) {
            for (i32 c = glm::max(c0, 0); c <= glm::min(c1, static_cast<i32>(f.n) - 1); ++c) {
                if (dmath::hypot(f.x(static_cast<u32>(c)) - x,
                               f.z(static_cast<u32>(r)) - z) <= radius) {
                    auto& cell = grid[static_cast<size_t>(r) * f.n + static_cast<size_t>(c)];
                    if (courses && cell == Still) {
                        continue; // a lake stays a lake under its course
                    }
                    cell = cell > v ? cell : v;
                }
            }
        }
    };
    // A band at least 12 m of half-width: no move slips through a brook.
    for (const River& river : hydro.rivers) {
        for (size_t k = 0; k + 1 < river.points.size(); ++k) {
            const RiverPoint& p = river.points[k];
            const RiverPoint& q = river.points[k + 1];
            const f32 len = dmath::hypot(q.x - p.x, q.z - p.z);
            if (p.halfWidth < 0.5f || q.halfWidth < 0.5f || len > 200.0f) {
                continue;
            }
            const bool brook = p.tier == 0;
            if (brook) {
                f.brooks.push_back({ { p.x, p.z }, { q.x, q.z }, p.surface, q.surface,
                                     p.halfWidth, q.halfWidth });
            }
            const u32 steps = glm::max(1u, static_cast<u32>(len / 8.0f));
            for (u32 s = 0; s <= steps; ++s) {
                const f32 t = static_cast<f32>(s) / static_cast<f32>(steps);
                const f32 x = glm::mix(p.x, q.x, t), z = glm::mix(p.z, q.z, t);
                const f32 radius =
                    glm::max(glm::mix(p.halfWidth, q.halfWidth, t), 12.0f);
                if (brook) {
                    const f32 reach = radius + f.step;
                    const i32 last = static_cast<i32>(f.n) - 1;
                    for (i32 r = glm::max(static_cast<i32>(std::floor(
                                              (z - reach - f.originZ) / f.step)), 0);
                         r <= glm::min(static_cast<i32>(std::ceil(
                                           (z + reach - f.originZ) / f.step)), last);
                         ++r) {
                        for (i32 c = glm::max(static_cast<i32>(std::floor(
                                                  (x - reach - f.originX) / f.step)), 0);
                             c <= glm::min(static_cast<i32>(std::ceil(
                                               (x + reach - f.originX) / f.step)), last);
                             ++c) {
                            const size_t i = static_cast<size_t>(r) * f.n +
                                             static_cast<size_t>(c);
                            const f32 d = dmath::hypot(f.x(static_cast<u32>(c)) - x,
                                                     f.z(static_cast<u32>(r)) - z);
                            if (d < brookAway[i]) {
                                brookAway[i] = d;
                                f.brook[i] = static_cast<u32>(f.brooks.size());
                            }
                        }
                    }
                }
                stamp(f.water, true, x, z, radius,
                      static_cast<u8>(1 + glm::min<u32>(p.tier, 2)));
                const f32 level = glm::mix(p.surface, q.surface, t);
                const GridSpec::CellRange range { 
                    static_cast<i32>(std::floor((x - radius - f.originX) / f.step)),
                    static_cast<i32>(std::ceil((x + radius - f.originX) / f.step)),
                    static_cast<i32>(std::floor((z - radius - f.originZ) / f.step)),
                    static_cast<i32>(std::ceil((z + radius - f.originZ) / f.step)) };
                const i32 last = static_cast<i32>(f.n) - 1;
                for (i32 r = glm::max(range.r0, 0); r <= glm::min(range.r1, last); ++r) {
                    for (i32 c = glm::max(range.c0, 0); c <= glm::min(range.c1, last);
                         ++c) {
                        if (dmath::hypot(f.x(static_cast<u32>(c)) - x,
                                       f.z(static_cast<u32>(r)) - z) <= radius) {
                            f32& cell = f.surface[static_cast<size_t>(r) * f.n +
                                                  static_cast<size_t>(c)];
                            cell = glm::min(cell, level);
                        }
                    }
                }
            }
        }
        for (const Vec2& spot : river.fords) {
            stamp(f.ford, false, spot.x, spot.y, 24.0f, u8 { 1 });
        }
    }
    // The fleuves' fords, once every course is stamped.
    u32 sections = 0, quiet = 0, shallow = 0;
    for (const River& river : hydro.rivers) {
        struct Site {
            Vec3 at { 0.0f };
            Vec2 across { 0.0f };
            f32 half { 0.0f };
            f32 bank { 1.0e30f };
        };
        // The walker's ford: the full-cap core of the bed's.
        Site best;
        i32 stretch = -1;
        const auto keep = [&] {
            if (best.bank > 1.0e29f || f.fleuveFords.size() >= 0xfffeu) {
                return;
            }
            f.fleuveFords.push_back(best.at);
            const u16 id = static_cast<u16>(f.fleuveFords.size());
            const f32 reach = best.half + 2.0f * f.step;
            const f32 band = fordCoreRadius(params, 2, best.half);
            for (f32 s = -reach; s <= reach; s += 0.5f * f.step) {
                const f32 x = best.at.x + best.across.x * s;
                const f32 z = best.at.z + best.across.y * s;
                stamp(f.ford, false, x, z, band, u8 { 1 });
                stamp(f.fleuveFord, false, x, z, band, id);
            }
        };
        f32 along = 0.0f;
        for (size_t k = 1; k + 1 < river.points.size(); ++k) {
            const RiverPoint& p = river.points[k];
            along += dmath::hypot(p.x - river.points[k - 1].x,
                                p.z - river.points[k - 1].z);
            if (p.tier < 2) {
                continue;
            }
            // The reach around the point, kFleuveFordReach to each side.
            size_t a = k - 1, b = k + 1;
            while (a > 0 && dmath::hypot(river.points[a].x - p.x,
                                       river.points[a].z - p.z) < kFleuveFordReach) {
                --a;
            }
            while (b + 1 < river.points.size() &&
                   dmath::hypot(river.points[b].x - p.x, river.points[b].z - p.z) <
                       kFleuveFordReach) {
                ++b;
            }
            const RiverPoint& up = river.points[a];
            const RiverPoint& down = river.points[b];
            const i32 here = static_cast<i32>(along / kFleuveFordSpacing);
            if (here != stretch) {
                keep();
                best = Site {};
                stretch = here;
            }
            const f32 len = dmath::hypot(down.x - up.x, down.z - up.z);
            if (len < 1.0f || len > 400.0f) {
                continue;
            }
            ++sections;
            if ((up.surface - down.surface) / len > kFleuveFordSlope ||
                f.water[f.cellAt(p.x, p.z)] == Still) {
                continue;
            }
            ++quiet;
            const Vec2 across { -(down.z - up.z) / len, (down.x - up.x) / len };
            f32 deepest = 0.0f;
            for (f32 s = -p.halfWidth; s <= p.halfWidth; s += 0.5f * f.step) {
                deepest = glm::max(
                    deepest, p.surface - f.h[f.cellAt(p.x + across.x * s,
                                                      p.z + across.y * s)]);
            }
            if (deepest > kFleuveFordBed) {
                continue;
            }
            ++shallow;
            const f32 side = p.halfWidth + 2.0f * f.step;
            const f32 bank =
                glm::max(f.h[f.cellAt(p.x + across.x * side, p.z + across.y * side)],
                         f.h[f.cellAt(p.x - across.x * side, p.z - across.y * side)]) -
                p.surface;
            if (bank <= kFleuveFordBank && bank < best.bank) {
                best = { { p.x, p.surface, p.z }, across, p.halfWidth, bank };
            }
        }
        keep();
    }
    LOG_INFO("route field: {} fleuve ford sites ({} fleuve sections, {} quiet, "
             "{} shallow on their own)",
             f.fleuveFords.size(), sections, quiet, shallow);
    return f;
}

// Reads the fine ground over the field's cells inside the rect.
void surveyFine(RouteField& f, const GroundRead& fine, f32 minX, f32 minZ,
                f32 size) {
    constexpr u32 kTaps = 4; // per side: the fine ground's texels in a cell
    f.fine = &fine;
    f.low = f.h;
    f.high = f.h;
    core::parallelRows(f.n, [&](u32 r) {
        const f32 z = f.z(r);
        if (z < minZ || z > minZ + size) {
            return;
        }
        for (u32 c = 0; c < f.n; ++c) {
            const f32 x = f.x(c);
            if (x < minX || x > minX + size) {
                continue;
            }
            f32 lo = 1.0e30f, hi = -1.0e30f;
            for (u32 tz = 0; tz < kTaps; ++tz) {
                for (u32 tx = 0; tx < kTaps; ++tx) {
                    const f32 g = fine(
                        x + ((static_cast<f32>(tx) + 0.5f) / kTaps - 0.5f) * f.step,
                        z + ((static_cast<f32>(tz) + 0.5f) / kTaps - 0.5f) * f.step);
                    lo = glm::min(lo, g);
                    hi = glm::max(hi, g);
                }
            }
            const size_t i = static_cast<size_t>(r) * f.n + c;
            f.low[i] = lo;
            f.high[i] = hi;
        }
    });
}

// The paths already laid, per route cell: the path whose line holds the
// cell (kNoPath = none) and the point of its line there. A move between
// two cells of one path whose points follow one another walks that
// path, at `cost` meters of flat walk per meter
// (FinalizeParams::pathLaidCost).
constexpr u32 kNoPath = 0xffffffffu;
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

// The price of a move walked at `grade` (the grade the route holds
// there, routeCells).
f32 moveCost(const RouteField& f, const Walker& walker, u32 from, u32 to,
             f32 run, f32 grade) {
    const f32 gradeMax = walker.gradeMax;
    f32 mul = 1.0f + (grade / gradeMax) * (grade / gradeMax);
    if (grade > gradeMax) {
        const f32 over = (grade - gradeMax) / (walker.overGrade * gradeMax);
        mul = 2.0f + 2.0f * over + 8.0f * over * over;
    }
    bool cliff = f.cliff[to] != 0;
    f32 cost = 0.0f;
    // The fine ground under the move: what its relief leaves once the
    // profile has climbed all it may is the bench's to cut and fill.
    // Past its bounds it is a bench to cut deep; past the deepest cut
    // the profile cannot hold — a wall across the path —, a bridge to
    // build, priced as a fleuve off its fords: the route walks
    // kilometers round it and still links what nothing else joins.
    if (!f.low.empty() && walker.steepMax > 0.0f) {
        const f32 left = glm::max(f.high[from], f.high[to]) -
                         glm::min(f.low[from], f.low[to]) - walker.steepMax * run;
        cliff = cliff || left > 2.0f * walker.cutMax;
        if (left > glm::max(walker.cutMax, kSteepCutMax) + walker.cutMax) {
            cost += kEnter[Fleuve];
        }
    }
    if (cliff) {
        mul *= kCliffMul;
    }
    const u8 w = f.water[to];
    if (w == Still) {
        mul *= kSwimMul;
        if (f.water[from] == Dry) {
            cost += kEnter[Fleuve]; // a lake is no shortcut across a course
        }
    } else if (w != Dry) {
        const bool fleuveFord = w == Fleuve && f.fleuveFord[to] != 0;
        mul *= fleuveFord ? kWadeMul[Riviere] : kWadeMul[w];
        // A fleuve is entered at its price from a brook's band too.
        const u8 before = f.water[from];
        if (before == Dry || (w == Fleuve && before < Fleuve)) {
            cost += fleuveFord                    ? kFleuveFordEnter
                    : (w == Riviere && f.ford[to]) ? kFordEnter
                                                   : kEnter[w];
        }
    }
    return cost + run * mul;
}

// A* from (ax, az) to the first cell where `goalAway(row, col)` is 0 or
// less (the goal's cells; elsewhere any positive value), inside the
// rect (lowX, lowZ)-(highX, highZ). The cells of the route, start
// first; empty when the goal is out of reach. With `laid`, a move that
// walks a laid path costs its length at the laid cost and nothing else: its
// grade is the bench's, its crossing is there, its hairpin is built.
// `crowd` adds its price to a move by the cell it enters (Crowd).
template <typename Heuristic>
vector<u32> routeCells(const RouteField& f, const Walker& walker, f32 ax, f32 az,
                       f32 lowX, f32 lowZ, f32 highX, f32 highZ,
                       const Heuristic& goalAway, const Laid* laid = nullptr,
                       const vector<f32>* crowd = nullptr) {
    if (f.cancel && f.cancel->load(std::memory_order_relaxed)) {
        return {};
    }
    // The cheapest meter a move can cost.
    const f32 cheapest = laid != nullptr ? glm::min(laid->cost, 1.0f) : 1.0f;
    const i32 n = static_cast<i32>(f.n);
    const auto cellOf = [&](f32 v, f32 lo) {
        return glm::clamp(static_cast<i32>(std::lround((v - lo) / f.step)), 0, n - 1);
    };
    const i32 c0 = cellOf(lowX, f.originX);
    const i32 c1 = cellOf(highX, f.originX);
    const i32 r0 = cellOf(lowZ, f.originZ);
    const i32 r1 = cellOf(highZ, f.originZ);
    const i32 w = c1 - c0 + 1;
    const i32 hgt = r1 - r0 + 1;
    // The state is (cell, heading of the move that reached it): a turn
    // costs kTurnCost meters per radian, so the route takes a slope in
    // LONG switchback legs — free turns gave zigzags a few cells long,
    // which the line's smoothing flattened into a straight climb.
    // The grade a move is priced at is the one the BENCH will hold: the
    // route's grade read over the walker's baseline (a running mean of
    // the moves' own grades, carried along the best way to each state).
    // Sixteen headings leave no gentle move across a steep hillside —
    // a contour along an axis has nothing between level and 45 % of
    // the slope — but a level move and a climbing one in turn ARE a
    // gentle traverse once the line is smoothed and benched; priced
    // move by move, the route stacked short climbing legs up the face.
    constexpr u32 kHeadings = 16;
    f32 heading[kHeadings], run[kHeadings], keep[kHeadings], least[kHeadings];
    for (u32 m = 0; m < kHeadings; ++m) {
        heading[m] = dmath::atan2(static_cast<f32>(kMoves[m][1]),
                                static_cast<f32>(kMoves[m][0]));
        run[m] = f.step * dmath::hypot(static_cast<f32>(kMoves[m][0]),
                                     static_cast<f32>(kMoves[m][1]));
        keep[m] = walker.baseline > 0.0f ? dmath::exp(-run[m] / walker.baseline)
                                         : 0.0f;
        // No move costs less than its run at the cheapest meter.
        least[m] = cheapest * run[m];
    }
    f32 turn[kHeadings][kHeadings], bend[kHeadings][kHeadings];
    for (u32 i = 0; i < kHeadings; ++i) {
        for (u32 j = 0; j < kHeadings; ++j) {
            f32 delta = std::abs(heading[i] - heading[j]);
            delta = glm::min(delta, core::kTau - delta);
            turn[i][j] = bend[i][j] = walker.turnCost * delta;
            // Read over a baseline, a grade is diluted by any level
            // walk: a spur out and back between two steep moves would
            // pay for a climb the line, folded on itself, cannot hold.
            // A turn back is a hairpin — a platform to cut — and is
            // priced as one: the route takes a face in few long legs.
            if (walker.baseline > 0.0f && delta > core::kPi * 0.5f) {
                const f32 back = (delta - core::kPi * 0.5f) / (core::kPi * 0.5f);
                turn[i][j] += kHairpinCost * back * back;
            }
        }
    }
    const size_t windowCells = static_cast<size_t>(w) * hgt;
    // The heuristic of a cell: the cheapest way left to the goal on the
    // same moves priced at the least they can cost whatever the route
    // before them — no turn, no crowd, the grade a move holds when the
    // way to it was level, a laid path at its price where one runs. One
    // search back from the goal over the cells alone (no heading); the
    // route search then opens little past the ways that can still win.
    // Held a hair under, so the sums' rounding never overshoots it.
    constexpr f32 kUnder = 0.999f;
    vector<f32> away(windowCells, 1.0e30f);
    {
        FloodHeap back { windowCells };
        for (i32 row = r0; row <= r1; ++row) {
            for (i32 c = c0; c <= c1; ++c) {
                if (goalAway(row, c) <= 0.0f) {
                    const u32 at = static_cast<u32>((row - r0) * w + (c - c0));
                    away[at] = 0.0f;
                    back.push(floodKey(0.0f, at));
                }
            }
        }
        if (back.empty()) {
            return {}; // no goal in the window
        }
        while (!back.empty()) {
            const u64 top = back.pop();
            const u32 at = static_cast<u32>(top & 0xffffffffull);
            if (floodLevel(top) > away[at]) {
                continue; // a stale entry
            }
            const i32 row = r0 + static_cast<i32>(at) / w;
            const i32 c = c0 + static_cast<i32>(at) % w;
            const u32 to = static_cast<u32>(row * n + c);
            for (u32 m = 0; m < kHeadings; ++m) {
                const i32 pr = row - kMoves[m][1], pc = c - kMoves[m][0];
                if (pr < r0 || pr > r1 || pc < c0 || pc > c1) {
                    continue;
                }
                const u32 from = static_cast<u32>(pr * n + pc);
                const f32 grade =
                    glm::mix(std::abs(f.smooth[to] - f.smooth[from]) / run[m],
                             0.0f, keep[m]);
                f32 cost = moveCost(f, walker, from, to, run[m], grade);
                if (laid != nullptr && laid->walks(from, to)) {
                    cost = glm::min(cost, laid->cost * run[m]);
                }
                const u32 prev = static_cast<u32>((pr - r0) * w + (pc - c0));
                if (away[at] + cost < away[prev]) {
                    away[prev] = away[at] + cost;
                    back.push(floodKey(away[prev], prev));
                }
            }
        }
        for (f32& value : away) {
            value *= kUnder;
        }
    }
    const auto heuristic = [&](i32 row, i32 c) {
        return away[static_cast<size_t>(row - r0) * w + (c - c0)];
    };
    vector<f32> best(windowCells * kHeadings, 1.0e30f);
    vector<u32> parent(best.size(), 0xffffffffu);
    vector<f32> held(best.size(), 0.0f); // the grade held on arrival
    // (f-score, state), the cheapest first.
    FloodHeap open { windowCells };
    // A start outside the window sets out from its nearest cell.
    const i32 sc = glm::clamp(cellOf(ax, f.originX), c0, c1);
    const i32 sr = glm::clamp(cellOf(az, f.originZ), r0, r1);
    const u32 start = static_cast<u32>((sr - r0) * w + (sc - c0));
    for (u32 m = 0; m < kHeadings; ++m) {
        best[static_cast<size_t>(start) * kHeadings + m] = 0.0f;
        open.push(floodKey(heuristic(sr, sc), start * kHeadings + m));
    }
    u32 goal = 0xffffffffu;
    while (!open.empty()) {
        const u64 top = open.pop();
        const f32 score = floodLevel(top);
        const u32 state = static_cast<u32>(top & 0xffffffffull);
        const u32 at = state / kHeadings;
        const u32 dir = state % kHeadings;
        const i32 row = r0 + static_cast<i32>(at) / w;
        const i32 c = c0 + static_cast<i32>(at) % w;
        const f32 h = heuristic(row, c);
        if (score > best[state] + h + 1.0e-3f) {
            continue; // a stale entry
        }
        if (h <= 0.0f) {
            goal = state;
            break;
        }
        const u32 from = static_cast<u32>(row * n + c);
        for (u32 m = 0; m < kHeadings; ++m) {
            const i32 nr = row + kMoves[m][1], nc = c + kMoves[m][0];
            if (nr < r0 || nr > r1 || nc < c0 || nc > c1) {
                continue;
            }
            const u32 next =
                static_cast<u32>((nr - r0) * w + (nc - c0)) * kHeadings + m;
            if (best[state] + least[m] >= best[next]) {
                continue; // no price of this move betters the state
            }
            const u32 to = static_cast<u32>(nr * n + nc);
            const f32 grade =
                glm::mix(std::abs(f.smooth[to] - f.smooth[from]) / run[m],
                         held[state], keep[m]);
            const bool walksLaid = laid != nullptr && laid->walks(from, to);
            const f32 g =
                walksLaid
                    ? best[state] + bend[dir][m] + laid->cost * run[m]
                    : best[state] + turn[dir][m] +
                          moveCost(f, walker, from, to, run[m], grade) +
                          (crowd != nullptr ? (*crowd)[to] : 0.0f);
            if (g < best[next]) {
                best[next] = g;
                held[next] = grade;
                parent[next] = state;
                open.push(floodKey(g + heuristic(nr, nc), next));
            }
        }
    }
    vector<u32> cells;
    for (u32 state = goal; state != 0xffffffffu; state = parent[state]) {
        const u32 at = state / kHeadings;
        cells.push_back(static_cast<u32>((r0 + static_cast<i32>(at) / w) * n +
                                         (c0 + static_cast<i32>(at) % w)));
    }
    std::reverse(cells.begin(), cells.end());
    return cells;
}

// The path's long profile: the ground along the line held under
// `gradeMax` — the mean of the lowest profile of that grade over the
// ground and the highest under it (cut = fill), smoothed, then kept
// within `cutMax` of the ground and ON the ground where the path is in
// the water. Past the cut bound the stretch would stay steep: with
// `steepMax` > 0 the dry points are then lowered — never raised —
// until no step of the profile climbs faster (the highest profile
// under it at that grade, the water and the terraces being fixed
// points): a ledge is cut through, a bank is ramped down to the water.
// `brook` marks the points at a brook. They are fords: fixed points,
// their level the brook's water (the bed the water pass cuts there is
// as deep as it takes — a bench that passes over level is cut through
// and left a slot across the path).
// `pinFront` / `pinBack` hold an end at the level it comes with (the
// path it leaves or joins there). `low` / `high`, when given, are the
// lowest and the highest ground under the line around each point: the
// fill is bounded from the lowest, the deepest cut from the highest.
void gradeProfile(const vector<Vec2>& line, const vector<u8>& wet, f32 gradeMax,
                  f32 cutMax, vector<f32>& level, f32 steepMax = 0.0f,
                  const vector<u8>* brook = nullptr, bool pinFront = false,
                  bool pinBack = false,
                  const vector<f32>* low = nullptr,
                  const vector<f32>* high = nullptr) {
    const size_t count = level.size();
    if (count < 3) {
        return;
    }
    const vector<f32> ground = level;
    // The points the profile does not move.
    vector<u8> hold(wet.begin(), wet.end());
    if (brook != nullptr) {
        for (size_t i = 0; i < count; ++i) {
            hold[i] = hold[i] || (*brook)[i];
        }
    }
    hold.front() = hold.front() || pinFront;
    hold.back() = hold.back() || pinBack;
    vector<f32> upper = ground, lower = ground;
    for (size_t i = 1; i < count; ++i) {
        const f32 rise = gradeMax * glm::distance(line[i - 1], line[i]);
        upper[i] = glm::max(upper[i], upper[i - 1] - rise);
        lower[i] = glm::min(lower[i], lower[i - 1] + rise);
    }
    for (size_t i = count - 1; i-- > 0;) {
        const f32 rise = gradeMax * glm::distance(line[i + 1], line[i]);
        upper[i] = glm::max(upper[i], upper[i + 1] - rise);
        lower[i] = glm::min(lower[i], lower[i + 1] + rise);
    }
    for (size_t i = 0; i < count; ++i) {
        level[i] = 0.5f * (upper[i] + lower[i]);
    }
    for (u32 pass = 0; pass < 2; ++pass) {
        vector<f32> smooth = level;
        for (size_t i = 1; i + 1 < count; ++i) {
            smooth[i] = 0.25f * level[i - 1] + 0.5f * level[i] + 0.25f * level[i + 1];
        }
        level.swap(smooth);
    }
    for (size_t i = 0; i < count; ++i) {
        level[i] = hold[i] ? ground[i]
                           : glm::clamp(level[i], ground[i] - cutMax,
                                        ground[i] + cutMax);
        // A hollow under the line between two points is filled no
        // deeper than a point's ground is: the profile dips to it.
        if (!hold[i] && low != nullptr) {
            level[i] = glm::min(level[i], (*low)[i] + cutMax);
        }
    }
    if (steepMax > 0.0f) {
        // The bench meets the water a route texel before the route's
        // wet cells: the ribbon's edge falls anywhere inside the cell.
        const auto rise = [&](size_t from, size_t to) {
            const f32 run = glm::distance(line[from], line[to]);
            return steepMax *
                   (wet[from] == 1 ? glm::max(run - kRouteTexel, 0.0f) : run);
        };
        // The way down to a ford is a ramp, not the steepest step the
        // profile allows: from a brook's water the bench climbs at
        // kFordGrade of that until it meets the profile.
        if (brook != nullptr) {
            constexpr f32 kFordGrade = 0.5f; // hand-tuned
            const auto ramp = [&](size_t i, size_t before, f32& carry) {
                if ((*brook)[i]) {
                    carry = level[i];
                } else if (carry < 1.0e29f) {
                    carry += kFordGrade * steepMax *
                             glm::distance(line[before], line[i]);
                    if (hold[i] || carry >= level[i]) {
                        carry = 1.0e30f; // the ramp is out
                    } else {
                        level[i] = carry;
                    }
                }
            };
            f32 carry = 1.0e30f;
            for (size_t i = 0; i < count; ++i) {
                ramp(i, i > 0 ? i - 1 : 0, carry);
            }
            carry = 1.0e30f;
            for (size_t i = count; i-- > 0;) {
                ramp(i, i + 1 < count ? i + 1 : i, carry);
            }
        }
        for (size_t i = 1; i < count; ++i) {
            if (!hold[i]) {
                level[i] = glm::min(level[i], level[i - 1] + rise(i - 1, i));
            }
        }
        for (size_t i = count - 1; i-- > 0;) {
            if (!hold[i]) {
                level[i] = glm::min(level[i], level[i + 1] + rise(i + 1, i));
            }
        }
        for (size_t i = 0; i < count; ++i) {
            if (!hold[i]) {
                level[i] = glm::max(level[i],
                                    (high != nullptr ? (*high)[i] : ground[i]) -
                                        glm::max(cutMax, kSteepCutMax));
            }
        }
    }
}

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
            if (!path.wet[k]) {
                buckets[key(cellOf(path.points[k].x), cellOf(path.points[k].z))]
                    .push_back({ id, k });
            }
        }
    }
};

// Where a line crowds another stretch — one of an earlier line, or one
// of its own further along: two benches whose strips overlap at levels
// apart cut one another, and the ground along each line steps from its
// level to the other's (a wall across the path). A spot per crowded
// point of `path`, half-way to the stretch it crowds. `pathOf(id)` is
// the line `traces` knows as id; `path` itself goes by `self`.
constexpr f32 kCrowdStep = 2.5f;  // the levels apart two strips may overlap at
constexpr f32 kCrowdSlope = 0.5f; // and what a meter between the lines allows
constexpr u32 kCrowdApart = 6;    // the points of its own line a point neighbours
template <typename PathOf>
vector<Vec2> crowdedSpots(const MapPath& path, u32 self, const Traces& traces,
                          const PathOf& pathOf, const FinalizeParams& params) {
    constexpr f32 kBankFoot = 2.0f;
    const auto halfOf = [&](const MapPath& line) {
        return line.tier == 0 ? params.sentierHalfWidth : params.pathHalfWidth;
    };
    Traces own;
    own.add(self, path);
    vector<Vec2> spots;
    for (u32 i = 0; i < path.points.size(); ++i) {
        if (path.wet[i]) {
            continue;
        }
        const Vec3& p = path.points[i];
        bool crowded = false;
        Vec2 spot { 0.0f };
        const i32 cx = Traces::cellOf(p.x), cz = Traces::cellOf(p.z);
        const Traces* const sets[2] = { &traces, &own };
        for (const Traces* set : sets) {
            for (i32 dz = -1; dz <= 1 && !crowded; ++dz) {
                for (i32 dx = -1; dx <= 1 && !crowded; ++dx) {
                    const auto bucket = set->buckets.find(Traces::key(cx + dx, cz + dz));
                    if (bucket == set->buckets.end()) {
                        continue;
                    }
                    for (const auto& [id, j] : bucket->second) {
                        if (id == self && (set != &own ||
                                           (i > j ? i - j : j - i) <= kCrowdApart)) {
                            continue;
                        }
                        const MapPath& other = id == self ? path : pathOf(id);
                        const f32 clear = halfOf(path) + halfOf(other) + kBankFoot;
                        // The nearest of the two segments at that point.
                        for (const u32 k : { j > 0 ? j - 1 : j, j }) {
                            if (k + 1 >= other.points.size() || other.wet[k] ||
                                other.wet[k + 1]) {
                                continue;
                            }
                            const Vec3& a = other.points[k];
                            const Vec3& b = other.points[k + 1];
                            const Vec2 along { b.x - a.x, b.z - a.z };
                            const f32 len2 = glm::dot(along, along);
                            const f32 t =
                                len2 > 0.0f
                                    ? glm::clamp(glm::dot(Vec2 { p.x - a.x, p.z - a.z },
                                                          along) / len2,
                                                 0.0f, 1.0f)
                                    : 0.0f;
                            const Vec2 q = Vec2 { a.x, a.z } + along * t;
                            const f32 d = glm::distance(Vec2 { p.x, p.z }, q);
                            if (d < clear && std::abs(glm::mix(a.y, b.y, t) - p.y) >
                                                 kCrowdStep + kCrowdSlope * d) {
                                crowded = true;
                                spot = 0.5f * (Vec2 { p.x, p.z } + q);
                            }
                        }
                        if (crowded) {
                            break;
                        }
                    }
                }
            }
        }
        if (crowded) {
            spots.push_back(spot);
        }
    }
    return spots;
}

// Where a line's own level is a wall: a step no walker climbs, left
// where the profile could not hold its grade. A spot per step.
constexpr f32 kWallGrade = 1.0f;
vector<Vec2> wallSpots(const MapPath& path) {
    vector<Vec2> spots;
    for (size_t i = 1; i < path.points.size(); ++i) {
        const Vec3& a = path.points[i - 1];
        const Vec3& b = path.points[i];
        const f32 run = dmath::hypot(b.x - a.x, b.z - a.z);
        if (path.wet[i] || path.wet[i - 1] || run < 0.5f) {
            continue;
        }
        if (std::abs(b.y - a.y) > kWallGrade * run) {
            spots.push_back({ 0.5f * (a.x + b.x), 0.5f * (a.z + b.z) });
        }
    }
    return spots;
}

// The price of a crowded spot on the next try at a route: the route
// goes round it, or through at a price that grows with the tries.
struct Crowd {
    static constexpr f32 kCost = 400.0f;  // meters of walk per cell, per try
    static constexpr f32 kReach = 16.0f;  // around a spot
    static constexpr u32 kTries = 2;      // the routes tried after the first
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
                        glm::max(price[cell], kCost * static_cast<f32>(attempt));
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
void logDeepCut(const MapPath& path, const DeepCut& cut) {
    if (cut.deepest > 0.0f) {
        LOG_INFO("paths: a walkable profile cuts past the bound over {:.0f} m of a "
                 "{:.0f} m {}, {:.1f} m at the deepest ({:.0f}, {:.0f})",
                 cut.length, path.length, path.tier == 0 ? "sentier" : "chemin",
                 cut.deepest, cut.at.x, cut.at.y);
    }
}

MapPath tracePath(const RouteField& field, const GridSpec& window,
                  const vector<f32>& ground, const vector<Village>& villages,
                  const vector<u32>& cells, Vec2 from, Vec2 to,
                  const f32* startLevel, const f32* endLevel, f32 gradeMax,
                  f32 cutMax, f32 steepMax, f32 settle = 0.0f,
                  DeepCut* deepCut = nullptr, vector<u32>* cellPoint = nullptr) {
    // The crossings, on the route's own cells (the smoothed line
    // below grazes the bands' edges): one per wet run, at its
    // entry, by the highest tier met (a lake alone counts as a
    // fleuve: no ford). A fleuve walked on one of its fords is a ford
    // (tier 1), placed on the ford's site.
    vector<MapPath::Crossing> crossed;
    {
        // The wet run being walked: its fleuve cells, those of them on
        // a ford, the ford's site.
        bool inWater = false;
        u32 fleuve = 0, forded = 0;
        u16 site = 0;
        const auto close = [&] {
            // The route's moves may graze the ford's edge.
            if (inWater && site != 0 && forded * 5 >= fleuve * 4 &&
                crossed.back().tier <= 1) {
                crossed.back().tier = 1;
                crossed.back().at = field.fleuveFords[site - 1];
            } else if (inWater && fleuve > 0) {
                crossed.back().tier = 2;
            }
        };
        for (const u32 cell : cells) {
            const u8 w = field.water[cell];
            if (w == Dry) {
                close();
                inWater = false;
                continue;
            }
            if (!inWater) {
                crossed.push_back({ { field.x(cell % field.n), field.h[cell],
                                      field.z(cell / field.n) },
                                    0 });
                fleuve = forded = 0;
                site = 0;
            }
            inWater = true;
            if (w == Fleuve) {
                ++fleuve;
                if (field.fleuveFord[cell] != 0) {
                    ++forded;
                    site = field.fleuveFord[cell];
                }
            } else {
                crossed.back().tier = glm::max(
                    crossed.back().tier, w == Still ? 2u : static_cast<u32>(w) - 1u);
            }
        }
        close();
    }
    // The cells' staircase smoothed lightly (a switchback keeps
    // its turn), then a point every route texel; the ends sit
    // on the two hearts.
    vector<Vec2> line;
    line.push_back(from);
    for (const u32 cell : cells) {
        line.push_back({ field.x(cell % field.n), field.z(cell / field.n) });
    }
    line.push_back(to);
    for (u32 pass = 0; pass < 2; ++pass) {
        vector<Vec2> smooth = line;
        for (size_t i = 1; i + 1 < line.size(); ++i) {
            smooth[i] =
                0.25f * line[i - 1] + 0.5f * line[i] + 0.25f * line[i + 1];
        }
        line.swap(smooth);
    }
    vector<Vec2> points;
    f32 walked = 0.0f, next = 0.0f;
    points.push_back(line.front());
    for (size_t i = 1; i < line.size(); ++i) {
        const f32 seg = glm::distance(line[i - 1], line[i]);
        while (seg > 0.0f && next + kRouteTexel <= walked + seg) {
            next += kRouteTexel;
            points.push_back(
                glm::mix(line[i - 1], line[i], (next - walked) / seg));
        }
        walked += seg;
        if (cellPoint != nullptr && i <= cells.size()) {
            cellPoint->push_back(static_cast<u32>(points.size()) - 1);
        }
    }
    points.push_back(line.back());

    MapPath path;
    path.crossings = std::move(crossed);
    // The ground under a point: the villages' terraces where the
    // path runs on one, the window's ground elsewhere.
    vector<f32> level, low, high;
    vector<u8> brook;
    const auto groundAt = [&](Vec2 q) {
        return field.fine != nullptr ? (*field.fine)(q.x, q.y)
                                     : bilinearWorld(window, ground, q.x, q.y);
    };
    const auto survey = [&] {
        constexpr f32 kSurveyStep = 2.0f; // the fine ground's texel
        level.resize(points.size());
        low.resize(points.size());
        high.resize(points.size());
        path.wet.resize(points.size());
        brook.resize(points.size());
        for (size_t i = 0; i < points.size(); ++i) {
            const Vec2 p = points[i];
            f32 h = groundAt(p);
            f32 lo = h, hi = h;
            // The ground under the line half-way to each neighbour.
            if (field.fine != nullptr) {
                for (const size_t other : { i > 0 ? i - 1 : i,
                                            i + 1 < points.size() ? i + 1 : i }) {
                    const f32 half = 0.5f * glm::distance(points[other], p);
                    const u32 steps = static_cast<u32>(half / kSurveyStep);
                    for (u32 k = 1; k <= steps; ++k) {
                        const f32 g = groundAt(glm::mix(
                            p, points[other],
                            0.5f * static_cast<f32>(k) / static_cast<f32>(steps)));
                        lo = glm::min(lo, g);
                        hi = glm::max(hi, g);
                    }
                }
            }
            bool onVillage = false;
            for (const Village& v : villages) {
                f32 weight = 0.0f;
                const f32 target = villageGroundAt(v, p.x, p.y, weight);
                h = glm::mix(h, target, weight);
                lo = glm::mix(lo, target, weight);
                hi = glm::mix(hi, target, weight);
                onVillage = onVillage || weight > 0.0f;
            }
            level[i] = h;
            low[i] = lo;
            high[i] = hi;
            // No bench in a rivière, a fleuve or a lake (the water
            // pass owns that ground) nor on a village (its terraces
            // are the ground). A brook is forded: the bench comes
            // down to its water and the bed is cut across it.
            const u32 cell = field.cellAt(p.x, p.y);
            const u8 w = field.water[cell];
            path.wet[i] = w >= Riviere ? 1 : onVillage ? 2 : 0;
            f32 water = 0.0f;
            brook[i] = path.wet[i] == 0 && field.brookAt(p.x, p.y, water);
            if (brook[i]) {
                level[i] = glm::min(level[i], water);
            }
            // In the band of the map's lines no bench is cut: the
            // point is held on the ground like a ford's.
            brook[i] = brook[i] ||
                       (path.wet[i] == 0 && field.inLineBand(p.x, p.y));
            // In the water the path is AT the water: the window's
            // ground at a ribbon's edge is still the bank.
            if (path.wet[i] == 1) {
                level[i] = glm::min(level[i], field.surface[cell]);
            }
        }
        if (startLevel != nullptr) {
            level.front() = *startLevel;
        }
        if (endLevel != nullptr) {
            level.back() = *endLevel;
        }
    };
    survey();
    if (settle > 0.0f && points.size() > 6) {
        constexpr u32 kSettlePasses = 3;
        constexpr f32 kSettleStep = 1.0f;
        // What a meter off the route costs, in meters off the profile.
        constexpr f32 kSettleDrift = 0.05f;
        const i32 reach = static_cast<i32>(settle / kSettleStep);
        for (u32 pass = 0; pass < kSettlePasses; ++pass) {
            // The profile the line should hold: the grade, no cut bound.
            vector<f32> held = level;
            gradeProfile(points, path.wet, gradeMax, 1.0e9f, held, 0.0f, &brook);
            vector<f32> shift(points.size(), 0.0f);
            vector<Vec2> normal(points.size(), Vec2 { 0.0f });
            for (size_t i = 2; i + 2 < points.size(); ++i) {
                const Vec2 along = points[i + 1] - points[i - 1];
                const f32 len = glm::length(along);
                if (path.wet[i] || brook[i] || len < 0.1f) {
                    continue;
                }
                normal[i] = Vec2 { -along.y, along.x } / len;
                f32 best = std::abs(level[i] - held[i]);
                for (i32 k = -reach; k <= reach; ++k) {
                    const f32 off = static_cast<f32>(k) * kSettleStep;
                    const Vec2 q = points[i] + normal[i] * off;
                    if (k == 0 || field.water[field.cellAt(q.x, q.y)] != Dry) {
                        continue;
                    }
                    const f32 miss =
                        std::abs(groundAt(q) - held[i]) +
                        kSettleDrift * std::abs(off);
                    if (miss < best) {
                        best = miss;
                        shift[i] = off;
                    }
                }
            }
            for (u32 smoothing = 0; smoothing < 2; ++smoothing) {
                vector<f32> smooth = shift;
                for (size_t i = 2; i + 2 < shift.size(); ++i) {
                    smooth[i] = path.wet[i] ? 0.0f
                                            : 0.25f * shift[i - 1] + 0.5f * shift[i] +
                                                  0.25f * shift[i + 1];
                }
                shift.swap(smooth);
            }
            for (size_t i = 2; i + 2 < points.size(); ++i) {
                points[i] += normal[i] * shift[i];
            }
            survey();
        }
        walked = 0.0f;
        for (size_t i = 1; i < points.size(); ++i) {
            walked += glm::distance(points[i - 1], points[i]);
        }
    }
    path.length = walked;
    const vector<f32> surveyed = level;
    gradeProfile(points, path.wet, gradeMax, cutMax, level, steepMax, &brook,
                 startLevel != nullptr, endLevel != nullptr,
                 field.fine != nullptr ? &low : nullptr,
                 field.fine != nullptr ? &high : nullptr);
    // What staying walkable cost: the stretch cut past the cut bound.
    if (deepCut != nullptr) {
        for (size_t i = 1; i < points.size(); ++i) {
            const f32 cut = surveyed[i] - level[i];
            if (path.wet[i] || cut <= cutMax + 0.5f) {
                continue;
            }
            deepCut->length += glm::distance(points[i - 1], points[i]);
            if (cut > deepCut->deepest) {
                deepCut->deepest = cut;
                deepCut->at = points[i];
            }
        }
    }
    path.points.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        path.points.push_back({ points[i].x, level[i], points[i].y });
    }
    return path;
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
    const Walker walker { gradeMax, kCartOverGrade, kCartTurnCost,
                          params.routeGradeBaseline,
                          params.pathSteepMax, params.pathCutMax };
    // The route of a link: the two ends' window grown by the margin,
    // kept inside the rect.
    const auto route = [&](size_t a, Vec2 goal, const Laid* laid,
                           const vector<f32>* crowd = nullptr) {
        const Village& va = villages[a];
        return routeCells(
            field, walker, va.x, va.z,
            glm::max(glm::min(va.x, goal.x) - kRouteMargin, minX + kInset),
            glm::max(glm::min(va.z, goal.y) - kRouteMargin, minZ + kInset),
            glm::min(glm::max(va.x, goal.x) + kRouteMargin, minX + size - kInset),
            glm::min(glm::max(va.z, goal.y) + kRouteMargin, minZ + size - kInset),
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
    if (params.pathLaidCost <= 0.0f) {
        // Each link routed on its own (the field is read-only): one per
        // thread. A link out of reach leaves its slot empty.
        vector<MapPath> routed(links.size());
        vector<u8> found(links.size(), 0);
        core::parallelRows(static_cast<u32>(links.size()), [&](u32 link) {
            const size_t a = links[link].first;
            const size_t b = links[link].second;
            const vector<u32> cells =
                route(a, { villages[b].x, villages[b].z }, nullptr);
            if (cells.size() < 2) {
                return;
            }
            DeepCut deepCut;
            MapPath path = tracePath(
                field, window, ground, villages, cells,
                { villages[a].x, villages[a].z }, { villages[b].x, villages[b].z },
                nullptr, nullptr, gradeMax, params.pathCutMax, params.pathSteepMax,
                0.0f, &deepCut);
            path.from = static_cast<u32>(a);
            path.to = static_cast<u32>(b);
            logDeepCut(path, deepCut);
            routed[link] = std::move(path);
            found[link] = 1;
        }, 1);
        for (size_t link = 0; link < links.size(); ++link) {
            if (found[link]) {
                out.push_back(std::move(routed[link]));
            }
        }
    } else {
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
        Crowd crowd;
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
            for (u32 attempt = 0; attempt <= Crowd::kTries; ++attempt) {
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
    }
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
    const Walker walker { gradeMax, kFootOverGrade, kFootTurnCost,
                          params.routeGradeBaseline,
                          params.sentierSteepMax, params.sentierCutMax };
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
    Crowd crowd;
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
        for (u32 attempt = 0; attempt <= Crowd::kTries; ++attempt) {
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

void surveyPathCountry(vector<MapPath>& paths, const GroundRead& groundAt) {
    constexpr f32 kBase = 4.0f; // m each way: the grain of the fine ground
    for (MapPath& path : paths) {
        const size_t count = path.points.size();
        path.country.assign(count, 0.0f);
        core::parallelRows(static_cast<u32>(count), [&](u32 i) {
            // A village's terraces and the water make their own ground.
            if (i < path.wet.size() && path.wet[i]) {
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
            const u8 flag = i < path.wet.size() ? path.wet[i] : 0;
            if (flag == 0) {
                ++i;
                continue;
            }
            size_t end = i;
            f32 length = 0.0f;
            while (end + 1 < count && end + 1 < path.wet.size() &&
                   path.wet[end + 1] == flag) {
                length += glm::distance(path.points[end], path.points[end + 1]);
                ++end;
            }
            bool cut = flag == 2; // a village's terraces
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
            const u8 wp = path.wet[k], wq = path.wet[k + 1];
            if ((wp && wq) || wp == 2 || wq == 2 || ((wp || wq) && !steep)) {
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
                                                 kSteepCutMax));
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
                                     deep[i] ? -kSteepCutMax - kBankFoot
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
