#version 460 core
#include "common.glsl"

// SSDM scatter, pass 1/3 — the FLOW: per source pixel, its displacement
// in PIXELS (rg, signed) and the displaced reversed-Z depth (b) — the
// resolve's nearest-wins key. Flat/neutral/sky pixels emit zero delta
// with their own depth, so they cover themselves.
layout(binding = 0) uniform sampler2D uSceneColor;
layout(binding = 1) uniform sampler2D uSceneDepth;
#include "view_util.glsl"
#include "ssdm_common.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

void main() {
    // Gradients tap the FULL-res depth; the delta ships in UV units so
    // the chain works unchanged at any resolution (the half-res mode) —
    // consumers convert with their own textureSize(uFlow).
    vec2 texel = 1.0 / vec2(textureSize(uSceneDepth, 0));
    float dispDepth;
    vec2 delta = ssdmDelta(vUv, texel, dispDepth);
    // A displacement under kSsdmStillPx chain pixels lands on its own
    // pixel: it is dropped, and alpha flags the pixels that do move —
    // only those enter the bounds quadtree, so the resolve walks nothing
    // where no relief reaches (sky, grass, the far ground).
    vec2 chainRes = gl_FragCoord.xy / vUv;
    bool moved = dot(delta * chainRes, delta * chainRes) >
                 kSsdmStillPx * kSsdmStillPx;
    fragColor = moved ? vec4(delta, dispDepth, 1.0)
                      : vec4(0.0, 0.0, texture(uSceneDepth, vUv).r, 0.0);
}
