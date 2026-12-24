#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

namespace render {

// The clear sky as air scatters it (docs/RENDERING.md §3.6): Rayleigh
// (the blue, the red of a low sun), haze (the glow around the sun), ozone (the
// blue of dusk), and the light scattered more than once, after Hillaire
// ("A Scalable and Production Ready Sky and Atmosphere Rendering Technique",
// 2020). Computed on the CPU into a small table the shaders interpolate, so
// the dome, the fog, the ambient and the reflections read ONE sky, from C++
// and GLSL alike, without a texture to bind everywhere.
//
// Everything here is per unit of the sun's irradiance above the air; the
// caller sets the level (SkySystem).
struct ScatteredSky {
    // Heights above the horizon: row i is at sin(elevation) = (i / 11)².
    static constexpr u32 kRows = 12;
    // The radiance of a row is c0 + c1 a + c2 a², a = the cosine of the angle
    // between the ray's azimuth and the sun's (rgb; w free).
    Vec4 table[kRows * 3] {};
    // The haze's light, to be multiplied by hazePhase().
    Vec4 haze[kRows] {};

    // The dome's colour along `dir` (a ray below the horizon takes the
    // horizon's), without the sun's disc — skyGradient() in sky.glsl does the
    // same from the same table.
    Vec3 radiance(const Vec3& dir, const Vec3& sunDirection) const;
};

namespace atmosphere {

// Scattering coefficients of clear air at sea level (1/m).
inline constexpr f32 kRayleigh[3] = { 5.802e-6f, 13.558e-6f, 33.1e-6f };

// The share of its light a sun at sin(elevation) = `sunUp` keeps on its way
// down to the ground, zero once it is set.
Vec3 sunTransmittance(f32 sunUp);
// The sky under it.
ScatteredSky scatter(f32 sunUp);
// How much of the haze's light goes at that angle from the sun's own way.
f32 hazePhase(f32 cosAngle);

} // namespace atmosphere

} // namespace render
