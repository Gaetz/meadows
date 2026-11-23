#version 460 core
#include "common.glsl"
#include "firescorch.glsl"
#include "pathmap.glsl"

// The SimonDev Quick_Grass
// model (github.com/simondevyoutube/Quick_Grass), ported from three.js to
// our instanced scatter. Every
// shaping constant lives in the FrameUbo (uGrassShapeInfo/uGrassLod-
// Info/uGrass*Color), driven live from the render panel's "Grass"
// category. Per blade:
//  - SHAPE: 6-segment strip, width tapered 1-t^2 (rounded tip) near,
//    linear far; the blade ARCS forward by rotating each vertex around
//    the blade's side axis by an angle growing with eased height.
//  - WIND: two independent noises — a slow DIRECTION field (gusts change
//    heading) and a busier STRENGTH field eased so gusts bite, lulls rest.
//  - VIEW-SPACE THICKENING: blades seen edge-on widen (easeOut^4) so the
//    meadow never dissolves into hairlines.
//  - NORMALS: two per blade, the curve normal rotated ±54° around the
//    blade axis, blended across the width in the fragment; both pulled
//    toward the GROUND normal (fully far; the near blade share is the
//    uGrassShadeInfo.z knob, 0 = blades light exactly like the ground)
//    — the BotW "meadow lights as one surface" grounding.
//  - COLOR: the ground albedo baked at the root (one color source with
//    the terrain splat), gentle base -> tip ramp (easeIn^4), whole-blade
//    brightness hash (some blades simply lighter — the BotW read); far
//    LOD flattens to a cheap linear ramp.
//
// KEPT CONTRACTS (do not break):
//  - density-LOD clip: instances are SORTED by aParams.y; the curve here
//    must stay identical to GrassSystem::draw()'s prefix cut (both read
//    the same tuning: uGrassLodInfo here, renderTuning there).
//  - the distance fade (uGrass*Color.w) matches draw()'s fadeEnd cull.
//  - uGrassBendInfo player push.

layout(location = 0) in vec2 aBlade;    // x = side [-1,1], y = t [0,1]
layout(location = 2) in vec4 aPosScale; // xyz = terrain point, w = height scale
layout(location = 3) in vec4 aParams;   // x = yaw, y = keep key (sorted),
                                        // z = tint jitter, w = lean
layout(location = 4) in vec4 aGroundNormal; // xyz = terrain normal at root
// x = species index (uGrassSpecies* tables), y = clump shade, zw free.
layout(location = 1) in vec4 aSpecies;

layout(location = 0) out vec3 vColor;
layout(location = 1) out float vT;
layout(location = 2) out float vXSide;  // 0..1 across the blade width
layout(location = 3) out float vLodOut; // high-detail fade-out [0,1]
layout(location = 4) out vec3 vNormal1;
layout(location = 5) out vec3 vNormal2;
layout(location = 6) out vec3 vWorldPos;

// Lattice hash on a 256-cell torus: the inputs are world metres scaled
// and the wind clock, both climbing into the thousands, where a float
// fract of (p * 435) keeps a few bits and the field steps ("snaps")
// instead of flowing. Wrapped, every cell hashes at full precision and
// the noise tiles every 256 cells.
float hash21(vec2 p) {
    p = mod(p, 256.0);
    p = fract(p * vec2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return fract((p.x + p.y) * p.x);
}
float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 s = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash21(i), hash21(i + vec2(1, 0)), s.x),
               mix(hash21(i + vec2(0, 1)), hash21(i + vec2(1, 1)), s.x),
               s.y);
}
mat3 rotAxis(vec3 axis, float angle) {
    float s = sin(angle), c = cos(angle);
    float oc = 1.0 - c;
    return mat3(oc * axis.x * axis.x + c,
                oc * axis.x * axis.y + axis.z * s,
                oc * axis.z * axis.x - axis.y * s,
                oc * axis.x * axis.y - axis.z * s,
                oc * axis.y * axis.y + c,
                oc * axis.y * axis.z + axis.x * s,
                oc * axis.z * axis.x + axis.y * s,
                oc * axis.y * axis.z - axis.x * s,
                oc * axis.z * axis.z + c);
}
mat3 rotX(float angle) {
    float s = sin(angle), c = cos(angle);
    return mat3(1.0, 0.0, 0.0, 0.0, c, s, 0.0, -s, c);
}
// Exact sRGB decode — the root albedo is packed as display-space bytes
// (GrassSystem's bake) and must land in linear exactly like the terrain's
// sRGB-sampled splat, or the raccord breaks.
vec3 srgbToLinear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)),
               step(0.04045, c));
}

