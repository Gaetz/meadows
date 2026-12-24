#include "engine/render/landscape/Atmosphere.hpp"

#include <cmath>
#include <memory>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

namespace render {

namespace {

// Kilometres, and per kilometre.
constexpr f32 kGround = 6360.0f;
constexpr f32 kTop = 6460.0f;
constexpr f32 kEye = 0.5f; // height the sky is seen from
const Vec3 kRayleighKm { atmosphere::kRayleigh[0] * 1000.0f,
                         atmosphere::kRayleigh[1] * 1000.0f,
                         atmosphere::kRayleigh[2] * 1000.0f };
constexpr f32 kHazeScatter = 3.996e-3f;
constexpr f32 kHazeExtinction = 4.44e-3f;
const Vec3 kOzone { 0.650e-3f, 1.881e-3f, 0.085e-3f };
constexpr f32 kGroundAlbedo = 0.3f;

struct Air {
    Vec3 rayleigh; // scattering
    f32 haze;      // scattering
    Vec3 extinction;
};

Air airAt(f32 height) {
    const f32 thin = std::exp(-height / 8.0f);
    const f32 dust = std::exp(-height / 1.2f);
    const f32 ozone =
        glm::max(0.0f, 1.0f - std::abs(height - 25.0f) / 15.0f);
    Air air;
    air.rayleigh = kRayleighKm * thin;
    air.haze = kHazeScatter * dust;
    air.extinction =
        air.rayleigh + Vec3 { kHazeExtinction * dust } + kOzone * ozone;
    return air;
}

// Along a ray from radius `r` whose zenith angle has cosine `mu`: the
// distance to a sphere of radius `to`, negative when it is missed.
f32 distanceTo(f32 r, f32 mu, f32 to, bool nearSide) {
    const f32 disc = r * r * (mu * mu - 1.0f) + to * to;
    if (disc < 0.0f) {
        return -1.0f;
    }
    return -r * mu + (nearSide ? -std::sqrt(disc) : std::sqrt(disc));
}

f32 radiusAlong(f32 r, f32 mu, f32 t) {
    return std::sqrt(r * r + t * t + 2.0f * r * mu * t);
}

Vec3 marchTransmittance(f32 height, f32 mu) {
    const f32 r = kGround + height;
    const f32 length = distanceTo(r, mu, kTop, false);
    constexpr i32 kSteps = 40;
    Vec3 depth { 0.0f };
    const f32 step = length / kSteps;
    for (i32 i = 0; i < kSteps; ++i) {
        const f32 at = radiusAlong(r, mu, (static_cast<f32>(i) + 0.5f) * step);
        depth += airAt(glm::max(at - kGround, 0.0f)).extinction * step;
    }
    return glm::exp(-depth);
}

// What the sun's light has left at a height, and what comes back to it from
// the whole sky after more than one scattering. Built once: neither depends on
// the day.
struct Tables {
    static constexpr i32 kHeights = 32;
    static constexpr i32 kAngles = 64;
    static constexpr i32 kManyHeights = 8;
    static constexpr i32 kManyAngles = 32;
    Vec3 transmittance[kHeights][kAngles];
    Vec3 many[kManyHeights][kManyAngles];

    // Angles crowd around the horizon, heights near the ground.
    static f32 heightOf(f32 share) { return 100.0f * share * share; }
    static f32 muOf(f32 share) {
        const f32 x = share * 2.0f - 1.0f;
        return x * std::abs(x);
    }
    static f32 shareOfHeight(f32 height) {
        return std::sqrt(glm::clamp(height / 100.0f, 0.0f, 1.0f));
    }
    static f32 shareOfMu(f32 mu) {
        return (mu < 0.0f ? -std::sqrt(-mu) : std::sqrt(mu)) * 0.5f + 0.5f;
    }

    template <i32 H, i32 A>
    static Vec3 sample(const Vec3 (&values)[H][A], f32 height, f32 mu) {
        const f32 h = shareOfHeight(height) * (H - 1);
        const f32 a = shareOfMu(glm::clamp(mu, -1.0f, 1.0f)) * (A - 1);
        const i32 h0 = glm::min(static_cast<i32>(h), H - 2);
        const i32 a0 = glm::min(static_cast<i32>(a), A - 2);
        const f32 fh = h - static_cast<f32>(h0);
        const f32 fa = a - static_cast<f32>(a0);
        return glm::mix(glm::mix(values[h0][a0], values[h0][a0 + 1], fa),
                        glm::mix(values[h0 + 1][a0], values[h0 + 1][a0 + 1], fa),
                        fh);
    }

