// The trodden paths around the camera (TerrainPathMap): r = distance to
// the nearest centre line (0..1 over kPathReach metres), g = the
// path's presence there (0 at an end .. 1 along a run), b = the slope
// of the ground it was cut in, a = the talus under the cliffs. Unit 13, bound
// at slot 10 for the main and mirror passes. The ground deposits the
// path's materials from it and the grass shrinks its blades on it: both
// go through the helpers below, so the painted border and the cleared
// border are the same line.
layout(binding = 13) uniform sampler2D uPathMap;

// x = metres to the nearest centre line, y = the path's presence (0 =
// no path here). Explicit lod: sampled from the grass VERTEX stage too.
vec2 pathAt(vec2 xz) {
    if (uPathMapInfo.w < 1.5) {
        return vec2(1.0e3, 0.0);
    }
    vec2 uv = (xz - uPathMapInfo.xy) * uPathMapInfo.z + 0.5;
    vec2 toEdge = min(uv, 1.0 - uv);
    float inside = min(toEdge.x, toEdge.y);
    if (inside <= 0.0) {
        return vec2(1.0e3, 0.0);
    }
    vec2 t = textureLod(uPathMap, uv, 0.0).rg;
    // The window's rim fades the path out instead of cutting it.
    return vec2(t.r * kPathReach, t.g * smoothstep(0.0, 0.04, inside));
}

// How thick the talus of the masoned cliffs lies here, 0..1, its edge
// frayed (CliffTops::talusAt).
float pathNoise(vec2 p);
float talusAt(vec2 xz) {
    if (uPathMapInfo.w < 0.5) {
        return 0.0;
    }
    vec2 uv = (xz - uPathMapInfo.xy) * uPathMapInfo.z + 0.5;
    vec2 toEdge = min(uv, 1.0 - uv);
    if (min(toEdge.x, toEdge.y) <= 0.0) {
        return 0.0;
    }
    float thick = textureLod(uPathMap, uv, 0.0).a;
    if (thick <= 0.004) {
        return 0.0;
    }
    float fray = 0.6 * pathNoise(xz * 0.7) + 0.4 * pathNoise(xz * 2.3 + 11.0);
    return smoothstep(0.25, 0.75, thick * 1.3 - (fray - 0.35) * 0.7);
}

// The slope the ground's rule reads on a path's bench: the bench is flat
// on any hillside, what lies on it is the hillside's. The slope of the
// ground the path was cut in, fading out past the bench; 0 off it.
// PathField mirrors the constants (kBenchIn, kBenchOut, kCountrySlopeMax).
const float kPathBenchIn = 4.5;
const float kPathBenchOut = 8.0;
const float kPathCountrySlopeMax = 0.6;
float pathBenchSlope(vec2 xz) {
    if (uPathMapInfo.w < 1.5) {
        return 0.0;
    }
    vec2 uv = (xz - uPathMapInfo.xy) * uPathMapInfo.z + 0.5;
    vec2 toEdge = min(uv, 1.0 - uv);
    if (min(toEdge.x, toEdge.y) <= 0.0) {
        return 0.0;
    }
    vec3 t = textureLod(uPathMap, uv, 0.0).rgb;
    return t.b * kPathCountrySlopeMax *
           (1.0 - smoothstep(kPathBenchIn, kPathBenchOut, t.r * kPathReach));
}

float pathHash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

// Value noise in [0, 1], one lattice cell per unit.
float pathNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(pathHash(i), pathHash(i + vec2(1.0, 0.0)), f.x),
               mix(pathHash(i + vec2(0.0, 1.0)), pathHash(i + vec2(1.0)),
                   f.x),
               f.y);
}

// A path is never the same for long: these slow fields (tens of metres)
// change it along its way, scaled by uPathLook2.w. 0.5 = the plain path.
float pathVary(vec2 xz, float scale, float seed) {
    return mix(0.5, pathNoise(xz * scale + seed), min(uPathLook2.w, 1.5));
}

// The bare strip's half width: it swells and pinches along the way, and
// a path narrows as it nears its end.
float pathHalfWidth(vec2 xz, float presence) {
    float along = 0.6 * pathVary(xz, 0.045, 3.0) + 0.4 * pathVary(xz, 0.13, 29.0);
    return uPathLook.x * mix(0.62, 1.38, along) *
           mix(0.45, 1.0, smoothstep(0.0, 1.0, presence));
}

// Stretches where the grass takes the path back: few feet pass there,
// the strip thins to patches of earth in worn grass. Capped under 1 —
// a path may grow faint, it never vanishes.
float pathRegrowth(vec2 xz) {
    float n = 0.7 * pathVary(xz, 0.028, 71.0) + 0.3 * pathVary(xz, 0.21, 113.0);
    return 0.6 * smoothstep(0.6, 0.8, n);
}

// The distance a point reads once the border has wandered: two octaves
// push it in and out by uPathLook2.x metres.
float pathBorderDistance(vec2 xz, float distance) {
    float n = 0.65 * pathNoise(xz * 0.35) + 0.35 * pathNoise(xz * 1.3 + 17.0);
    return distance + (n - 0.5) * 2.0 * uPathLook2.x;
}

// How much of the path exists near an end: it breaks into patches
// before it stops, never a clean cut.
float pathEndGate(vec2 xz, float presence) {
    return smoothstep(0.0, 0.45,
                      presence * 1.5 - pathNoise(xz * 0.8 + 41.0) * 0.55);
}

// The grassy ribbon left between the two wheel tracks, 0..1: broad and
// continuous on some stretches, gone on others.
float pathCentreRibbon(vec2 xz, float distance) {
    float n = pathNoise(xz * 0.9 + 7.0);
    float lush = pathVary(xz, 0.035, 59.0);
    return (1.0 - smoothstep(0.12, mix(0.3, 0.85, lush),
                             distance + (n - 0.5) * 0.3)) *
           smoothstep(0.3, 0.6, n + (lush - 0.5) * 0.7) *
           min(uPathLook.w * mix(0.3, 1.9, lush), 1.0);
}
