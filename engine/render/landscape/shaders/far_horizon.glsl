// The far rings' relief light at unit 8 (far_horizon_apply.glsl).
layout(binding = 8) uniform sampler2DArray uFarHorizon;
#include "far_horizon_apply.glsl"

// The terrain light of a far-ring surface (requires terrainlight.glsl):
// the near light map where it reaches (neutral past it), clamped by the
// ring's own baked horizons, which carry the relief beyond.
vec4 farRingLight(vec3 worldPos, vec4 info) {
    vec4 tl = terrainLight(worldPos);
    tl.xy = min(tl.xy, farReliefLight(worldPos, info));
    return tl;
}
