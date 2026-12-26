// The prop flag protocol — mirrors engine/render/landscape/PropEncoding.hpp
// constant for constant (change both together). Vertex uv lanes and
// instance aParams lanes carry flags as NEGATIVE values below the ranges
// real data uses; the helpers below are the only decoders.

const float kSprigBias = -200.0;
const float kSprigThreshold = -190.0;
const float kPropCardSlotCount = 16.0; // leaf-mask atlas tiles
const float kPropBarkThreshold = -0.5;

// Vertex: a sprig's card (sprigUv in PropEncoding.hpp): a quad that stands in
// space as it is. x = atlas slot, y = the card's number, zw = the corner of
// the picture.
bool isSprig(vec2 uv) {
    return uv.x < kSprigThreshold;
}
vec4 sprigCorner(vec2 uv) {
    float past = kSprigBias - uv.x;
    float slot = floor(past * 0.5);
    float number = floor(uv.y);
    return vec4(slot, number, past - 2.0 * slot, 2.0 * (uv.y - number));
}

// Vertex: procedural wood carrying the bark flag (non-card vertex).
bool isBark(vec2 uv) {
    return uv.y < kPropBarkThreshold;
}

// Instance: the mesh uv are texture coordinates (bound albedo).
bool isTextured(vec4 params) {
    return params.w < 0.0;
}

// Instance: a bush or a plant (two whole turns on the yaw).
const float kLowPlantThreshold = 9.0;
bool isLowPlant(vec4 params) {
    return params.x > kLowPlantThreshold;
}

// Instance: never sways (rocks, scans).
bool isRigid(vec4 params) {
    return params.z < 0.0;
}

// Instance: the fade-end distance (m), flag stripped.
float propFadeEnd(vec4 params) {
    return abs(params.w);
}

// Far-tree impostor instance (far_tree.vert/frag): a negative width ratio
// flags the conifer silhouette.
bool isConiferImpostor(vec4 params) {
    return params.z < 0.0;
}

// tree.vert -> tree.frag varyings, the same "negative = absent" idiom.
const vec2 kNoCardUv = vec2(-1.0);
const vec2 kNoPropUv = vec2(-10.0);
bool hasCardUv(vec2 cardUv) {
    return cardUv.x >= 0.0;
}
bool hasPropUv(vec2 propUv) {
    return propUv.x > -5.0;
}
// Bark lane packs flag + instance yaw (0 = no bark; 1 + yaw otherwise).
float barkLane(bool bark, float yaw) {
    return bark ? 1.0 + yaw : 0.0;
}
bool hasBark(float lane) {
    return lane > 0.5;
}
float barkYaw(float lane) {
    return lane - 1.0;
}

// How much of a sprig's picture still counts as leaf: the mips average the
// leaves with the gaps between them, so the bar comes down with them and the
// crown keeps its mass far away.
float sprigBar(float lod) {
    return mix(0.5, 0.3, smoothstep(3.0, 6.0, lod));
}

// Real prop presence at `dist` (1 = drawn, 0 = gone) at the end of its
// reach (requires common.glsl): the prop keeps its size, the fragment
// dissolves it by screen dither over uVegInfo.w metres (capped at 14 % of
// the reach) while the far impostor keeps the complementary pixels
// (far_tree.*).
float propPresence(float fadeEnd, float dist) {
    float band = min(max(uVegInfo.w, 1.0), fadeEnd * 0.14);
    return 1.0 - smoothstep(fadeEnd - band, fadeEnd, dist);
}
