#version 460 core
#include "compat.glsl"
#include "common.glsl"
#include "view_util.glsl"
#include "display.glsl"

layout(binding = 1) uniform sampler3D uExposureGrid;
#define LOCAL_EXPOSURE_GRID uExposureGrid
#include "local_exposure.glsl"
#include "tame.glsl"

// Shows what temporal_aa.frag kept: sharpened, bounded by the neighbours so it
// never rings, then the local exposure and the screen's curve.
layout(binding = 0) uniform sampler2D uResolved;

MEADOWS_PUSH_CONSTANTS(PresentPush) {
    vec4 uPresentInfo; // x = sharpening
};

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

void main() {
    // By the texture coordinate, not gl_FragCoord: the window's rows run the
    // other way from a target's on Vulkan.
    ivec2 limit = textureSize(uResolved, 0) - 1;
    ivec2 p = min(ivec2(vUv * vec2(limit + 1)), limit);
    vec3 c = texelFetch(uResolved, p, 0).rgb;
    if (uPresentInfo.x > 0.0) {
        vec3 n = texelFetch(uResolved, min(p + ivec2(0, 1), limit), 0).rgb;
        vec3 s = texelFetch(uResolved, max(p - ivec2(0, 1), ivec2(0)), 0).rgb;
        vec3 e = texelFetch(uResolved, min(p + ivec2(1, 0), limit), 0).rgb;
        vec3 w = texelFetch(uResolved, max(p - ivec2(1, 0), ivec2(0)), 0).rgb;
        vec3 low = min(min(n, s), min(e, w));
        vec3 high = max(max(n, s), max(e, w));
        // As much as the neighbours leave room for (AMD's RCAS): strong in a
        // soft texture, nothing at an edge that is already one.
        vec3 room = max(-low / max(4.0 * high, vec3(1.0e-4)),
                        (vec3(1.0) - high) / min(4.0 * low - 4.0, vec3(-1.0e-4)));
        float lobe = max(-0.1875, min(max(room.r, max(room.g, room.b)), 0.0)) *
                     uPresentInfo.x;
        c = clamp((c + (n + s + e + w) * lobe) / (1.0 + 4.0 * lobe), 0.0, 0.998);
    }
    c = locallyExposed(untame(c), vUv);
    fragColor = vec4(displayColor(c, gl_FragCoord.xy), 1.0);
}
