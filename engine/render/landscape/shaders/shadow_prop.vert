#version 460 core
#include "common.glsl"
#include "firemask.glsl"
#include "prop_encoding.glsl"

// Mirrors tree.vert's placement (yaw, scale, distance fade, canopy sway) so
// shadows match the drawn geometry; lighting-only outputs dropped.
layout(location = 0) in vec3 aPos;
layout(location = 2) in vec2 aUv;      // x = sway weight
layout(location = 4) in vec4 aPosScale;
layout(location = 5) in vec4 aParams;

layout(std140, binding = 1) uniform ShadowUbo { mat4 uLightViewProj; };

// Leaf-mask uv for cards; kNoCardUv = not a card. The caster must cut the
// same holes as tree.frag or canopy shadows stay full rectangles.
layout(location = 0) out vec2 vCardUv;
layout(location = 1) out float vPresence; // see tree.vert

void main() {
    float yaw = aParams.x;
    float c = cos(yaw);
    float s = sin(yaw);
    vec3 local = vec3(aPos.x * c - aPos.z * s, aPos.y,
                      aPos.x * s + aPos.z * c);

    bool sprig = isSprig(aUv);
    vec4 sprigAt = sprig ? sprigCorner(aUv) : vec4(0.0);
    float slot = sprigAt.x;
    // Textured props: uv is texture coords, not a sway weight — every
    // textured CASTER is rigid (plants never cast).
    float sway = isTextured(aParams) ? 0.0 : (sprig ? 0.55 + 0.35 * sprigAt.w : aUv.x);

    float dist = distance(aPosScale.xyz, uCameraPos.xyz);
    // The textured plants never reach this caster — drawDepth skips
    // their families — but the mirror keeps the contract.
    float fadeEnd = propFadeEnd(aParams);
    float presence = propPresence(fadeEnd, dist);
    float fade = 1.0;
    // The PEBBLE family (kFamilies: castsShadow = false) casts no
    // shadow: drawDepth already skips its variant slots, so this scale
    // guard only reaches explicit (showcase) instances. Expressed as a
    // scale threshold because the instance stream carries no family:
    // pebbles scatter at 0.06-0.25, every casting family at 0.5 and up.
    fade *= step(0.35, aPosScale.w);
    vec3 world = aPosScale.xyz + local * (aPosScale.w * fade);

    float gust = sin(uWindInfo.x * 1.1 + aParams.z +
                     (aPosScale.x + aPosScale.z * 0.7) * 0.05);
    world.xz += uWindDirInfo.xy * 0.96 *
                (gust * 0.07 * uWindInfo.y * sway * aPosScale.w * fade);

    vCardUv = kNoCardUv;
    // Same leaf-fall rule as tree.vert (winter AND the fire's canopy
    // burn): bare crowns cast bare shadows.
    bool dropped = false;
    if (sprig) {
        float fall = max(uSeasonInfo.y * uLeafSeason[int(slot)].a,
                         abs(plantBurnAt(isLowPlant(aParams), aPosScale.xz)));
        if (fall > 0.0) {
            float h = fract(sin(dot(aPosScale.xyz + vec3(sprigAt.y),
                                    vec3(12.9898, 78.233, 45.164))) *
                            43758.5453);
            dropped = h < fall;
        }
    }
    if (sprig) {
        vCardUv = vec2((sprigAt.z + slot) / kPropCardSlotCount, sprigAt.w);
    }

    vPresence = presence;
    gl_Position = sprig && dropped ? vec4(2.0, 0.0, 2.0, 1.0) // off the map
                                   : uLightViewProj * vec4(world, 1.0);
}
