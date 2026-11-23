#include "engine/terrain/generation/Settlements.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/GridOps.hpp"

namespace render::terraingen {

namespace {

// The village's form, hand-tuned: the footprint is an ellipse wider
// across its axis; past it the cut fades into the natural ground over
// the skirt; a bank between two terraces is a wall a few meters thick,
// its ramp a path at ~22 %.
constexpr f32 kAspect = 1.2f;
constexpr f32 kSkirt = 1.3f;
constexpr f32 kBank = 6.0f;
constexpr f32 kRampHalf = 5.0f;
constexpr f32 kRampGrade = 0.22f;
constexpr f32 kWarp = 14.0f;
constexpr f32 kWarpWavelength = 110.0f;
constexpr f32 kRadiusMin = 70.0f;
constexpr f32 kRadiusMax = 95.0f;
// A stair's rise between two terraces, and the slope under which the
// ground is level enough to carry a mound instead.
constexpr f32 kStepMinLow = 8.0f; // the least rise, drawn per village
constexpr f32 kStepMinHigh = 12.0f;
constexpr f32 kStepMax = 15.0f;
constexpr f32 kMoundSlope = 0.07f; // ~4 degrees
constexpr f32 kSurveyTexel = 16.0f;
constexpr u32 kSaltVillage = 0x51be0001u;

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
    const f32 ct = std::cos(v.theta);
    const f32 st = std::sin(v.theta);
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
    l.n = std::hypot(l.u / v.radius, l.v / (kAspect * v.radius));
    return l;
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
// cover (cut = fill), or a mound on level ground. False when the cut
// would move a point of the footprint by more than `cutMax`. `levels`
// is the stair's (a mound always has three).
bool fitVillage(const GridSpec& window, const vector<f32>& ground, f32 cutMax,
                u32 levels, Village& v) {
    // The plane through the footprint: least squares on (dx, dz).
    f64 sxx = 0.0, szz = 0.0, sxz = 0.0, sxh = 0.0, szh = 0.0, sh = 0.0;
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
        ++count;
    });
    if (count < 16) {
        return false;
    }
    const f64 det = sxx * szz - sxz * sxz;
    const f64 mean = sh / count;
    const f64 gx = det > 1.0 ? (sxh * szz - szh * sxz) / det : 0.0;
    const f64 gz = det > 1.0 ? (szh * sxx - sxh * sxz) / det : 0.0;
    const f32 slope = static_cast<f32>(std::hypot(gx, gz));
    v.mound = slope < kMoundSlope;
    if (v.mound) {
        v.theta = roll01(v.hash, 1) * core::kTau;
        v.levels = 3;
        const f32 rise = glm::mix(7.0f, 10.0f, roll01(v.hash, 2));
        for (u32 k = 0; k < 3; ++k) {
            v.level[k] = static_cast<f32>(mean) + rise * static_cast<f32>(k);
        }
    } else {
        v.theta = static_cast<f32>(std::atan2(gz, gx));
        v.levels = levels;
        const f32 stepMin =
            glm::mix(kStepMinLow, kStepMinHigh, roll01(v.hash, 3));
        // Each terrace at the mean ground it covers, the rises held
        // between a step one climbs and a wall one does not, the whole
        // stair then re-centred on the footprint's mean ground.
        f64 sum[3] = {};
        u32 cells[3] = {};
        forEach([&](f32 dx, f32 dz, f32 h) {
            const i32 t = villageTerraceAt(v, v.x + dx, v.z + dz);
            if (t >= 0) {
                sum[t] += h;
                ++cells[t];
            }
        });
        f32 natural[3] = {};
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
                         glm::clamp(natural[k] - natural[k - 1], stepMin, kStepMax);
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

f32 villageGroundAt(const Village& village, f32 x, f32 z, f32& weight) {
    const Local l = localOf(village, x, z);
    weight = 1.0f - ss(1.0f, kSkirt, l.n);
    f32 h = village.level[0];
    for (u32 k = 1; k < village.levels; ++k) {
        const f32 rise = village.level[k] - village.level[k - 1];
        f32 edge, across;
        if (village.mound) {
            // Rings: the bank stands at n = 1 - k / levels, its ramp at
            // a hashed bearing.
            const f32 ring =
                1.0f - static_cast<f32>(k) / static_cast<f32>(village.levels);
            edge = (ring - l.n) * village.radius;
            const f32 bearing = roll01(village.hash, 20 + k) * core::kTau;
            f32 turn = std::abs(std::atan2(l.v, l.u) - bearing);
            turn = glm::min(turn, core::kTau - turn);
            across = turn * glm::max(l.n, 0.05f) * village.radius;
        } else {
            // A stair: the bank stands at u = -R + k * 2R / levels, its
            // ramp at a hashed place across the axis.
            edge = l.u - (-village.radius +
                          static_cast<f32>(k) * 2.0f * village.radius /
                              static_cast<f32>(village.levels));
            across = std::abs(l.v - glm::mix(-0.5f, 0.5f,
                                             roll01(village.hash, 20 + k)) *
                                        village.radius);
        }
        const f32 ramp = 1.0f - ss(kRampHalf, kRampHalf + 4.0f, across);
        const f32 half =
            0.5f * glm::mix(kBank, glm::max(rise / kRampGrade, kBank), ramp);
        h += rise * ss(-half, half, edge);
    }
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

vector<Village> placeVillages(const GridSpec& window, const vector<f32>& ground,
                              const HydrologyResult& hydro, f32 seaLevel,
                              f32 minX, f32 minZ, f32 size,
                              const FinalizeParams& params, u32 seed) {
    vector<Village> out;
    if (params.villageSpacing <= 0.0f || window.n < 8) {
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
                    if (std::hypot(gx(static_cast<u32>(c)) - p.x,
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
            slope[i] = std::atan(std::sqrt(hx * hx + hz * hz) / (2.0f * step)) *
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
    vector<Candidate> candidates;
    const f32 inset = kSkirt * kAspect * kRadiusMax + 32.0f;
    for (u32 r = 0; r < n; r += 2) {
        for (u32 c = 0; c < n; c += 2) {
            const f32 x = gx(c);
            const f32 z = gz(r);
            if (x < minX + inset || x > minX + size - inset || z < minZ + inset ||
                z > minZ + size - inset) {
                continue;
            }
            const u32 hash = core::hashU32(
                seed ^ kSaltVillage ^
                core::hashU32(static_cast<u32>(static_cast<i32>(std::lround(x))) ^
                              (static_cast<u32>(static_cast<i32>(std::lround(z))) *
                               0x85ebca6bu)));
            const f32 radius = glm::mix(kRadiusMin, kRadiusMax, roll01(hash, 0));
            const u32 half = static_cast<u32>(std::ceil(kAspect * radius / step)) + 1;
            if (r < half || c < half || r + half + 1 > n || c + half + 1 > n) {
                continue;
            }
            const u32 r0 = r - half, c0 = c - half, r1 = r + half + 1, c1 = c + half + 1;
            if (wetSat.sum(r0, c0, r1, c1) > 0.0) {
                continue;
            }
            const f32 mean = static_cast<f32>(
                slopeSat.sum(r0, c0, r1, c1) /
                (static_cast<f64>(r1 - r0) * (c1 - c0)));
            const size_t i = static_cast<size_t>(r) * n + c;
            const f32 toWater = glm::max(dWet[i] - kAspect * radius, 0.0f);
            if (mean > params.villageSlopeMax ||
                toWater > params.villageWaterReach) {
                continue;
            }
            const f32 water = (1.0f - toWater / params.villageWaterReach) *
                              (dMajor[i] <= dWet[i] + 64.0f ? 1.0f : 0.7f);
            candidates.push_back(
                { 0.5f * (1.0f - mean / params.villageSlopeMax) + 0.5f * water, r,
                  c, radius, hash });
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) {
                  return a.score > b.score ||
                         (a.score == b.score &&
                          (a.row < b.row || (a.row == b.row && a.col < b.col)));
              });
    u32 refused = 0;
    for (const Candidate& cand : candidates) {
        Village v;
        v.x = gx(cand.col);
        v.z = gz(cand.row);
        v.radius = cand.radius;
        v.hash = cand.hash;
        bool free = true;
        for (const Village& other : out) {
            if (std::hypot(other.x - v.x, other.z - v.z) < params.villageSpacing) {
                free = false;
                break;
            }
        }
        if (!free) {
            continue;
        }
        // Three levels where the hash asks and the ground allows, two
        // otherwise.
        const bool three = roll01(v.hash, 4) < 0.6f;
        if (!(three && fitVillage(window, ground, params.villageCutMax, 3, v)) &&
            !fitVillage(window, ground, params.villageCutMax, 2, v)) {
            ++refused;
            continue;
        }
        out.push_back(v);
    }
    LOG_INFO("villages: {} placed out of {} candidate positions ({} fits "
             "refused: a cut over {:.0f} m)",
             out.size(), candidates.size(), refused, params.villageCutMax);
    return out;
}

} // namespace render::terraingen
