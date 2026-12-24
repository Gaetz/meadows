#version 460 core
#include "common.glsl"
#include "view_util.glsl"
#include "prop_encoding.glsl"

// Depth-only pass, except the sprigs' cards: they cut the same holes as
// tree.frag, or a crown would cast full rectangles.
layout(binding = 0) uniform sampler2D uLeafMask;

layout(location = 0) in vec2 vCardUv;
layout(location = 1) in float vPresence;

void main() {
    // The dither handoff in shadow-texel space: the PCF filter turns
    // the dropped texels into a soft shadow fade.
    if (vPresence < 1.0 && vPresence <= ignJitter(gl_FragCoord.xy)) {
        discard;
    }
    if (vCardUv.x >= 0.0) {
        float alpha = texture(uLeafMask, vCardUv).a;
        float lod = textureQueryLod(uLeafMask, vCardUv).x;
        if (alpha < sprigBar(lod)) {
            discard;
        }
    }
}
