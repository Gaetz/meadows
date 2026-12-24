#version 460 core
#include "common.glsl"
#include "view_util.glsl"
#include "cloud_slab.glsl"
#include "depth_footprint.glsl"
#include "scene_compose.glsl"
#include "display.glsl"

// Composes the frame and shows it, in one pass: the path without temporal
// anti-aliasing (compose.frag, temporal_aa.frag, present.frag otherwise), and
// the debug buffer viewer.
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

void main() {
    // Debug buffer viewer (uTime.w): 1 = bloom, 2 = god rays,
    // 3 = volumetric, 4 = mist, 5 = sky clouds, 6 = screen-space
    // occlusion, 7 = screen-space bounce.
    if (uTime.w > 5.5) {
        vec4 gi = texture(uScreenGi, vUv);
        vec3 shown = uTime.w < 6.5 ? vec3(gi.a) : gi.rgb * 4.0;
        fragColor = vec4(pow(shown, vec3(1.0 / 2.2)), 1.0);
        return;
    }
    if (uTime.w > 0.5) {
        vec3 debugColor = uTime.w < 1.5   ? texture(uBloom, vUv).rgb * 2.0
                          : uTime.w < 2.5 ? texture(uGodRays, vUv).rgb * 2.0
                          : uTime.w < 3.5 ? texture(uVolumetric, vUv).rgb * 2.0
                          : uTime.w < 4.5 ? texture(uMist, vUv).rgb * 2.0
                                          : texture(uSkyClouds, vUv).rgb * 2.0;
        fragColor = vec4(pow(debugColor, vec3(1.0 / 2.2)), 1.0);
        return;
    }
    fragColor = vec4(displayColor(composeScene(vUv), gl_FragCoord.xy), 1.0);
}
