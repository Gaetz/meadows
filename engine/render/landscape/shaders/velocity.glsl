#include "common.glsl"

// Screen motion since the last frame (UV), of what moves by itself. The rest
// of the picture moves with the camera alone and is found through its depth
// (temporal_aa.frag).
layout(location = 0) in vec4 vNow;
layout(location = 1) in vec4 vThen;
layout(location = 0) out vec4 fragColor;

void main() {
    vec2 now = vNow.xy / vNow.w * 0.5 + 0.5 - uAaInfo.xy;
    vec2 before = vThen.xy / vThen.w * 0.5 + 0.5;
    fragColor = vec4(now - before, 1.0, 1.0);
}
