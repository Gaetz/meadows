// The fragment stage of every vegetation prop (tree.frag, prop_textured.frag,
// prop_stone.frag): one body, compiled once per KIND of surface. A draw is of
// one kind (VegetationSystem::surfaceOf), and a shader that carries the
// others' code pays for it on every leaf: registers, fetches, branches. The
// includer defines what its kind can meet:
//   PROP_CARDS     leaf cards (the other fragments of the mesh are wood)
//   PROP_TEXTURED  scans and plants with their own albedo and normal map
//   PROP_MATTER    flagged triplanar matter: bark, or stone
//   PROP_STONE     what settles on stone (snow, soil, moss, turf)
#include "compat.glsl"
#include "common.glsl"
#include "sky.glsl"
#include "view_util.glsl"
#include "prop_encoding.glsl"

layout(binding = 0) uniform sampler2D uLeafMask;
layout(binding = 1) uniform sampler2DArrayShadow uShadowMap;
// Vegetation-only samplers live on slots 12-14: the main pass keeps
// PASS-LEVEL groups resident (2 = cloud map, 4/5 = shade maps, 6 = key
// shadow, 7 = terrain light map, 11 = GI) — a veg group on those slots
// either reads them as its own texture (bark showed the light map's
// sky-aperture whites, re-baked with the sun: the "clouds on trunks")
// or stomps them for every later draw in the pass.
#if defined(PROP_TEXTURED) || defined(PROP_STONE)
layout(binding = 12) uniform sampler2D uPropNormal;
#endif
// Per-tree-slot bark (oak/spruce — the tree builder's pick), sampled
// triplanarly on flagged wood. uVegInfo.x gates it (0 until
// the scene loaded the textures). uBarkNrm packs nor_gl in RGB and the
// displacement in A — the LOW-POLY trunk carries its relief here.
#ifdef PROP_MATTER
layout(binding = 13) uniform sampler2D uBark;
layout(binding = 14) uniform sampler2D uBarkNrm;
#endif
// Region shading T0 (macro tint) — the ground-anchor blend below.
layout(binding = 4) uniform sampler2D uTerrainShade0;
// Region shading T1 (g = the biome's snow-line offset) — the snow on
// the generated rocks follows the ground's.
#ifdef PROP_STONE
layout(binding = 5) uniform sampler2D uTerrainShade1;
#endif
// The ground's splat arrays (albedo, normals), bound once per pass on
// units no other pass reads: the turfed parts of a masoned cliff wear
// the ground's own grass (terrain_grass.glsl).
#ifdef PROP_STONE
layout(binding = 17) uniform sampler2DArray uGroundSplat;
layout(binding = 18) uniform sampler2DArray uGroundSplatNormal;
#endif
#include "shadow.glsl"
#include "clouds.glsl"
#include "stylized.glsl"
#include "locallights.glsl"
#include "terrainlight.glsl"
layout(binding = 3) uniform sampler2D uScreenGi; // 14 = the bark's normals
#include "screengi_apply.glsl"
#include "sky_reflection.glsl"

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in float vTint;
layout(location = 4) in vec2 vCardUv;
layout(location = 5) in vec2 vPropUv;
layout(location = 6) in float vGroundDelta;
layout(location = 7) in vec4 vObjPos;
layout(location = 8) in vec3 vObjNormal;
layout(location = 9) in float vBurn;
layout(location = 10) in float vPresence;

layout(location = 0) out vec4 fragColor;

#ifdef PROP_MATTER
#include "prop_triplanar.glsl"
#endif
#ifdef PROP_STONE
#include "terrain_weights.glsl"
#include "terrain_zones.glsl"
#define GRASS_SPLAT uGroundSplat
#define GRASS_SPLAT_NORMAL uGroundSplatNormal
#include "terrain_grass.glsl"
#include "prop_rock.glsl"
#endif

