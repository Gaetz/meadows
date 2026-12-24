// The fragment stage of mesh.frag and skinned.frag (only their vertex
// stages differ): flat albedo texture x material tint x vertex color,
// lit by the shared stylized ramp, faded by the shared fog.
#include "common.glsl"
#include "sky.glsl"
#include "stylized.glsl"
#include "sun_receive.glsl"
#include "locallights.glsl"
#include "terrainlight.glsl"
#include "gi.glsl"
#include "screengi.glsl"
#include "surface_light.glsl"
#include "metal_light.glsl"
#include "sky_reflection.glsl"

layout(binding = 0) uniform sampler2D uAlbedo;

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;
    // x = emissive, y = 1: the albedo's alpha masks the tint, z = alpha
    // cutout threshold (0 = opaque), w = 1: two-sided.
    vec4 uMeshInfo;
    // x = 1: metal — the uv is metalness and roughness (metal_light.glsl).
    vec4 uMeshInfo2;
    mat4 uEyeModel; // the vertex stage's (eye_clip.glsl)
};

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vWorldPos;
layout(location = 2) in vec2 vUv;
layout(location = 3) in vec3 vColor;
layout(location = 0) out vec4 fragColor;

void main() {
    vec4 texel = texture(uAlbedo, vUv, uAaInfo.z);
    if (uMeshInfo.z > 0.0 && texel.a < uMeshInfo.z) {
        discard;
    }
    // A masked tint colours only where the texture's alpha says so (the
    // iris of an eye, not its white).
    vec3 tint = mix(uTint.rgb, mix(vec3(1.0), uTint.rgb, texel.a),
                    uMeshInfo.y);
    vec3 albedo = texel.rgb * tint * vColor * rainWetness();
    vec3 n = normalize(vNormal);
    if (uMeshInfo.w > 0.5 && !gl_FrontFacing) {
        n = -n; // a card seen from behind is lit from behind
    }
    float ndl = dot(n, uSunDirection.xyz);
    float diffuse = stylizedDiffuse(ndl, max(ndl, 0.0));
    // Long-range terrain sun shadow (x) + sky openness (y).
    vec4 tl = terrainLight(vWorldPos);
    float cloudVis = cloudShadowFactor(vWorldPos);
    float sun = sunReach(vWorldPos, n, cloudVis, tl.x);
    vec3 sky = surfaceSkyAmbient(n, tl, cloudVis);
    vec3 ambient = interiorAmbient(sky, n);
    float spec = stylizedSpecBand(n, vWorldPos, diffuse);
    // The ONE GI technique branch (gi.glsl) — Classic stays intact.
    vec3 indirect =
        screenGiAmbient(vWorldPos, giAmbient(vWorldPos, n, ambient));
    vec3 lit = albedo * (indirect +
                         uSunColor.rgb * ((diffuse + spec) * sun) +
                         localLights(vWorldPos, n)) +
               albedo * uMeshInfo.x;
    if (uReflectInfo.x + uReflectInfo.y > 0.0) {
        lit += skyReflection(vWorldPos, n, 0.65, tl, cloudVis, indirect, sky,
                             sun);
    }
    // The cel look keeps its own ramp, as for characters.
    if (uMeshInfo2.x > 0.5 && uAmbientColor.w < 0.5) {
        lit = mix(lit, metalLit(vWorldPos, n, albedo, vUv.y,
                                 vec4(sun, tl.yzw)), vUv.x);
    }
    fragColor = vec4(applyFog(lit, vWorldPos, cloudVis), 1.0);
}