    // The sun seen from there: its light, cut softly by the ground's edge.
    Vec3 sunAt(f32 height, f32 mu) const {
        const f32 r = kGround + height;
        const f32 dip = kGround / r;
        const f32 horizon = -std::sqrt(glm::max(1.0f - dip * dip, 0.0f));
        const f32 seen = glm::smoothstep(horizon - 0.008f, horizon + 0.008f,
                                         mu);
        return sample(transmittance, height, glm::max(mu, horizon)) * seen;
    }

    Tables() {
        for (i32 h = 0; h < kHeights; ++h) {
            for (i32 a = 0; a < kAngles; ++a) {
                const f32 height = heightOf(static_cast<f32>(h) /
                                            (kHeights - 1));
                transmittance[h][a] = marchTransmittance(
                    glm::min(height, 99.9f),
                    muOf(static_cast<f32>(a) / (kAngles - 1)));
            }
        }
        for (i32 h = 0; h < kManyHeights; ++h) {
            for (i32 a = 0; a < kManyAngles; ++a) {
                many[h][a] = manyBounces(
                    glm::clamp(heightOf(static_cast<f32>(h) /
                                        (kManyHeights - 1)),
                               0.01f, 99.0f),
                    muOf(static_cast<f32>(a) / (kManyAngles - 1)));
            }
        }
    }

