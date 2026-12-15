// screenGiAmbient(): the includer declares `uScreenGi` at its own unit
// (screengi.glsl: 14; tree.frag: 3, where 14 is the bark's normal map).
// The unit stays a literal at the declaration: the binding parser reads
// no macro.
// `ambient` with the screen-space occlusion applied and the bounced
// light added; the caller multiplies by the albedo.
vec3 screenGiAmbient(vec3 worldPos, vec3 ambient) {
    if (uScreenGiInfo.x < 0.5) {
        return ambient;
    }
    vec4 clip = uScreenGiViewProj * vec4(worldPos, 1.0);
    if (clip.w <= 0.0) {
        return ambient;
    }
    vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return ambient;
    }
    vec4 gi = texture(uScreenGi, uv);
    return ambient * mix(1.0, gi.a, uScreenGiInfo.y) +
           gi.rgb * uScreenGiInfo.z;
}
