#version 460 core
#include "common.glsl"

// Temporal anti-aliasing and upscaling (render::TemporalAa, docs/RENDERING.md
// §3.7). Every frame is drawn through a view shifted by a fraction of a pixel;
// this pass gathers the shifted samples around each pixel of the WINDOW and
// adds them to what the frames before knew of the same spot. What moved, or
// was hidden, is caught by comparing the history with the colours the new
// frame has there: out of their range, it is pulled back in.
layout(binding = 0) uniform sampler2D uScene;    // composed, exposed (compose.frag)
layout(binding = 1) uniform sampler2D uHistory;  // last result (tame.glsl), window size
layout(binding = 2) uniform sampler2D uSceneDepth;
layout(binding = 3) uniform sampler2D uVelocity; // z = 1 where a thing that moves wrote it

layout(std140, binding = 2) uniform TemporalAaUbo {
    // This frame's stable clip space -> last frame's, built around the eye
    // in double precision: far from the origin the world matrices are not
    // good to a hundredth of a pixel.
    mat4 uReproject;
    vec4 uAaSize;   // xy = scene size (px), zw = window size (px)
    vec4 uAaBlend;  // x = 1 when the history is usable, y = the share of a
                    // new frame, z = colour range kept (standard deviations)
};

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

#include "tame.glsl"

vec3 toYcocg(vec3 c) {
    return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * (c.r - c.b),
                -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
vec3 fromYcocg(vec3 c) {
    float t = c.x - c.z;
    return vec3(t + c.y, c.x + c.z, t - c.y);
}

// The history, by a bicubic (Catmull-Rom) in nine bilinear taps: a softer
// read, or one without its corners, loses a little at every frame the view
// moves, and a tenth of a second later the picture is mud.
vec3 historyAt(vec2 uv) {
    vec2 size = uAaSize.zw;
    vec2 at = uv * size;
    vec2 base = floor(at - 0.5) + 0.5;
    vec2 f = at - base;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (base - 1.0) / size;
    vec2 t12 = (base + w2 / w12) / size;
    vec2 t3 = (base + 2.0) / size;
    vec3 sum =
        (textureLod(uHistory, vec2(t0.x, t0.y), 0.0).rgb * w0.x +
         textureLod(uHistory, vec2(t12.x, t0.y), 0.0).rgb * w12.x +
         textureLod(uHistory, vec2(t3.x, t0.y), 0.0).rgb * w3.x) * w0.y +
        (textureLod(uHistory, vec2(t0.x, t12.y), 0.0).rgb * w0.x +
         textureLod(uHistory, t12, 0.0).rgb * w12.x +
         textureLod(uHistory, vec2(t3.x, t12.y), 0.0).rgb * w3.x) * w12.y +
        (textureLod(uHistory, vec2(t0.x, t3.y), 0.0).rgb * w0.x +
         textureLod(uHistory, vec2(t12.x, t3.y), 0.0).rgb * w12.x +
         textureLod(uHistory, t3, 0.0).rgb * w3.x) * w3.y;
    return clamp(sum, vec3(0.0), vec3(1.0));
}

// Lanczos over two pixels, without a sine (the fit of AMD's FSR 2).
float lanczos(float distance2) {
    float x = min(distance2, 4.0);
    float a = 0.4 * x - 1.0;
    float b = 0.25 * x - 1.0;
    return (1.5625 * a * a - 0.5625) * b * b;
}

void main() {
    ivec2 limit = ivec2(uAaSize.xy) - 1;
    // Where this pixel falls in the shifted image, in scene pixels.
    vec2 at = (vUv + uAaInfo.xy) * uAaSize.xy;
    ivec2 centre = ivec2(floor(at));

    vec3 sum = vec3(0.0);
    float weight = 0.0;
    float nearest = 0.0;
    vec3 low = vec3(1.0e3);
    vec3 high = vec3(-1.0e3);
    vec3 mean = vec3(0.0);
    vec3 square = vec3(0.0);
    float depth = -1.0;
    ivec2 front = centre;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            ivec2 p = clamp(centre + ivec2(x, y), ivec2(0), limit);
            vec3 c = toYcocg(tame(texelFetch(uScene, p, 0).rgb));
            vec2 off = vec2(centre + ivec2(x, y)) + 0.5 - at;
            float distance2 = dot(off, off);
            float w = lanczos(distance2);
            sum += c * w;
            weight += w;
            // How near a sample fell, in pixels of the WINDOW.
            float ratio = uAaSize.z / uAaSize.x;
            nearest = max(nearest, exp(-1.5 * distance2 * ratio * ratio));
            low = min(low, c);
            high = max(high, c);
            mean += c;
            square += c * c;
            // The motion of whatever stands in front: a thin thing's edge
            // must move with the thing, not with what is behind.
            if (x * y == 0) {
                float d = texelFetch(uSceneDepth, p, 0).r;
                if (d > depth) {
                    depth = d;
                    front = p;
                }
            }
        }
    }
    vec3 current = clamp(sum / weight, low, high);

    vec2 previous;
    vec4 moved = texelFetch(uVelocity, front, 0);
    if (moved.z > 0.5) {
        previous = vUv - moved.xy;
    } else {
        vec4 clip = uReproject * vec4(vUv * 2.0 - 1.0, depth, 1.0);
        previous = clip.xy / clip.w * 0.5 + 0.5;
    }
    if (uAaBlend.x < 0.5 || any(lessThan(previous, vec2(0.0))) ||
        any(greaterThan(previous, vec2(1.0)))) {
        fragColor = vec4(clamp(fromYcocg(current), 0.0, 0.998), 1.0);
        return;
    }

    vec3 past = toYcocg(historyAt(previous));
    if (!(past.x >= 0.0 && past.x < 2.0)) {
        past = current; // a broken value would live on here for ever
    }
    mean /= 9.0;
    vec3 deviation = sqrt(max(square / 9.0 - mean * mean, vec3(0.0)));
    // Standing still, the history knows more than nine samples do: let it
    // stray further, or thin blades and far leaves flicker.
    float speed = length((vUv - previous) * uAaSize.zw);
    float range = uAaBlend.z * mix(1.6, 1.0, clamp(speed, 0.0, 1.0));
    vec3 reach = deviation * range + vec3(1.0e-3);
    vec3 away = past - mean;
    vec3 over = abs(away) / reach;
    float most = max(over.x, max(over.y, over.z));
    if (most > 1.0) {
        past = mean + away / most;
    }

    // A frame counts for as much as it has a sample near this pixel, and
    // twice that when the picture moves: a history read between its pixels
    // again and again goes soft, and the eye forgives a rougher edge then.
    float share = uAaBlend.y * nearest * (1.0 + clamp(speed * 2.0, 0.0, 1.0));
    vec3 result = fromYcocg(mix(past, current, share));
    fragColor = vec4(clamp(result, vec3(0.0), vec3(0.998)), 1.0);
}