    // Hillaire §5.5: the second scattering gathered from every side, then the
    // endless series of the next ones as a geometric sum.
    Vec3 manyBounces(f32 height, f32 sunMu) const {
        const f32 r = kGround + height;
        const Vec3 sun { std::sqrt(glm::max(1.0f - sunMu * sunMu, 0.0f)),
                         sunMu, 0.0f };
        constexpr i32 kDirections = 64;
        constexpr i32 kSteps = 20;
        Vec3 second { 0.0f };
        Vec3 returned { 0.0f };
        for (i32 i = 0; i < kDirections; ++i) {
            const f32 up = 1.0f - 2.0f * (static_cast<f32>(i) + 0.5f) /
                                      kDirections;
            const f32 turn = 2.39996323f * static_cast<f32>(i);
            const f32 flat = std::sqrt(1.0f - up * up);
            const Vec3 dir { flat * std::cos(turn), up, flat * std::sin(turn) };
            const f32 toGround = distanceTo(r, up, kGround, true);
            const bool hits = toGround > 0.0f && up < 0.0f;
            const f32 length =
                hits ? toGround : distanceTo(r, up, kTop, false);
            const f32 step = length / kSteps;
            Vec3 through { 1.0f };
            for (i32 s = 0; s < kSteps; ++s) {
                const f32 t = (static_cast<f32>(s) + 0.5f) * step;
                const Vec3 at = Vec3 { 0.0f, r, 0.0f } + dir * t;
                const f32 radius = glm::length(at);
                const f32 there = glm::clamp(radius - kGround, 0.0f, 99.9f);
                const Air air = airAt(there);
                const Vec3 cut = glm::exp(-air.extinction * step);
                const Vec3 scatter = air.rayleigh + Vec3 { air.haze };
                const Vec3 kept = (Vec3 { 1.0f } - cut) / air.extinction;
                const Vec3 light = sunAt(there, glm::dot(at, sun) / radius);
                second += through * scatter * light * kept *
                          (0.25f / glm::pi<f32>());
                returned += through * scatter * kept;
                through *= cut;
            }
            if (hits) {
                const Vec3 at = Vec3 { 0.0f, r, 0.0f } + dir * length;
                const f32 facing = glm::dot(at, sun) / glm::length(at);
                second += through * sunAt(0.0f, facing) *
                          (glm::max(facing, 0.0f) * kGroundAlbedo /
                           glm::pi<f32>());
            }
        }
        second /= static_cast<f32>(kDirections);
        returned /= static_cast<f32>(kDirections);
        return second / (Vec3 { 1.0f } - returned);
    }
};

const Tables& tables() {
    static const std::unique_ptr<const Tables> built =
        std::make_unique<Tables>();
    return *built;
}

f32 rowHeight(u32 row) {
    const f32 x = static_cast<f32>(row) / (ScatteredSky::kRows - 1);
    return x * x;
}

} // namespace

namespace atmosphere {

f32 hazePhase(f32 cosAngle) {
    constexpr f32 g = 0.76f;
    constexpr f32 scale = 3.0f / (8.0f * glm::pi<f32>()) * (1.0f - g * g) /
                          (2.0f + g * g);
    return scale * (1.0f + cosAngle * cosAngle) /
           std::pow(1.0f + g * g - 2.0f * g * cosAngle, 1.5f);
}

Vec3 sunTransmittance(f32 sunUp) { return tables().sunAt(kEye, sunUp); }

ScatteredSky scatter(f32 sunUp) {
    const Tables& known = tables();
    const Vec3 sun { std::sqrt(glm::max(1.0f - sunUp * sunUp, 0.0f)), sunUp,
                     0.0f };
    ScatteredSky sky;
    for (u32 row = 0; row < ScatteredSky::kRows; ++row) {
        // Just above the edge: a flat ray ends in the ground's own curve.
        const f32 up = glm::max(rowHeight(row), 0.004f);
        const f32 flat = std::sqrt(glm::max(1.0f - up * up, 0.0f));
        const f32 r = kGround + kEye;
        const f32 length = distanceTo(r, up, kTop, false);
        // Facing the sun, across, away from it: three points fix the
        // parabola, and the scattering of the air IS one (its phase is a
        // square of the angle's cosine).
        Vec3 seen[3] { Vec3 { 0.0f }, Vec3 { 0.0f }, Vec3 { 0.0f } };
        Vec3 haze { 0.0f };
        for (i32 side = 0; side < 3; ++side) {
            const f32 a = 1.0f - static_cast<f32>(side);
            const Vec3 dir { flat * a, up,
                             flat * std::sqrt(glm::max(1.0f - a * a, 0.0f)) };
            const f32 cosAngle = glm::dot(dir, sun);
            const f32 phase = 3.0f / (16.0f * glm::pi<f32>()) *
                              (1.0f + cosAngle * cosAngle);
            constexpr i32 kSteps = 28;
            Vec3 through { 1.0f };
            f32 before = 0.0f;
            for (i32 s = 0; s < kSteps; ++s) {
                // Longer steps far away, where the air is thin.
                const f32 share = static_cast<f32>(s + 1) / kSteps;
                const f32 end = length * share * share;
                const f32 step = end - before;
                const Vec3 at =
                    Vec3 { 0.0f, r, 0.0f } + dir * (before + step * 0.5f);
                before = end;
                const f32 radius = glm::length(at);
                const f32 height = glm::clamp(radius - kGround, 0.0f, 99.9f);
                const f32 mu = glm::dot(at, sun) / radius;
                const Air air = airAt(height);
                const Vec3 cut = glm::exp(-air.extinction * step);
                const Vec3 kept =
                    through * (Vec3 { 1.0f } - cut) / air.extinction;
                const Vec3 light = known.sunAt(height, mu);
                seen[side] +=
                    kept * (air.rayleigh * light * phase +
                            (air.rayleigh + Vec3 { air.haze }) *
                                Tables::sample(known.many, height, mu));
                if (side == 0) {
                    haze += kept * air.haze * light;
                }
                through *= cut;
            }
        }
        const Vec3 square = (seen[0] + seen[2]) * 0.5f - seen[1];
        sky.table[row * 3] = Vec4 { seen[1], 0.0f };
        sky.table[row * 3 + 1] = Vec4 { (seen[0] - seen[2]) * 0.5f, 0.0f };
        sky.table[row * 3 + 2] = Vec4 { square, 0.0f };
        sky.haze[row] = Vec4 { haze, 0.0f };
    }
    return sky;
}

} // namespace atmosphere

Vec3 ScatteredSky::radiance(const Vec3& dir, const Vec3& sunDirection) const {
    const f32 row = std::sqrt(glm::clamp(dir.y, 0.0f, 1.0f)) * (kRows - 1);
    const u32 low = glm::min(static_cast<u32>(row), kRows - 2);
    const f32 f = row - static_cast<f32>(low);
    const Vec2 dirFlat { dir.x, dir.z };
    const Vec2 sunFlat { sunDirection.x, sunDirection.z };
    const f32 a = glm::dot(dirFlat, sunFlat) /
                  glm::max(glm::length(dirFlat) * glm::length(sunFlat), 1e-6f);
    const auto rowAt = [&](u32 i) {
        return Vec3 { table[i * 3] } +
               (Vec3 { table[i * 3 + 1] } + Vec3 { table[i * 3 + 2] } * a) * a;
    };
    const Vec3 air = glm::mix(rowAt(low), rowAt(low + 1), f);
    const Vec3 dust = glm::mix(Vec3 { haze[low] }, Vec3 { haze[low + 1] }, f);
    return glm::max(air, Vec3 { 0.0f }) +
           dust * atmosphere::hazePhase(glm::dot(dir, sunDirection));
}

} // namespace render
