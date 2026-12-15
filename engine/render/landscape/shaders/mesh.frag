#version 460 core
#include "common.glsl"
#include "sky.glsl"
#include "stylized.glsl"
#include "locallights.glsl"
#include "terrainlight.glsl"
#include "gi.glsl"
#include "screengi.glsl"

// Textured stylized mesh: flat albedo texture x material tint x
// vertex color, lit by the shared BotW ramp, faded by the shared fog.
// No CSM/cloud shadow receive in this path yet (binding 1 UBO is
// the ModelUbo here; the shadow map keeps unit 1 in the full path).

layout(binding = 0) uniform sampler2D uAlbedo;

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;
    vec4 uMeshInfo; // x = emissive
};

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vWorldPos;
layout(location = 2) in vec2 vUv;
layout(location = 3) in vec3 vColor;
layout(location = 0) out vec4 fragColor;

void main() {
    vec3 albedo = texture(uAlbedo, vUv).rgb * uTint.rgb * vColor;
    // Wetness (exterior only — the interior flag gates it).
    albedo *= mix(1.0, 0.75,
                  clamp(uStormInfo.y, 0.0, 1.0) *
                      (1.0 - uVegInfo.y));
    vec3 n = normalize(vNormal);
    float ndl = dot(n, uSunDirection.xyz);
    float diffuse = stylizedDiffuse(ndl, max(ndl, 0.0));
    // Interior hemispheric ambient (uVegInfo.y = 1 indoors): the
    // dead-flat constant ambient is the #1 "ugly interior" cause — floors
    // catch the bright/cool top light, ceilings the warm dark floor
    // bounce, walls sit between. Exterior stays byte-identical.
    // Long-range terrain sun shadow (x) + sky openness (y).
    vec4 tl = terrainLight(vWorldPos);
    vec3 ambient = skyAmbient(n, tl.z, tl.w);
    if (uVegInfo.y > 0.5) {
        float up = n.y * 0.5 + 0.5;
        ambient *= mix(vec3(0.50, 0.42, 0.36), vec3(1.35, 1.30, 1.22), up);
    }
    // Stylized specular band (uStylizedSpecInfo: x = strength,
    // y = threshold, z = exponent) — the BotW cel highlight; the
    // stepped diffuse gates it to the lit side, uAmbientColor.w keeps
    // Classic byte-identical (the stylizedRim pattern). KEEP IN SYNC
    // with skinned.frag.
    vec3 viewDir = normalize(uCameraPos.xyz - vWorldPos);
    vec3 halfDir = normalize(uSunDirection.xyz + viewDir);
    float spec = stylizedSpec(pow(max(dot(n, halfDir), 0.0),
                                  uStylizedSpecInfo.z),
                              uStylizedSpecInfo.y) *
                 uStylizedSpecInfo.x * diffuse * uAmbientColor.w;
    // The ONE GI technique branch (gi.glsl) — Classic stays intact.
    vec3 lit = albedo * (screenGiAmbient(
                             vWorldPos,
                             giAmbient(vWorldPos, n, ambient * tl.y)) +
                         uSunColor.rgb * ((diffuse + spec) * tl.x) +
                         localLights(vWorldPos, n)) +
               albedo * uMeshInfo.x;
    fragColor = vec4(applyFog(lit, vWorldPos), 1.0);
}
