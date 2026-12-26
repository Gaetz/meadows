#version 460 core
#include "common.glsl"
#include "firemask.glsl"
#include "prop_encoding.glsl"

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;      // x = sway weight, y = height01
layout(location = 3) in vec3 aColor;
layout(location = 4) in vec4 aPosScale; // xyz = terrain point, w = scale
layout(location = 5) in vec4 aParams;   // x = yaw, y = tint, z = sway phase,
                                        // w = fade-end distance (m)

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vColor;
layout(location = 2) out vec3 vWorldPos;
layout(location = 3) out float vTint;
// Leaf-mask uv for cards; kNoCardUv = not a card (wood/lobes/rocks).
layout(location = 4) out vec2 vCardUv;
// Textured-prop uv (the instance flags the variant, its mesh uv is real
// texture coordinates); kNoPropUv = untextured.
layout(location = 5) out vec2 vPropUv;
// Bark (procedural trees): xyz = object-space position x scale (the
// triplanar domain — yaw-stable per instance), w = the bark lane
// (prop_encoding.glsl; flagged wood on non-card, non-textured vertices).
layout(location = 7) out vec4 vObjPos;
layout(location = 8) out vec3 vObjNormal;
// Height above the instance base — the ground-anchor blend (tree.frag).
layout(location = 6) out float vGroundDelta;
layout(location = 9) out float vBurn; // the fire's canopy burn at this tree
// Presence at the end of the reach (propPresence): tree.frag dithers the
// prop out by it under the dither handoff; 1 = untouched.
layout(location = 10) out float vPresence;

void main() {
    float yaw = aParams.x;
    float c = cos(yaw);
    float s = sin(yaw);
    vec3 local = vec3(aPos.x * c - aPos.z * s, aPos.y,
                      aPos.x * s + aPos.z * c);
    vec3 normal = vec3(aNormal.x * c - aNormal.z * s, aNormal.y,
                       aNormal.x * s + aNormal.z * c);

    // A sprig's card (TreeSpecies.hpp): a quad that stands in space, with
    // the picture of a leafy twig; its light is mostly the crown's there.
    bool sprig = isSprig(aUv);
    vec4 sprigAt = sprig ? sprigCorner(aUv) : vec4(0.0);
    float slot = sprigAt.x;
    // Textured prop: uv carries texture coords, so the sway weight comes
    // from the local height instead — base planted, tips ride the gust.
    // A RIGID prop (rocks, stumps: photogrammetry never waves) stays put.
    bool texturedProp = isTextured(aParams);
    float sway = texturedProp
                     ? (isRigid(aParams) ? 0.0
                                         : clamp(aPos.y * 1.2, 0.0, 0.8))
                 : sprig ? 0.55 + 0.35 * sprigAt.w
                            : aUv.x;

    // Distance fade, per category: trees carry to the fog line, rocks
    // and bushes bow out earlier. The prop keeps its size and dissolves
    // in the fragment (propPresence, prop_encoding.glsl).
    float fadeEnd = propFadeEnd(aParams);
    float dist = distance(aPosScale.xyz, uCameraPos.xyz);
    float presence = propPresence(fadeEnd, dist);
    float fade = 1.0;
    // Density ramp for the SHORT-REACH textured clutter (the grass
    // prefix idea, per instance): a stable hash key thins the field with
    // distance — near shows everything, far a deterministic subset. This
    // is what makes high near-field densities affordable. Long-reach
    // props (boulders, debris) are structural and never thin.
    if (texturedProp && fadeEnd < 150.0) {
        float thin = smoothstep(fadeEnd * 0.45, fadeEnd * 0.95, dist);
        if (fract(aParams.y * 61.7013) < thin) {
            fade = 0.0;
        }
    }
    // The fire: a scan that never sways (a stump, a stone) does not burn.
    float burn = texturedProp && isRigid(aParams)
                     ? 0.0
                     : plantBurnAt(isLowPlant(aParams), aPosScale.xz);
    if (texturedProp) {
        // A fern has no leaves to drop: it shrivels, as the grass does.
        float gone = abs(burn);
        local *= vec3(1.0 - 0.5 * gone, 1.0 - 0.85 * gone, 1.0 - 0.5 * gone);
        fade *= step(gone, 0.97);
    }
    vec3 world = aPosScale.xyz + local * (aPosScale.w * fade);

    // Gentle canopy sway: same gust field as the grass, scaled by the
    // per-vertex sway weight (trunk base stays planted).
    float gust = sin(uWindInfo.x * 1.1 + aParams.z +
                     (aPosScale.x + aPosScale.z * 0.7) * 0.05);
    world.xz += uWindDirInfo.xy * 0.96 *
                (gust * 0.07 * uWindInfo.y * sway * aPosScale.w * fade);

    if (sprig) { // each twig stirs on its own
        world += normal * (sin(uWindInfo.x * 2.3 + sprigAt.y * 1.7 +
                               aParams.z) *
                           0.018 * uWindInfo.y * sprigAt.w * aPosScale.w);
    }

    vCardUv = kNoCardUv;
    // Winter leaf fall: a per-card hash against (global fall x the
    // slot's seasonality) drops the card — deciduous crowns thin to
    // bare branches, evergreens (seasonality 0) keep every needle. The
    // shadow caster runs the SAME rule (shadow_prop.vert).
    // The fire's own leaf fall (chantier ESPRITS E3.e): a burnt tree's
    // canopy goes progressively, evergreen or not, and returns as the
    // cell regrows — the same collapse rule as winter.
    bool dropped = false;
    if (sprig) {
        float fall = max(uSeasonInfo.y * uLeafSeason[int(slot)].a, abs(burn));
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

    vPropUv = texturedProp ? aUv : kNoPropUv;
    // The bark lane packs flag + yaw — the frag needs the instance yaw
    // to move between world and object space for the triplanar
    // normal/parallax.
    bool bark = !sprig && !texturedProp && isBark(aUv);
    vObjPos = vec4(aPos * aPosScale.w, barkLane(bark, yaw));
    vObjNormal = aNormal;
    vNormal = normal;
    vColor = aColor;
    vTint = aParams.y;
    vWorldPos = world;
    vGroundDelta = world.y - aPosScale.y;
    vBurn = burn;
    // A far cliff (a sway lane far below any phase) fades IN instead, by
    // vertex, over the band before the near blocks it stands for begin to
    // fade out (farCliffFrom).
    if (aParams.z < -50.0) {
        float from = -aParams.z;
        float band = min(max(uVegInfo.w, 1.0), from * 0.14);
        presence = smoothstep(from - band, from,
                              distance(world.xz, uCameraPos.xz));
    }
    vPresence = presence;
    gl_Position = sprig && dropped ? vec4(2.0, 0.0, 2.0, 1.0) // off the screen
                                   : uViewProj * vec4(world, 1.0);
}
