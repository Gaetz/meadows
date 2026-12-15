// Per-frame constants shared by every landscape shader: the FrameUbo block
// (render::FrameUniforms) and the CPU <-> GLSL constants, both generated from
// engine/render/landscape/FrameLanes.hpp into frame_ubo.glsl — edit the table,
// never the generated file.
#include "frame_ubo.glsl"

// The ambient a surface of normal `n` receives from the sky and from the
// ground's return (render::SkyAmbient, docs/RENDERING.md §3.4).
// `groundLit` = how sunlit the ground around is (uSkyBounce.w for a flat
// plain in full sun; terrainLight() in terrainlight.glsl knows better),
// `slopeReturn` = sunlight sent back by terrain above the horizon. With
// uSkyAmbient0.w = 0 this is uAmbientColor, byte-identical.
vec3 skyAmbient(vec3 n, float groundLit, float slopeReturn) {
    if (uSkyAmbient0.w <= 0.0) {
        return uAmbientColor.rgb;
    }
    vec3 fromSky = max(uSkyAmbient0.rgb + uSkyAmbientX.rgb * n.x +
                           uSkyAmbientY.rgb * n.y + uSkyAmbientZ.rgb * n.z,
                       vec3(0.0));
    vec3 bounce =
        uSkyBounce.rgb * ((0.5 - 0.5 * n.y) * groundLit + slopeReturn);
    return mix(uAmbientColor.rgb, fromSky + bounce, uSkyAmbient0.w);
}
