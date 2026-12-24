#version 460 core
// Skinned characters. Plain parts shade like a placed mesh
// (mesh_surface.glsl); skin, hair and eyes have their own answer to the
// light (character_light.glsl), picked per part by uMeshInfo2.x.
#include "common.glsl"
#include "sky.glsl"
#include "stylized.glsl"
#include "sun_receive.glsl"
#include "locallights.glsl"
#include "terrainlight.glsl"
#include "gi.glsl"
#include "screengi.glsl"
#include "surface_light.glsl"
#include "character_light.glsl"

layout(binding = 0) uniform sampler2D uAlbedo;

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;
    // x = emissive, y = 1: the albedo's alpha masks the tint, z = alpha
    // cutout threshold (0 = opaque), w = 1: two-sided.
    vec4 uMeshInfo;
    // x = what the part is made of: 0 plain, 1 skin, 2 hair, 3 eye.
    vec4 uMeshInfo2;
    mat4 uEyeModel; // the vertex stage's (eye_clip.glsl)
};

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vWorldPos;
layout(location = 2) in vec2 vUv;
// A plain part: the vertex colour. A character part: x = curvature.
layout(location = 3) in vec3 vColor;
layout(location = 0) out vec4 fragColor;

void main() {
    vec4 texel = texture(uAlbedo, vUv, uAaInfo.z);
    if (uMeshInfo.z > 0.0 && texel.a < uMeshInfo.z) {
        discard;
    }
    int material = int(uMeshInfo2.x + 0.5);
    vec3 tint = mix(uTint.rgb, mix(vec3(1.0), uTint.rgb, texel.a),
                    uMeshInfo.y);
    vec3 albedo = texel.rgb * tint * rainWetness();
    if (material == 0) {
        albedo *= vColor;
    }
    vec3 n = normalize(vNormal);
    if (uMeshInfo.w > 0.5 && !gl_FrontFacing) {
        n = -n; // a card seen from behind is lit from behind
    }
    vec3 sun = uSunDirection.xyz;
    vec3 view = normalize(uCameraPos.xyz - vWorldPos);
    float ndl = dot(n, sun);
    // Long-range terrain sun shadow (x) + sky openness (y).
    vec4 tl = terrainLight(vWorldPos);
    float cloudVis = cloudShadowFactor(vWorldPos);
    float reach = sunReach(vWorldPos, n, cloudVis, tl.x);
    vec3 ambient = interiorAmbient(surfaceSkyAmbient(n, tl, cloudVis), n);
    vec3 indirect = screenGiAmbient(vWorldPos, giAmbient(vWorldPos, n, ambient)) +
                    localLights(vWorldPos, n);

    vec3 diffuse = vec3(stylizedDiffuse(ndl, max(ndl, 0.0)));
    vec3 specular = vec3(stylizedSpecBand(n, vWorldPos, diffuse.r));
    vec3 through = vec3(0.0);
    // The cel look keeps its own ramp: these are the classic look's.
    float realistic = 1.0 - uAmbientColor.w;
    if (material == 1 && realistic > 0.5) {
        float curvature = clamp(vColor.x, 0.0, 1.0);
        diffuse = skinDiffuse(ndl, curvature);
        specular = vec3(skinSpecular(n, view, sun, curvature));
        through = skinTransmission(n, view, sun, curvature);
        // Lit from behind: what may stop this light is past the thickness
        // it crosses, or an ear would always shade itself.
        if (through.r > 0.002) {
            through *= sunReach(vWorldPos + sun * 0.25, vec3(0.0), cloudVis,
                                tl.x);
        }
    } else if (material == 2 && realistic > 0.5) {
        // The texture's own streaks, from the dark hair it was painted as.
        float grain = clamp(dot(texel.rgb, vec3(0.333)) * 4.0, 0.0, 1.0);
        vec3 strand = strandDirection(n, vWorldPos, vUv);
        diffuse = vec3(hairDiffuse(ndl));
        specular = hairSpecular(n, strand, view, sun, albedo, grain);
    } else if (material == 3 && realistic > 0.5) {
        // The wet film over an eye: one tight highlight.
        specular = vec3(specularLobe(n, view, sun, 0.12, 0.04));
    }
    vec3 lit = albedo * (indirect + uSunColor.rgb * diffuse * reach) +
               uSunColor.rgb * (specular * reach + albedo * through) +
               albedo * uMeshInfo.x;
    fragColor = vec4(applyFog(lit, vWorldPos, cloudVis), 1.0);
}
