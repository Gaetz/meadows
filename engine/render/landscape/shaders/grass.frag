#version 460 core
#include "common.glsl"
#include "sky.glsl"

layout(binding = 1) uniform sampler2DArrayShadow uShadowMap;
#include "shadow.glsl"
#include "clouds.glsl"
#include "stylized.glsl"
#include "locallights.glsl"
#include "terrainlight.glsl"
#include "gi.glsl"
#include "firescorch.glsl"

// A blade of the meadow, lit like the rest of the world and by three things of
// its own: a wrap diffuse for a carpet that light sinks into, the sun through
// a blade that stands before it, and a thin sheen toward the tip. The dark at
// its foot is in its colour (grass.vert). No discard, ever: see grass.vert.

layout(location = 0) in vec3 vColor;
layout(location = 1) in float vT;
layout(location = 2) in float vLodOut;
layout(location = 3) in vec3 vNormal;
layout(location = 4) in vec3 vWorldPos;
layout(location = 5) in vec2 vFire;

layout(location = 0) out vec4 fragColor;

void main() {
    // Wetness: rain darkens and cools the meadow.
    vec3 albedo = vColor * mix(vec3(1.0), vec3(0.66, 0.72, 0.72),
                               clamp(uStormInfo.y, 0.0, 1.0));

    // Burnt ground (firescorch.glsl): blades char with their cell (the
    // vertex stage drops the consumed ones); the coal bed lights the
    // survivors. No discard here, ever: see grass.vert.
    float fireCharred = vFire.x;
    float fireGlow = vFire.y;
    albedo = mix(albedo, uFireCharInfo.rgb, fireBurn(fireCharred, fireGlow));

    vec3 n = normalize(vNormal);

    // Wrap diffuse; the shared stylized ramp keeps the BotW A/B working.
    float ndl = dot(n, uSunDirection.xyz);
    float wrap = clamp((ndl + 0.5) / 1.5, 0.0, 1.0);
    float diffuse = stylizedDiffuse(ndl, wrap);

    vec3 viewDir = normalize(vWorldPos - uCameraPos.xyz);
    // Thin sheen along the blade, strongest at the tips — kept SMOOTH
    // on purpose (the stepped stylizedSpec band lives on characters and
    // props, mesh/skinned.frag; quantized blade sheen read worse).
    vec3 halfDir = normalize(uSunDirection.xyz - viewDir);
    float sheen = pow(max(dot(n, halfDir), 0.0), 32.0) *
                  uGrassShadeInfo.y * vT * (1.0 - 0.7 * vLodOut);

    float cloudVis = cloudShadowFactor(vWorldPos);
    float shadow = stylizedShadow(shadowFactor(vWorldPos, n)) * cloudVis;
    // Distant terrain shadow + sky openness.
    vec4 tl = terrainLight(vWorldPos);
    // The ONE GI technique branch (gi.glsl) — Classic stays intact.
    vec3 ambient =
        giAmbient(vWorldPos, n, surfaceSkyAmbient(n, tl, cloudVis));
    // Direct local lights on the meadow, CLUSTERED PATH ONLY
    // (docs/RENDERING.md §5 B4) — the blade's blended normal feeds the
    // shared shading.
    vec3 local = uClusterInfo.x > 0.5 ? localLights(vWorldPos, n)
                                      : vec3(0.0);
    vec3 lit = albedo * (ambient + local +
                         uSunColor.rgb * (diffuse * shadow * tl.x)) +
               // Mostly in the blade's own colour: white, it read as straw.
               mix(albedo * 2.5, vec3(0.25), 0.15) * uSunColor.rgb *
                   (sheen * shadow * tl.x);
    if (uReflectInfo.z > 0.0) {
        // The light that comes through a blade. What it mirrors is the sheen
        // above: the sky's share would be lost in the meadow.
        float facing = clamp(dot(viewDir, uSunDirection.xyz), 0.0, 1.0);
        lit += albedo * vec3(1.0, 1.0, 0.4) * uSunColor.rgb *
               (0.5 * facing * facing * facing * vT * shadow * tl.x *
                uReflectInfo.z);
    }
    lit += fireEmber(fireCharred, fireGlow, vWorldPos.xz) * 0.4;

    // Scene-alpha contract (tonemap.frag): 0 = this pixel does NOT
    // receive screen-space contact shadows. Blade-on-blade contact
    // noise would break the meadow's flat-mass read; the blades still
    // CAST into the march, so the block keeps darkening the ground
    // beside it.
    fragColor = vec4(applyFog(lit, vWorldPos, cloudVis), 0.0);
}
