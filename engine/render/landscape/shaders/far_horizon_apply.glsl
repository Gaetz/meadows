// farReliefLight(): the includer declares `uFarHorizon` (sampler2DArray)
// at its own unit — far_horizon.glsl: 8; terrain.frag: 15. A literal at
// the declaration: the binding parser reads no macro.
// The far ring's own relief light (FarTerrain): per vertex of its grid,
// the terrain's horizon in 8 azimuths, baked with the mesh and valid for
// every hour — the long shadow a mountain throws across the next valley,
// kilometres past the terrain light map. One RGBA8 texture of two
// layers (azimuths 0-3, 4-7), one texel per vertex: azimuth k looks
// along (cos, sin)(k * 45 deg) in (x, z), value = sqrt(tan(elevation) /
// 2).
// x = sun visibility, y = ambient multiplier (sky openness).
// `info`: xy = the grid's origin vertex (m), z = 1 / cell (0 = off),
// w = 1 / vertices per side.
vec2 farReliefLight(vec3 worldPos, vec4 info) {
    if (info.z <= 0.0) {
        return vec2(1.0);
    }
    vec2 uv = ((worldPos.xz - info.xy) * info.z + 0.5) * info.w;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return vec2(1.0);
    }
    vec4 a = texture(uFarHorizon, vec3(uv, 0.0));
    vec4 b = texture(uFarHorizon, vec3(uv, 1.0));
    a *= a * 2.0; // -> tan(elevation)
    b *= b * 2.0;
    float rise[8] = float[8](a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w);
    float visible = 1.0;
    float flat_ = length(uSunDirection.xz);
    if (flat_ > 1.0e-4) {
        float sector =
            atan(uSunDirection.z, uSunDirection.x) * (8.0 / 6.2831853);
        sector = sector < 0.0 ? sector + 8.0 : sector;
        int first = int(floor(sector)) & 7;
        float horizon =
            mix(rise[first], rise[(first + 1) & 7], fract(sector));
        // hand-tuned softness: the grid is coarse, the edge is a
        // penumbra tens of metres wide.
        visible = smoothstep(horizon - 0.04, horizon + 0.04,
                             uSunDirection.y / flat_);
    }
    float hidden = 0.0;
    for (int i = 0; i < 8; ++i) {
        hidden += rise[i] * inversesqrt(1.0 + rise[i] * rise[i]); // sin
    }
    // As the terrain light map: ambient never goes black in a valley.
    return vec2(visible, 0.45 + 0.55 * (1.0 - hidden * 0.125));
}
