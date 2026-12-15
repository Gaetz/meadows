// The FARTHEST depth (reversed-Z: the smallest) of the 2x2 full-res
// pixels around `uv` — the depth a half-res texel of the sky clouds is
// marched with, and the one its blur and its upsample match pixels
// against. No dependency: usable without the frame UBO.
float farthestDepth2x2(sampler2D depthTex, vec2 uv) {
    vec4 covered = textureGather(depthTex, uv, 0);
    return min(min(covered.x, covered.y), min(covered.z, covered.w));
}
