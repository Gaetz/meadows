#version 460 core
#include "common.glsl"
#include "sky.glsl"

// A generated building's surface (docs/BATI.md "Matières"). Tiling
// materials are projected from the building's own frame along its three
// axes (no unwrap to keep on bent walls); the face the surface mostly
// looks along gets a parallax relief with its own shadow in the joints.
// Over that, the deposits the terrain taught: a REPAIR material in
// height-blended patches, moss in the damp and the low spots, dark
// stains of water. The vertices choose: vLayers = the surface's
// material and its repair, vChannels = (baked shade, where repairs
// gather, how damp).
layout(binding = 0) uniform sampler2DArray uMaterial;
layout(binding = 1) uniform sampler2DArrayShadow uShadowMap;
layout(binding = 3) uniform sampler2DArray uMaterialHeight;
layout(binding = 8) uniform sampler2DArray uMaterialNormal;
layout(binding = 9) uniform sampler2DArray uMaterialOrm;
#include "shadow.glsl"
#include "clouds.glsl"
#include "stylized.glsl"
#include "locallights.glsl"
#include "terrainlight.glsl"
#include "gi.glsl"
#include "screengi.glsl"
#include "building_layers.glsl"

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;
    vec4 uMeshInfo; // x = emissive
};

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vWorldPos;
layout(location = 2) in vec3 vLocalPos;
layout(location = 3) in vec3 vLocalNormal;
layout(location = 4) flat in vec2 vLayers;
layout(location = 5) in vec3 vChannels;
layout(location = 0) out vec4 fragColor;

float hash31(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}

// Value noise in [0, 1], one lattice cell per unit.
float noise3(vec3 p) {
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(mix(hash31(i), hash31(i + vec3(1, 0, 0)), f.x),
                   mix(hash31(i + vec3(0, 1, 0)), hash31(i + vec3(1, 1, 0)),
                       f.x),
                   f.y),
               mix(mix(hash31(i + vec3(0, 0, 1)), hash31(i + vec3(1, 0, 1)),
                       f.x),
                   mix(hash31(i + vec3(0, 1, 1)), hash31(i + vec3(1, 1, 1)),
                       f.x),
                   f.y),
               f.z);
}

// One projection: its uv and gradients, its weight, its tangent frame
// in the building's own space.
struct Plane {
    vec2 uv;
    vec2 dx;
    vec2 dy;
    float weight;
    vec3 tangent;
    vec3 bitangent;
    vec3 normal;
};

// One material of the arrays through the three projections.
struct Surface {
    vec3 albedo;
    vec3 normal; // building space
    float height;
    vec2 orm; // ao, roughness
};

Surface sampleSurface(float layer, Plane planes[3]) {
    Surface s;
    s.albedo = vec3(0.0);
    s.normal = vec3(0.0);
    s.height = 0.0;
    s.orm = vec2(0.0);
    for (int k = 0; k < 3; ++k) {
        float w = planes[k].weight;
        if (w < 0.02) {
            continue;
        }
        vec3 at = vec3(planes[k].uv, layer);
        s.albedo += w * textureGrad(uMaterial, at, planes[k].dx,
                                    planes[k].dy).rgb;
        vec2 nxy = (textureGrad(uMaterialNormal, at, planes[k].dx,
                                planes[k].dy).rg * 2.0 - 1.0) *
                   uBuildingLook2.w;
        float nz = sqrt(max(1.0 - dot(nxy, nxy), 0.0));
        s.normal += w * (planes[k].tangent * nxy.x +
                         planes[k].bitangent * nxy.y + planes[k].normal * nz);
        s.height += w * textureGrad(uMaterialHeight, at, planes[k].dx,
                                    planes[k].dy).r;
        s.orm += w * textureGrad(uMaterialOrm, at, planes[k].dx,
                                 planes[k].dy).rg;
    }
    return s;
}

