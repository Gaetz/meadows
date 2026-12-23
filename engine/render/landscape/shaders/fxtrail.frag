#version 460 core
#include "common.glsl"
#include "stylized.glsl"
#include "terrainlight.glsl"
#include "surface_light.glsl"

// A swung blade's smear (docs/RENDERING.md, "Blade trail"). It is steel seen
// too fast, not light: it takes the brightness of the place, so a dark room
// has a dark one.

layout(location = 0) in vec2 vAcross;
layout(location = 1) in vec3 vWorldPos;
layout(location = 0) out vec4 fragColor;

void main() {
    // Thin toward the hand, full near the edge, gone at the very tip line.
    float body = smoothstep(0.0, 0.85, vAcross.x) *
                 (1.0 - smoothstep(0.94, 1.0, vAcross.x));
    float alpha = vAcross.y * body;
    if (alpha <= 0.004) {
        discard;
    }
    vec3 up = vec3(0.0, 1.0, 0.0);
    vec4 tl = terrainLight(vWorldPos);
    vec3 light = interiorAmbient(surfaceSkyAmbient(up, tl, 1.0), up) +
                 uSunColor.rgb * tl.x * 0.12 * (1.0 - uVegInfo.y);
    vec3 grey = vec3(dot(light, vec3(0.2126, 0.7152, 0.0722)));
    fragColor = vec4(mix(light, grey, 0.6) * 1.15, alpha);
}
