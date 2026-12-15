#pragma once

#include "engine/core/Defines.hpp"
#include "engine/render/landscape/SkySystem.hpp"

namespace render {

// The ambient term as a function of the surface normal, derived from the
// sky the dome paints (docs/RENDERING.md §3.4). A surface evaluates
//     constant + x * n.x + y * n.y + z * n.z      (clamped at zero)
// plus `sunBounce * ((0.5 - 0.5 * n.y) * groundLit + slopeReturn)`:
// the sunlight the ground under the lower hemisphere sends back
// (`groundLit` = how sunlit that ground is, `flatGroundLit` for an open
// sunlit plain) and the one returned by terrain above the horizon.
//
// The linear part is the sky's radiance, clouds included, convolved with
// the cosine lobe (first-order spherical harmonics). Its ENERGY is
// anchored on `SkyState::ambientColor`: with `skyEnergy` 0 a surface
// facing straight up receives exactly that luminance — the weather and
// the hour keep their hand on the ambient level, the sky only decides how
// it is spread over the directions and what colour it has. `skyEnergy`
// then raises the level toward what the painted sky would really send
// (never below the authored one: nights stay readable).
struct SkyAmbient {
    Vec3 constant { 0.0f };
    Vec3 x { 0.0f };
    Vec3 y { 0.0f };
    Vec3 z { 0.0f };
    // Sunlight returned by fully lit ground (sun at the normal), as seen
    // by a surface facing straight down. Kept apart because the receiver
    // scales it by how sunlit its surroundings are.
    Vec3 sunBounce { 0.0f };
    // `groundLit` of a flat plain in full sun: the sun's elevation sine.
    f32 flatGroundLit { 0.0f };

    // The ambient a normal receives.
    Vec3 evaluate(const Vec3& normal, f32 groundLit,
                  f32 slopeReturn = 0.0f) const;
};

struct SkyAmbientParams {
    // The low cloud layer's coverage [0, 1]: clouds replace the sky's
    // colour by their own, more of them toward the horizon.
    f32 cloudCoverage { 0.0f };
    // 0 = keep the hue of SkyState::ambientColor in every direction (only
    // the brightness varies), 1 = the sky's own colours.
    f32 skyTint { 0.5f };
    // 0 = the authored ambient level, 1 = the level of the painted sky
    // where that is brighter.
    f32 skyEnergy { 0.0f };
    // The weather's ambient multiplier, applied to the sky's own level
    // (the authored colour already carries it).
    f32 weatherLevel { 1.0f };
    // What the ground returns of the light it receives (albedo x strength).
    Vec3 groundBounce { 0.13f, 0.12f, 0.08f };
};

// Pure function of the sky state — headless-testable.
SkyAmbient evaluateSkyAmbient(const SkySystem::SkyState& sky,
                              const SkyAmbientParams& params);

} // namespace render
