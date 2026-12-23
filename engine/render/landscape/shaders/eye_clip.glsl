// Clip position of a point given FROM THE EYE (metres, world axes), for what
// is held before it. Kilometres from the origin a world position is only
// good to half a millimetre or worse, and uViewProj's last column cancels
// two such numbers: at arm's length that is a pixel or two of shiver. The
// first three columns hold no position, so nothing here is far from zero.
// `depth` = the projection's constant depth term. Requires common.glsl.
vec4 eyeClip(vec3 fromEye, float depth) {
    return uViewProj * vec4(fromEye, 0.0) + vec4(0.0, 0.0, depth, 0.0);
}
