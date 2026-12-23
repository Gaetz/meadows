#version 460 core
#include "compat.glsl"
#include "common.glsl"

// A swung blade's smear: one ribbon quad per instance, its four corners in
// the instance itself (FxRenderer, SceneView::fxTrails).

layout(std430, binding = 2) readonly buffer FxInstances {
    // [inner0, outer0, inner1, outer1]: xyz = world corner, inner w = the
    // opacity at that end.
    vec4 data[];
};

MEADOWS_PUSH_CONSTANTS(FxPush) {
    ivec4 uFxBase;
};

layout(location = 0) out vec2 vAcross; // x = 0 toward the hand .. 1 the tip,
                                       // y = opacity
layout(location = 1) out vec3 vWorldPos;

void main() {
    int quad = MEADOWS_VERTEX_INDEX / 6 + uFxBase.x;
    int corner = MEADOWS_VERTEX_INDEX % 6;
    int which = (corner == 0 || corner == 3) ? 0
                : (corner == 1)              ? 1
                : (corner == 2 || corner == 4) ? 3
                                               : 2;
    vec4 at = data[quad * 4 + which];
    vAcross = vec2(float(which & 1), data[quad * 4 + (which & 2)].w);
    vWorldPos = at.xyz;
    gl_Position = uViewProj * vec4(at.xyz, 1.0);
}
