#version 460 core
#include "common.glsl"
#include "view_util.glsl"
#include "cloud_slab.glsl"
#include "depth_footprint.glsl"
#include "scene_compose.glsl"

// The finished picture at the scene's resolution, for temporal_aa.frag.
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

void main() {
    // A single broken pixel would live on in the history: none gets in.
    vec3 color = composeScene(vUv);
    fragColor = vec4(any(isnan(color)) ? vec3(0.0)
                                       : clamp(color, 0.0, 512.0),
                     1.0);
}
