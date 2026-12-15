#version 460 core
#include "common.glsl"

// SSDM scatter, pass 2/3 — the bounds quadtree's first level (2x2 chain
// pixels): the box of where its MOVED pixels land (flow alpha), empty
// when none moves. An unmoved pixel only ever covers itself, which the
// resolve knows without the tree.
layout(binding = 0) uniform sampler2D uFlow;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

const float kSsdmBoundsPad = 1.3; // ssdm_common.glsl

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy) * 2;
    ivec2 size = textureSize(uFlow, 0);
    vec2 lo = vec2(60000.0);
    vec2 hi = vec2(-60000.0);
    for (int i = 0; i < 4; ++i) {
        ivec2 c = p + ivec2(i & 1, i >> 1);
        if (c.x >= size.x || c.y >= size.y) {
            continue;
        }
        vec4 flow = texelFetch(uFlow, c, 0);
        if (flow.a > 0.5) {
            // flow.rg is in UV units (resolution-agnostic chain).
            vec2 u = vec2(c) + 0.5 + flow.rg * vec2(size);
            lo = min(lo, u - kSsdmBoundsPad);
            hi = max(hi, u + kSsdmBoundsPad);
        }
    }
    fragColor = vec4(lo, hi); // min.xy, max.xy (chain pixels)
}
