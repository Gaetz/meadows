#version 460 core

// postblur.frag for a target whose texels belong to surfaces at very
// different depths (the sky clouds: sky texels carry cloud light,
// geometry texels are neutral). A tap only counts as far as its depth
// matches the centre's, RELATIVELY: reversed-Z leaves a kilometre-distant
// summit within 1e-4 of the sky, so an absolute tolerance cannot tell
// them apart. Without it the cloud light spreads onto every silhouette
// standing against the sky. A texel's depth is the one it was marched
// with: the farthest of the full-res pixels it covers (skyclouds.frag).
layout(binding = 0) uniform sampler2D uSource;
layout(binding = 1) uniform sampler2D uSceneDepth;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

float marchedDepth(vec2 uv) {
    vec4 covered = textureGather(uSceneDepth, uv, 0);
    return min(min(covered.x, covered.y), min(covered.z, covered.w));
}

void main() {
    vec2 texel = 1.0 / vec2(textureSize(uSource, 0));
    float centre = marchedDepth(vUv);
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 uv = vUv + vec2(x, y) * texel;
            float depth = marchedDepth(uv);
            float apart =
                abs(depth - centre) / max(max(depth, centre), 1.0e-12);
            float weight = max(1.0 - apart * 8.0, 0.0);
            sum += texture(uSource, uv) * weight;
            total += weight;
        }
    }
    fragColor = sum / total; // the centre tap always weighs 1
}