void main() {
    // End-of-reach handoff to the far impostor: a screen-dither dissolve
    // (depth writes kept, no blending); far_tree.frag keeps the
    // complementary pixels of the same noise.
#ifndef PROP_SOLID
    if (vPresence < 1.0 && vPresence <= ignJitter(gl_FragCoord.xy)) {
        discard;
    }
#endif
    // A sprig's card: the leaves of its picture, each with its own shade.
    float leafShade = 1.0;
    vec3 baseColor = vColor;
#ifdef PROP_CARDS
    if (hasCardUv(vCardUv)) {
        if (vBurn > 0.98) {
            discard; // a consumed canopy: nothing left of the card
        }
        vec3 mask3 = texture(uLeafMask, vCardUv, uAaInfo.z).rga;
        vec2 mask = mask3.xz;
        int slot = int(clamp(floor(vCardUv.x * kPropCardSlotCount), 0.0,
                             kPropCardSlotCount - 1.0));
        vec4 own = uLeafColour[slot];
        float lod = textureQueryLod(uLeafMask, vCardUv).x + uAaInfo.z;
        if (mask.y < sprigBar(lod)) {
            discard;
        }
        leafShade = mix(0.4, 1.4, mask.x);
        // Season: mix toward the slot's autumn tint, weighted by its
        // seasonality — evergreens stay green.
        vec4 season = uLeafSeason[slot];
        // Burning leaves russet like autumn first (evergreen or not),
        // over the first 40 % of the burn, then char below.
        float russet = max(uSeasonInfo.x * season.a, clamp(vBurn * 2.5, 0.0, 1.0));
        // A sprig's vertices carry the shade of the crown, over the colour
        // of the species; the twig in its picture is wood.
        baseColor = vColor * mix(mix(own.rgb, season.rgb, russet),
                                 vec3(0.06, 0.045, 0.03), mask3.y);
    }
#endif
    // A burning / burnt tree chars: the russet leaves that remain go
    // dark before they fall, the wood blackens.
    const vec3 kChar = vec3(0.05, 0.045, 0.04);
    float burnt = abs(vBurn);
#ifdef PROP_CARDS
    if (hasCardUv(vCardUv)) {
        burnt = vBurn; // new leaves are green
    }
#endif
#ifdef PROP_TEXTURED
    burnt = vBurn;
#endif
    float charred = clamp((burnt - 0.35) * 1.6, 0.0, 0.92);
    baseColor = mix(baseColor, kChar, charred);

    // SSDM relief packed in alpha. NEUTRAL is 0.745 — the decode
    // centers at mid height ((a-0.5)*2 - 0.5): packing "flat" at 0.5
    // decoded as a FULL PIT and every neutral prop dug itself in by
    // amp/2 (the "ça rentre" bug). Bark and disp-mapped props write
    // their real height.
    float reliefA = 0.745;
    // Textured prop (docs/PAYSAGE.md §1.7 palier 2): group 1 holds the
    // variant's albedo instead of the leaf atlas; alpha cutout at 0.5
    // (opaque scans never discard — their alpha is solid 1). The normal
    // map perturbs through a derivative cotangent frame (no mesh
    // tangents needed — Schüler's trick).
    vec3 shadeN = normalize(vNormal);
#ifdef PROP_TEXTURED
    if (hasPropUv(vPropUv)) {
        vec4 texel = texture(uLeafMask, vPropUv, uAaInfo.z);
        if (texel.a < 0.5) {
            discard;
        }
        // A burning plant dries to straw, then chars.
        baseColor = mix(texel.rgb * vColor,
                        dot(texel.rgb, vec3(0.4)) * vec3(1.3, 0.85, 0.35),
                        clamp(vBurn * 2.5, 0.0, 1.0));
        baseColor = mix(baseColor, kChar, charred);
        vec4 texN = texture(uPropNormal, vPropUv, uAaInfo.z);
        // Scanned props with a merged displacement carry their SSDM
        // height in the normal's alpha (255 = none — the guard).
        if (texN.a < 0.995) {
            reliefA = 0.5 + texN.a * 0.49;
        }
        vec3 nTex = texN.xyz * 2.0 - 1.0;
        vec3 dp1 = dFdx(vWorldPos);
        vec3 dp2 = dFdy(vWorldPos);
        vec2 duv1 = dFdx(vPropUv);
        vec2 duv2 = dFdy(vPropUv);
        vec3 dp2perp = cross(dp2, shadeN);
        vec3 dp1perp = cross(shadeN, dp1);
        vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
        vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
        float invmax =
            inversesqrt(max(dot(T, T), dot(B, B)) + 1.0e-10);
        shadeN = normalize(mat3(T * invmax, B * invmax, shadeN) * nTex);
    }
#endif

    // Triplanar matter on flagged vertices (bark of the procedural wood,
    // stone of the generated rocks): prop_triplanar.glsl. A zero tile
    // density = the slot's material is not resident.
#ifdef PROP_MATTER
    bool matter = hasBark(vObjPos.w) && uVegInfo.x > 0.5 &&
                  uBarkTintTile.w > 0.0;
    float matterHeight = 0.5;
    if (matter) {
        matterHeight = triplanarMatter(baseColor, shadeN);
        reliefA = 0.5 + clamp(matterHeight, 0.0, 1.0) * 0.49;
    }
#endif

    // Per-instance hue roll: some trees lean yellow-green, some deep
    // green. FOLIAGE only — on wood it shifted the bark texture's hue.
    vec3 hueRoll = hasBark(vObjPos.w)
                       ? vec3(1.0)
                       : mix(vec3(0.85, 1.0, 0.75),
                             vec3(1.1, 1.0, 1.15), vTint);
    vec3 albedo = leafShade * baseColor * hueRoll;
    // What settles on a rock's ledges: snow, soil, moss (prop_rock.glsl).
#ifdef PROP_STONE
    if (matter && uMatter.x > 0.5) {
        albedo = rockDeposits(albedo, shadeN, normalize(vNormal),
                              vWorldPos, matterHeight);
    }
#endif

    // Ground anchor (the Battlefront contract, docs/PAYSAGE.md §1.7): the
    // base 0..0.4 m of every prop fades toward the terrain's macro tint —
    // rocks and trunks sit IN the ground instead of on it. Strength
    // follows the terrain's own tint knob (uSplatDetailInfo.y).
    vec2 anchorUv = (vWorldPos.xz - uTerrainShadeMapInfo.xy) *
                        uTerrainShadeMapInfo.z +
                    0.5;
    if (uTerrainShadeMapInfo.w > 0.5 &&
        all(greaterThan(anchorUv, vec2(0.0))) &&
        all(lessThan(anchorUv, vec2(1.0)))) {
        // A stone of the ground itself has the tint already, and its
        // mesh has no base to anchor.
        float anchor = (1.0 - smoothstep(0.05, 0.4, vGroundDelta)) *
                       max(uSplatDetailInfo.y, 0.35)
#ifdef PROP_STONE
                       * (matter ? 1.0 - uMatter2.w : 1.0)
#endif
            ;
        albedo = mix(albedo,
                     albedo * texture(uTerrainShade0, anchorUv).rgb,
                     anchor);
    }

    albedo *= cascadeDebugTint(vWorldPos);
    vec3 n = shadeN;
    // Classic mode: wrap diffuse (soft-GI feel). Stylized mode: the shared
    // BotW step ramp — flat lit/shade plateaus over the faceted masses.
    float ndl = dot(n, uSunDirection.xyz);
    float wrap = clamp((ndl + 0.4) / 1.4, 0.0, 1.0);
    float diffuse = stylizedDiffuse(ndl, wrap);
    float cloudVis = cloudShadowFactor(vWorldPos);
    float shadow = stylizedShadow(shadowFactor(vWorldPos, n)) * cloudVis;
    // The terrain light map, as the ground the tree stands on reads it:
    // a mountain's long shadow falls on the canopy too, a valley floor's
    // trees get its narrower sky and the light its slopes send back.
    vec4 tl = terrainLight(vWorldPos);
    shadow *= tl.x;
    vec3 sky = surfaceSkyAmbient(n, tl, cloudVis);
    vec3 indirect = screenGiAmbient(vWorldPos, sky);
    vec3 lit = albedo * (indirect + uSunColor.rgb * (diffuse * shadow));
    if (uReflectInfo.x + uReflectInfo.y > 0.0) {
        // Leaves are waxed; bark, stone and soil are not.
        float roughness = 0.8;
#ifdef PROP_CARDS
        bool leaf = hasCardUv(vCardUv);
        // A sprig is many leaves turned every way: its gloss is spread.
        roughness = leaf ? 0.85 : roughness;
        // A leaf between the eye and the sun lights up from inside.
        if (leaf) {
            float facing = clamp(
                dot(normalize(vWorldPos - uCameraPos.xyz), uSunDirection.xyz),
                0.0, 1.0);
            lit += albedo * vec3(1.0, 1.0, 0.35) * uSunColor.rgb *
                   (0.6 * facing * facing * facing * shadow * uReflectInfo.z);
        }
#endif
        roughness = mix(roughness, 0.3, 0.7 * clamp(uStormInfo.y, 0.0, 1.0));
        lit += skyReflection(vWorldPos, n, roughness, tl, cloudVis, indirect,
                             sky, shadow);
    }
    // Stepped rim against the sky — canopies pop off the
    // background (moved here from the removed leaf-card pass).
    lit += albedo * stylizedRim(n, vWorldPos) * uSunColor.rgb * shadow;
    // Direct local lights, CLUSTERED PATH ONLY (docs/RENDERING.md §5 B4):
    // trunks and canopies catch the torch below them. The reflection
    // pass leaves the flag off and skips this for free.
    if (uClusterInfo.x > 0.5) {
        lit += albedo * localLights(vWorldPos, n);
    }

    fragColor = vec4(applyFog(lit, vWorldPos, cloudVis), reliefA);
}
