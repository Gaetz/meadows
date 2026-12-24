// Shared view-ray helpers for the screen-space passes (requires
// common.glsl).

// World position from a depth-buffer sample. 0..1 clip: the stored depth
// IS ndc z (no *2-1 remap).
vec3 worldFromDepth(vec2 uv, float depth) {
    vec4 ndc = vec4(uv * 2.0 - 1.0, depth, 1.0);
    vec4 world = uInvViewProj * ndc;
    return world.xyz / world.w;
}

// The neighbour of `position` (at `uv`, depth `depth`) one texel along
// `step`, on the side whose depth is closest: at a silhouette the far
// side belongs to another surface and would tilt the normal. Returns
// the edge vector, oriented along +step.
vec3 depthNearEdge(sampler2D depthTex, vec2 uv, vec3 position, float depth,
                   vec2 step) {
    float ahead = textureLod(depthTex, uv + step, 0.0).r;
    float behind = textureLod(depthTex, uv - step, 0.0).r;
    return abs(ahead - depth) <= abs(behind - depth)
               ? worldFromDepth(uv + step, ahead) - position
               : position - worldFromDepth(uv - step, behind);
}

// Geometric normal from a depth buffer, facing the camera; zero when
// the neighbourhood is degenerate.
vec3 depthSurfaceNormal(sampler2D depthTex, vec2 uv, vec2 texel,
                        vec3 position, float depth) {
    vec3 n = cross(depthNearEdge(depthTex, uv, position, depth,
                                 vec2(texel.x, 0.0)),
                   depthNearEdge(depthTex, uv, position, depth,
                                 vec2(0.0, texel.y)));
    float len2 = dot(n, n);
    if (!(len2 > 1.0e-16)) {
        return vec3(0.0);
    }
    n *= inversesqrt(len2);
    return dot(n, uCameraPos.xyz - position) < 0.0 ? -n : n;
}

// Interleaved Gradient Noise (Jimenez): structured screen-space dither
// that filters out smoothly — white noise reads as ink blotches. It rolls
// from frame to frame when a temporal pass is there to average it
// (uAaInfo.w), and stands still otherwise.
float ignJitter(vec2 pixel) {
    return fract(52.9829189 *
                     fract(0.06711056 * pixel.x + 0.00583715 * pixel.y) +
                 uAaInfo.w);
}

// Golden-ratio-rolled IGN for the temporal EMA passes: the pattern
// decorrelates frame to frame so the history integrates what a single
// frame under-samples. NOT for the froxels — a phase-rolled spatial
// pattern is not true decorrelation (see froxel_inject.comp).
float ignJitterRolled(vec2 pixel, float frame) {
    return fract(52.9829189 *
                     fract(0.06711056 * pixel.x + 0.00583715 * pixel.y) +
                 frame * 0.61803398875);
}
