// Local exposure (render::LocalExposure, docs/RENDERING.md §3.7): what the
// eye does looking from a bright sky down to the shade under trees. The broad
// brightness of a place is drawn toward the middle, the detail over it is
// kept whole: neither the sky burns nor the wood goes black, and nothing
// turns grey. Requires common.glsl.
const int kGridWidth = 32;
const int kGridHeight = 18;
const int kGridDepth = 16;
const float kDarkest = -9.0; // stops, log2 of the exposed luminance
const float kStops = 14.0;

float exposedStops(vec3 c) {
    return log2(max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1.0e-4));
}

float brightnessLevel(vec3 c) {
    return clamp((exposedStops(c) - kDarkest) / kStops, 0.0, 1.0);
}

#ifdef LOCAL_EXPOSURE_GRID
// `c` as the eye would take it in at `uv`.
vec3 locallyExposed(vec3 c, vec2 uv) {
    if (uLocalExposureInfo.w < 0.5) {
        return c;
    }
    float level = brightnessLevel(c);
    vec2 cell = textureLod(LOCAL_EXPOSURE_GRID, vec3(uv, level), 0.0).xy;
    if (cell.y < 1.0e-5) {
        return c;
    }
    float own = level * kStops + kDarkest;
    float broad = cell.x / cell.y * kStops + kDarkest;
    const float kMiddle = -2.47; // the grey the auto-exposure aims at
    float off = broad - kMiddle;
    // Never by more than a stop and a half: night stays night, a cave a cave.
    float drawn = off > 0.0 ? -min(off * uLocalExposureInfo.y, 1.5)
                            : min(-off * uLocalExposureInfo.x, 1.5);
    return c * exp2(drawn + (own - broad) * (uLocalExposureInfo.z - 1.0));
}
#endif