void main() {
    vec3 nGeom = normalize(vNormal);
    vec3 nLocal = normalize(vLocalNormal);
    mat3 toWorld = mat3(uModel);
    float cloudVis = cloudShadowFactor(vWorldPos);
    vec4 tl = terrainLight(vWorldPos);

    vec3 albedo;
    vec3 n = nGeom;
    float ao = vChannels.r;
    float reliefShadow = 1.0;
    float reliefHeight = 0.5;
    float roughness = 0.8;

    if (vLayers.x < -0.5) {
        // Glass: dark, nothing behind it.
        albedo = vec3(0.012, 0.016, 0.022);
        roughness = 0.2;
    } else {
        float scale = 1.0 / max(uBuildingLook.x, 0.1);
        vec3 p = vLocalPos * scale;
        vec3 an = abs(nLocal);
        vec3 w3 = an * an;
        w3 *= w3;
        w3 /= max(w3.x + w3.y + w3.z, 1.0e-5);
        vec3 sgn = vec3(nLocal.x < 0.0 ? -1.0 : 1.0, nLocal.y < 0.0 ? -1.0 : 1.0,
                        nLocal.z < 0.0 ? -1.0 : 1.0);
        Plane planes[3];
        // Looking along x: the texture's up is the wall's up.
        planes[0] = Plane(p.zy, dFdx(p.zy), dFdy(p.zy), w3.x, vec3(0, 0, 1),
                          vec3(0, 1, 0), vec3(sgn.x, 0, 0));
        // Along y (the flats of roofs, the tops): laid on x, z.
        planes[1] = Plane(p.xz, dFdx(p.xz), dFdy(p.xz), w3.y, vec3(1, 0, 0),
                          vec3(0, 0, 1), vec3(0, sgn.y, 0));
        planes[2] = Plane(p.xy, dFdx(p.xy), dFdy(p.xy), w3.z, vec3(1, 0, 0),
                          vec3(0, 1, 0), vec3(0, 0, sgn.z));

        // Parallax relief on the face the surface mostly looks along,
        // with the crevices' own shadow (taps toward the sun).
        int dom = w3.y > w3.x ? (w3.z > w3.y ? 2 : 1) : (w3.z > w3.x ? 2 : 0);
        float depth = uBuildingLook.y;
        float camDist = distance(vWorldPos, uCameraPos.xyz);
        const float kReliefReach = 55.0;
        if (depth > 0.0 && camDist < kReliefReach) {
            vec3 viewL = normalize(transpose(toWorld) *
                                   (uCameraPos.xyz - vWorldPos));
            Plane face = planes[dom];
            vec3 viewT = vec3(dot(viewL, face.tangent),
                              dot(viewL, face.bitangent),
                              max(dot(viewL, nLocal), 0.22));
            float fade = 1.0 - smoothstep(kReliefReach * 0.6, kReliefReach,
                                          camDist);
            float amount = depth * fade;
            const int kSteps = 14;
            vec2 duv = viewT.xy / viewT.z * (amount / float(kSteps));
            float stepDepth = 1.0 / float(kSteps);
            vec2 uv = face.uv;
            float depthCur = 0.0;
            float hPrev = 0.0;
            float hHere = 1.0 - textureGrad(uMaterialHeight,
                                            vec3(uv, vLayers.x), face.dx,
                                            face.dy).r;
            for (int s = 0; s < kSteps && depthCur < hHere; ++s) {
                uv -= duv;
                depthCur += stepDepth;
                hPrev = hHere;
                hHere = 1.0 - textureGrad(uMaterialHeight, vec3(uv, vLayers.x),
                                          face.dx, face.dy).r;
            }
            float after = hHere - depthCur;
            float before = hPrev - (depthCur - stepDepth);
            float t = clamp(before / max(before - after, 1.0e-4), 0.0, 1.0);
            uv += duv * (1.0 - t);
            if (uBuildingLook2.x > 0.0) {
                vec3 sunL = transpose(toWorld) * uSunDirection.xyz;
                vec3 sunT = vec3(dot(sunL, face.tangent),
                                 dot(sunL, face.bitangent), dot(sunL, nLocal));
                if (sunT.z > 0.08) {
                    float hSurf = textureGrad(uMaterialHeight,
                                              vec3(uv, vLayers.x), face.dx,
                                              face.dy).r;
                    vec2 sdir = sunT.xy / sunT.z * amount;
                    float occl = 0.0;
                    for (int s = 1; s <= 3; ++s) {
                        float f = float(s) / 4.0;
                        float hTap = textureGrad(
                            uMaterialHeight, vec3(uv + sdir * f, vLayers.x),
                            face.dx, face.dy).r;
                        occl += clamp((hTap - (hSurf + f * 0.7)) * 2.5, 0.0,
                                      0.35);
                    }
                    reliefShadow = 1.0 - occl * uBuildingLook2.x * fade;
                }
            }
            planes[dom].uv = uv;
        }

        Surface base = sampleSurface(vLayers.x, planes);
        // Repairs: patches of the other material, sharp-edged, height-
        // blended (the old surface's high parts hold, the patch fills
        // the rest), gathered where the generator said repairs go.
        float wantPatch = uBuildingLook.z * 1.6 * vChannels.g;
        if (wantPatch > 0.02 && vLayers.y != vLayers.x) {
            float field = 0.6 * noise3(vLocalPos * 0.55 + 17.0) +
                          0.4 * noise3(vLocalPos * 1.9 + 53.0);
            float edge = wantPatch - field;
            if (edge > -0.12) {
                Surface mend = sampleSurface(vLayers.y, planes);
                float cover = smoothstep(
                    -0.03, 0.03, edge + (mend.height - base.height) * 0.12);
                base.albedo = mix(base.albedo, mend.albedo, cover);
                base.normal = mix(base.normal, mend.normal, cover);
                base.height = mix(base.height, mend.height, cover);
                base.orm = mix(base.orm, mend.orm, cover);
            }
        }
        // Moss: where it is damp, on what looks up or north, in the low
        // spots of the relief first.
        float upward = max(nGeom.y, 0.0);
        float north = max(-nGeom.z, 0.0);
        float mossWant = uBuildingLook.w * vChannels.b *
                         (0.35 + 0.8 * upward + 0.5 * north);
        if (mossWant > 0.03) {
            float field = 0.55 * noise3(vLocalPos * 0.9 + 91.0) +
                          0.45 * noise3(vLocalPos * 3.7 + 7.0);
            float cover = smoothstep(0.35, 0.75,
                                     mossWant * 1.5 - field * 0.7 -
                                         (base.height - 0.5) * 0.55);
            if (cover > 0.003) {
                Surface moss = sampleSurface(kBuildingMossLayer, planes);
                base.albedo = mix(base.albedo, moss.albedo * 0.8, cover);
                base.normal = mix(base.normal, moss.normal, cover * 0.7);
                base.orm = mix(base.orm, moss.orm, cover);
            }
        }
        // Water stains: the damp darkens, in streaks that run down.
        float streak = noise3(vec3(vLocalPos.x * 2.6, vLocalPos.y * 0.35,
                                   vLocalPos.z * 2.6));
        float stain = uBuildingLook2.y * vChannels.b *
                      smoothstep(0.35, 0.8, streak + vChannels.b * 0.5);
        albedo = base.albedo * mix(1.0, 0.52, clamp(stain, 0.0, 1.0));
        n = normalize(toWorld * base.normal);
        ao *= mix(1.0, base.orm.x, 0.8);
        roughness = base.orm.y;
        reliefHeight = base.height;
    }

    // Rain wets everything outside.
    albedo *= mix(1.0, 0.75,
                  clamp(uStormInfo.y, 0.0, 1.0) * (1.0 - uVegInfo.y));
    float ndl = dot(n, uSunDirection.xyz);
    float diffuse = stylizedDiffuse(ndl, max(ndl, 0.0));
    float shadow = stylizedShadow(shadowFactor(vWorldPos, nGeom)) * cloudVis *
                   reliefShadow;
    vec3 viewDir = normalize(uCameraPos.xyz - vWorldPos);
    vec3 halfDir = normalize(uSunDirection.xyz + viewDir);
    float spec = stylizedSpec(pow(max(dot(n, halfDir), 0.0),
                                  uStylizedSpecInfo.z),
                              uStylizedSpecInfo.y) *
                 uStylizedSpecInfo.x * diffuse * uAmbientColor.w *
                 (1.0 - roughness);
    // The mapped normal drives the direct terms; the GI keeps the
    // surface's own (the terrain's rule).
    // Indoors (uVegInfo.y = 1) the ambient is hemispheric, as in
    // mesh.frag: floors take the top light, ceilings the floor bounce.
    vec3 ambient = skyAmbient(nGeom, tl.z * cloudVis, tl.w * cloudVis);
    if (uVegInfo.y > 0.5) {
        float up = nGeom.y * 0.5 + 0.5;
        ambient *= mix(vec3(0.50, 0.42, 0.36), vec3(1.35, 1.30, 1.22), up);
    }
    vec3 lit = albedo *
               (screenGiAmbient(vWorldPos,
                                giAmbient(vWorldPos, nGeom,
                                          ambient * tl.y)) *
                    ao +
                uSunColor.rgb * ((diffuse + spec) * shadow * tl.x) +
                localLights(vWorldPos, n));
    // Alpha packs the relief for the screen-space displacement when
    // asked (0.5 flat .. ~0.99 crest), else the neutral 1.
    float alpha = uBuildingLook2.z > 0.5
                      ? 0.5 + clamp(reliefHeight, 0.0, 1.0) * 0.49
                      : 1.0;
    fragColor = vec4(applyFog(lit, vWorldPos, cloudVis), alpha);
}
