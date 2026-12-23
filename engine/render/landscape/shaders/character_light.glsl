// How a character's surfaces answer the light they receive: skin, hair and
// eyes (docs/PERSONNAGES.md, "Skin and hair shading"). One fragment shader,
// no extra pass: what skin scatters is folded into its diffuse term, the
// way pre-integrated skin shading does it, rather than blurred on screen.
// Written from the published techniques — Penner (pre-integrated skin),
// Barré-Brisebois & Bouchard (back-lit translucency), Scheuermann after
// Kajiya & Kay (two shifted hair highlights), Schüler (a tangent frame from
// screen derivatives). Requires common.glsl.

// Light scattered under the skin leaks past the terminator, red furthest:
// each channel wraps the diffuse by its own reach, and the reach grows
// with the curvature (a nose scatters across itself, a forehead does not).
// `curvature` in [0, 1], baked per vertex.
vec3 skinDiffuse(float ndl, float curvature) {
    // Reach of the three channels at full curvature; hand-tuned.
    vec3 reach = vec3(0.34, 0.15, 0.08) * mix(0.3, 1.0, curvature);
    return clamp((vec3(ndl) + reach) / (1.0 + reach), 0.0, 1.0);
}

float ggx(float ndh, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float d = ndh * ndh * (a2 - 1.0) + 1.0;
    return a2 / (3.14159265 * d * d);
}

// Specular of a dielectric under one light: a GGX lobe, Schlick's Fresnel,
// a visibility term that keeps grazing angles from blowing up.
float specularLobe(vec3 n, vec3 v, vec3 l, float roughness, float f0) {
    vec3 h = normalize(l + v);
    float ndl = max(dot(n, l), 0.0);
    float ndv = max(dot(n, v), 1.0e-3);
    float fresnel = f0 + (1.0 - f0) * pow(1.0 - max(dot(v, h), 0.0), 5.0);
    float visibility = 0.25 / (ndl * (1.0 - roughness) + roughness) /
                       (ndv * (1.0 - roughness) + roughness);
    return ggx(max(dot(n, h), 0.0), roughness) * fresnel * visibility * ndl;
}

// Skin has two layers of gloss: the broad sheen of the skin itself and the
// tight highlight of the oil on it. Creases (high curvature) lose both.
float skinSpecular(vec3 n, vec3 v, vec3 l, float curvature) {
    float broad = specularLobe(n, v, l, 0.52, 0.028);
    float oily = specularLobe(n, v, l, 0.30, 0.028);
    return mix(broad, oily, 0.2) * (1.0 - 0.6 * curvature);
}

// Light through the thin parts — an ear, a nostril, the web of a hand —
// seen against the sun. Thin is where the surface curves hard.
vec3 skinTransmission(vec3 n, vec3 v, vec3 l, float curvature) {
    float through = pow(clamp(dot(v, -normalize(l + n * 0.35)), 0.0, 1.0), 5.0);
    return vec3(1.0, 0.22, 0.10) * through * curvature * curvature * 0.45;
}

// The direction the strands run in, from how the UVs lie on the surface:
// a hair card paints its strands along the texture's V axis.
vec3 strandDirection(vec3 n, vec3 worldPos, vec2 uv) {
    vec3 dpx = dFdx(worldPos);
    vec3 dpy = dFdy(worldPos);
    vec2 dux = dFdx(uv);
    vec2 duy = dFdy(uv);
    vec3 along = cross(dpy, n) * dux.y + cross(n, dpx) * duy.y;
    float len2 = dot(along, along);
    if (len2 < 1.0e-12) {
        return normalize(cross(n, vec3(0.0, 1.0, 0.0)) + vec3(1.0e-4));
    }
    along *= inversesqrt(len2);
    // Laid back in the surface: a card bends, its derivatives do not.
    return normalize(along - n * dot(along, n));
}

float strandLobe(vec3 t, vec3 h, float exponent) {
    float th = dot(t, h);
    return smoothstep(-1.0, 0.0, th) * pow(sqrt(max(1.0 - th * th, 0.0)), exponent);
}

// Hair shines in two streaks across the strands: the light's own, toward
// the tips, and a wider one in the hair's colour, toward the roots.
// `grain` (the texture's own streaks, about 0.5) breaks both up strand by
// strand.
vec3 hairSpecular(vec3 n, vec3 t, vec3 v, vec3 l, vec3 hairColour,
                  float grain) {
    vec3 h = normalize(l + v);
    float jitter = (grain - 0.5) * 0.30;
    vec3 tipward = normalize(t + n * (-0.08 + jitter));
    vec3 rootward = normalize(t + n * (0.14 + jitter));
    float light = strandLobe(tipward, h, 140.0);
    float coloured = strandLobe(rootward, h, 40.0) * (0.4 + grain);
    // Lit side only, eased so the streak does not snap off at the terminator.
    float lit = clamp(dot(n, l) * 2.0 + 0.5, 0.0, 1.0);
    return (vec3(0.09) * light + sqrt(hairColour) * 0.22 * coloured) * lit;
}

// A head of hair is a volume the light sinks into: softer than Lambert.
float hairDiffuse(float ndl) {
    return clamp((ndl + 0.4) / 1.4, 0.0, 1.0);
}
