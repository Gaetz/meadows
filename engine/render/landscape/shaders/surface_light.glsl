// Lighting terms shared by the placed surfaces (mesh, skinned,
// building). Requires common.glsl and stylized.glsl.

// Rain wets everything outside (the interior flag uVegInfo.y gates it):
// the albedo's multiplier.
float rainWetness() {
    return mix(1.0, 0.75,
               clamp(uStormInfo.y, 0.0, 1.0) * (1.0 - uVegInfo.y));
}

// Interior hemispheric ambient (uVegInfo.y = 1 indoors): a dead-flat
// ambient is the first cause of an ugly interior — floors catch the
// bright cool top light, ceilings the warm dark floor bounce, walls sit
// between. Outdoors the ambient is returned as is.
vec3 interiorAmbient(vec3 ambient, vec3 n) {
    if (uVegInfo.y > 0.5) {
        float up = n.y * 0.5 + 0.5;
        ambient *= mix(vec3(0.50, 0.42, 0.36), vec3(1.35, 1.30, 1.22), up);
    }
    return ambient;
}

// Stylized specular band (uStylizedSpecInfo: x = strength,
// y = threshold, z = exponent) — the cel highlight; the stepped
// `diffuse` gates it to the lit side, uAmbientColor.w keeps Classic
// untouched.
float stylizedSpecBand(vec3 n, vec3 worldPos, float diffuse) {
    vec3 viewDir = normalize(uCameraPos.xyz - worldPos);
    vec3 halfDir = normalize(uSunDirection.xyz + viewDir);
    return stylizedSpec(pow(max(dot(n, halfDir), 0.0), uStylizedSpecInfo.z),
                        uStylizedSpecInfo.y) *
           uStylizedSpecInfo.x * diffuse * uAmbientColor.w;
}