void main() {
    // Density-LOD clip — SAME curve as GrassSystem::draw()'s prefix cut.
    float dist = distance(aPosScale.xyz, uCameraPos.xyz);
    float thin = smoothstep(uGrassLodInfo.x, uGrassLodInfo.y, dist);
    float density = mix(1.0, uGrassLodInfo.z, thin);
    if (aParams.y * 0.15915494 > density) {
        gl_Position = vec4(2.0, 0.0, 2.0, 1.0); // off-clip, zero raster
        return;
    }

    float t = aBlade.y;
    vT = t;
    vXSide = aBlade.x * 0.5 + 0.5;
    float lodOut = smoothstep(uGrassShapeInfo.z, uGrassShapeInfo.w, dist);
    vLodOut = lodOut;

    // Species (per clump, GrassSpecies.hpp): shape scales + tints from
    // the FrameUbo tables. Height was applied at scatter (table x lane).
    int species = clamp(int(aSpecies.x + 0.5), 0, kGrassSpeciesCount - 1);
    vec4 spShape = uGrassSpeciesShape[species];

    // ONE per-blade brightness (stable: seeded by the root position) —
    // whole blades read lighter or darker, never a vertical jitter
    // (the BotW meadow: uniform blades, some simply brighter). The clump
    // shade multiplies on top: whole tufts read lighter or darker.
    float bladeBright = mix(uGrassBladeInfo.x, uGrassBladeInfo.y,
                            hash21(aPosScale.xz * 3.17)) *
                        aSpecies.y;

    // Distance fade: blades sink into the ground (matches draw()'s cull),
    // STAGGERED per blade by its uniform keep key — the ring edge
    // dissolves stochastically instead of moving as one wall. Every blade
    // is fully sunk by uGrassTipTint.w, so draw()'s cull still matches.
    float fadeKey = fract(aParams.y * 0.15915494);
    float fadeSpan = uGrassTipTint.w - uGrassBaseTint.w;
    float fadeStart = uGrassBaseTint.w + fadeKey * 0.7 * fadeSpan;
    float fade = 1.0 - smoothstep(fadeStart, uGrassTipTint.w, dist);
    float height = uGrassShapeInfo.x * aPosScale.w * fade;
    // The burn front: blades shrivel as their cell chars (the fragment
    // culls them past the threshold).
    float fireCharred, fireGlow;
    fireFront(aPosScale.xz, fireCharred, fireGlow);
    height *= 1.0 - 0.8 * fireBurn(fireCharred, fireGlow);
    // A trodden path (pathmap.glsl): no blade on the bare strip, short
    // ones on its verge and on the ribbon between the wheel tracks. Each
    // blade reads the border a little off its place, so the meadow's
    // edge is ragged, never a mown line.
    vec2 pathS = pathAt(aPosScale.xz);
    if (pathS.y > 0.001) {
        float hw = pathHalfWidth(aPosScale.xz, pathS.y);
        float d = pathBorderDistance(aPosScale.xz, pathS.x) +
                  (hash21(aPosScale.xz * 5.71) - 0.5) * 0.6;
        float bare = 1.0 - smoothstep(hw - 0.2, hw + 0.4, d);
        float ribbon = pathCentreRibbon(aPosScale.xz, pathS.x);
        float verge = 1.0 - smoothstep(hw, hw + uPathLook.y, d);
        float keep = max(max(1.0 - bare, 0.35 * ribbon),
                         0.5 * pathRegrowth(aPosScale.xz)) *
                     mix(1.0, 0.5, verge);
        height *= mix(1.0, keep,
                      pathEndGate(aPosScale.xz, pathS.y) * uPathLook2.z);
    }

    // Player push: compute from the root before shaping.
    float push = 0.0;
    vec2 pushDir = vec2(0.0);
    if (uGrassBendInfo.w > 0.0) {
        vec2 away = aPosScale.xz - uGrassBendInfo.xy;
        float d = length(away);
        if (d < uGrassBendInfo.w &&
            abs(aPosScale.y - uGrassBendInfo.z) < 2.0) {
            push = 1.0 - d / uGrassBendInfo.w;
            push *= push;
            pushDir = away / max(d, 0.05);
            height *= 1.0 - push * 0.45; // squash under the step
        }
    }

    // Width: near taper blends rounded (1 - t^2) vs pointed (1 - t) by
    // the species profile; linear far. Per-blade width jitter; wider
    // blades compensate the far density floor.
    float nearTaper = mix(1.0 - t, 1.0 - t * t, spShape.w);
    float taper = mix(nearTaper, 1.0 - t, lodOut);
    float halfWidth = uGrassShapeInfo.y * spShape.y *
                      mix(0.7, 1.3, aParams.z) *
                      (1.0 + thin * uGrassLodInfo.w);

    // WIND — the reference's two-noise model on our shared wind clock.
    float dirNoise = vnoise(aPosScale.xz * 0.05 + uWindInfo.x * 0.05);
    float windAngle = atan(uWindDirInfo.y, uWindDirInfo.x) +
                      (dirNoise * 2.0 - 1.0) * 0.9; // around the weather's heading
    // The lean rotates AROUND this axis, so it is the wind's perpendicular:
    // up tilts toward (axis.z, -axis.x) = the heading itself.
    vec3 windAxis = vec3(-sin(windAngle), 0.0, cos(windAngle));
    float gustNoise = vnoise(aPosScale.xz * 0.25 + uWindInfo.x);
    float windLean = mix(0.25, 1.0, gustNoise);
    windLean = windLean * windLean * 1.25 * t * uWindInfo.y;

    // Per-blade lean + the slow "breathing" wobble.
    float leanAnim =
        (vnoise(vec2(uWindInfo.x * 0.35) + aPosScale.xz * 137.423) * 2.0 -
         1.0) * 0.1;
    float lean = mix(0.15, 0.45, aParams.w) * spShape.z + leanAnim;

    // Blade frame: local x = width, y = up, faces +Z before yaw.
    mat3 grassMat = rotAxis(windAxis, -windLean) *
                    rotAxis(vec3(0.0, 1.0, 0.0), aParams.x);

    // View-space thickening: widen edge-on blades (reference curve).
    vec3 faceNormal = grassMat * vec3(0.0, 0.0, 1.0);
    vec3 viewDirXZ =
        normalize(vec3(uCameraPos.x - aPosScale.x, 0.0,
                       uCameraPos.z - aPosScale.z));
    float viewDot =
        abs(dot(normalize(vec3(faceNormal.x, 0.0, faceNormal.z)), viewDirXZ));
    float thicken = (1.0 - pow(viewDot, 4.0)); // easeOut(1-viewDot, 4)
    thicken *= smoothstep(0.0, 0.2, viewDot);
    halfWidth *= 1.0 + thicken * 0.6;

    // The forward ARC: each vertex rotates around the blade side axis by
    // an angle growing with eased height (easeIn^2 near, linear far).
    float easedT = mix(t * t, t, lodOut);
    float curve = -lean * easedT;
    vec3 local = vec3(aBlade.x * halfWidth * taper, t * height, 0.0);
    local = rotX(curve) * local;
    vec3 world = aPosScale.xyz + grassMat * local;
    world.xz += pushDir * (push * 0.9 * t * height); // player push

    // Rounded normals: the curved face normal rotated ±54° around the
    // blade axis, blended across the width in the fragment; both pulled
    // toward the GROUND normal (dominant far — the BotW grounding).
    vec3 nLocal = rotX(curve) * vec3(0.0, 0.0, 1.0);
    vec3 n1 = grassMat * (rotAxis(vec3(0.0, 1.0, 0.0), 0.94) * nLocal);
    vec3 n2 = grassMat * (rotAxis(vec3(0.0, 1.0, 0.0), -0.94) * nLocal);
    float bladeRatio = (1.0 - lodOut) * uGrassShadeInfo.z;
    vNormal1 = normalize(mix(aGroundNormal.xyz, n1, bladeRatio));
    vNormal2 = normalize(mix(aGroundNormal.xyz, n2, bladeRatio));

    // COLOR — the blade INHERITS the ground albedo baked at its root
    // (aGroundNormal.w: packed sRGB bytes, one color source with the
    // terrain splat — ground blotches tint the blades above them, and
    // the distance fade dissolves into the terrain seamlessly). The
    // panel tints multiply it in a GENTLE base->tip ramp (easeIn^4);
    // the blade stays near-uniform — variation is PER BLADE
    // (bladeBright), never along the height.
    vec3 ground =
        srgbToLinear(unpackUnorm4x8(floatBitsToUint(aGroundNormal.w)).rgb);
    vec3 base = ground * uGrassBaseTint.rgb * uGrassSpeciesBase[species].rgb;
    vec3 tip = ground * uGrassTipTint.rgb * uGrassSpeciesTip[species].rgb;
    float ramp = t * t * t * t;
    vec3 highColor = mix(base, tip, ramp) * bladeBright;
    vec3 lowColor = mix(base, tip, t);
    vColor = mix(highColor, lowColor, lodOut);

    vWorldPos = world;
    gl_Position = uViewProj * vec4(world, 1.0);
}
