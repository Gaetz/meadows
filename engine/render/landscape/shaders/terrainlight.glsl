// The worker-baked terrain light map (TerrainLightMap):
// R = long-range sun visibility (mountains casting past the CSM range),
// G = sky openness (valley floors get less ambient), B = how sunlit the
// ground around is, A = sunlight returned by the terrain rising above
// the horizon. Texture unit 7,
// bound by the scene as its own group; uTerrainLightInfo.w = strength
// (0 = feature off, the exterior stays byte-identical).

layout(binding = 7) uniform sampler2D uTerrainLight;

// x = sun multiplier, y = ambient multiplier at this world position;
// z, w = skyAmbient()'s groundLit and slopeReturn (common.glsl): the
// map's B and A when the baked sun bounce is on (uSkyAmbientX.w), else
// a flat ground as sunlit as this very point.
vec4 terrainLight(vec3 worldPos) {
    float flatLit = uSkyBounce.w;
    float strength = uTerrainLightInfo.w;
    if (strength <= 0.001) {
        return vec4(1.0, 1.0, flatLit, 0.0);
    }
    vec2 uv = (worldPos.xz - uTerrainLightInfo.xy) * uTerrainLightInfo.z +
              0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return vec4(1.0, 1.0, flatLit, 0.0);
    }
    vec4 baked = texture(uTerrainLight, uv);
    // Sun: full occlusion allowed (a mountain IS night). Sky openness:
    // gentle — ambient never goes fully black in a valley.
    float sunMul = mix(1.0, baked.r, strength);
    float skyMul = mix(1.0, 0.45 + 0.55 * baked.g, strength);
    float useBaked = uSkyAmbientX.w * strength;
    return vec4(sunMul, skyMul, mix(flatLit * sunMul, baked.b, useBaked),
                baked.a * useBaked * uSkyAmbientY.w);
}

vec2 terrainLightFactors(vec3 worldPos) {
    return terrainLight(worldPos).xy;
}

// The sky's ambient on a surface of normal `n` under the terrain light
// `tl` (terrainLight()): the ground and slope returns (z, w) dim with
// the cloud shadow like the sun that feeds them, the sky openness (y)
// scales the whole. `cloudVis` = cloudShadowFactor(), 1 where the
// surface does not receive cloud shadows.
vec3 surfaceSkyAmbient(vec3 n, vec4 tl, float cloudVis) {
    return skyAmbient(n, tl.z * cloudVis, tl.w * cloudVis) * tl.y;
}
