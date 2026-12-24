#version 460 core
#include "common.glsl"
#include "firescorch.glsl"
#include "pathmap.glsl"

// One tuft of the meadow (GrassSystem): fine blades fanning out of a root,
// and on some an ear, a plume, a flower or a cattail. The instance says where,
// how tall, of which species and over which ground; the species tables
// (uGrassSpecies*) say the rest; what makes one blade not the next comes from
// a hash of the root and the blade's number.
//
// KEPT CONTRACTS (do not break):
//  - density-LOD clip: instances are SORTED by their key; the curve here must
//    stay identical to GrassSystem::draw()'s prefix cut (both read the same
//    tuning: uGrassLodInfo here, renderTuning there).
//  - the distance fade (uGrass*Tint.w, uGrassBladeInfo.z for the turf)
//    matches draw()'s cull.
//  - bladeKept(): the blades the next mesh lacks are gone by the distance it
//    takes over at (TuftMeshes).
//  - no discard, here or in grass.frag: it would keep a tiled GPU from
//    skipping the hidden blades of every meadow.

layout(location = 0) in vec4 aBlade; // x, y = side [-1,1] and height [0,1]
                                     // (rosette: a unit circle's point),
                                     // z = blade number (rim: parity),
                                     // w = 0 blade, 1 rim, 2 heart
layout(location = 1) in vec4 aRoot;   // xyz = ground, w = tuft height (m)
layout(location = 2) in vec4 aPacked; // GrassSystem::Instance::packed

layout(location = 0) out vec3 vColor;
layout(location = 1) out float vT;
layout(location = 2) out float vLodOut; // high-detail fade-out [0,1]
layout(location = 3) out vec3 vNormal;
layout(location = 4) out vec3 vWorldPos;
// The fire at the root (firescorch.glsl): x = charred, y = glow.
layout(location = 5) out vec2 vFire;

#include "noise2d.glsl"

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

// Exact sRGB decode: the root's colour must land in linear exactly like the
// terrain's sRGB-sampled splat, or grass and ground part ways.
vec3 srgbToLinear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)),
               step(0.04045, c));
}

// Four numbers in [0,1) out of an integer seed.
vec4 hash4(uint seed) {
    uint a = seed * 0x7feb352du;
    a ^= a >> 15u;
    a *= 0x846ca68bu;
    a ^= a >> 16u;
    uint b = a * 0x9e3779b9u;
    b ^= b >> 13u;
    return vec4(a & 0xffffu, a >> 16u, b & 0xffffu, b >> 16u) / 65536.0;
}

// GrassSystem.cpp's kDistantShare.
const float kDistantShare = 0.4;

const vec4 kNowhere = vec4(2.0, 0.0, 2.0, 1.0); // off-clip, zero raster

// How much of a blade stands at a distance: tufts lose their blades one group
// after the other, those left growing wider for them.
float bladeKept(float number, float dist, bool turf) {
    if (turf) {
        return number < 5.5 ? 1.0 : 1.0 - smoothstep(5.0, 10.0, dist);
    }
    return number < 0.5   ? 1.0
           : number < 1.5 ? 1.0 - smoothstep(55.0, 75.0, dist)
           : number < 3.5 ? 1.0 - smoothstep(24.0, 40.0, dist)
                          : 1.0 - smoothstep(9.0, 16.0, dist);
}

void main() {
    // --- the instance
    uint albedoBits = uint(aPacked.x);
    uint normalBits = uint(aPacked.y);
    uint keyBits = uint(aPacked.z);
    uint traits = uint(aPacked.w);
    float key = float(keyBits & 4095u) / 4096.0;
    float jitter = float(keyBits >> 12u) / 4096.0;
    int species = int(traits & 15u);
    bool bears = (traits & 16u) != 0u;
    bool nearPath = (traits & 32u) != 0u;
    bool turf = (traits & 64u) != 0u;
    float shade = float((traits >> 7u) & 255u) / 255.0;
    float leanShare = float((traits >> 15u) & 255u) / 255.0;

    bool rosette = aBlade.w > 0.5;
    float dist = distance(aRoot.xyz, uCameraPos.xyz);
    float thin = turf ? 0.0
                      : smoothstep(uGrassLodInfo.x, uGrassLodInfo.y, dist);
    float sparse =
        turf ? 0.0 : smoothstep(uGrassLodInfo.y,
                          max(uGrassBaseTint.w, uGrassLodInfo.y + 1.0), dist);
    float kept = rosette ? 1.0 : bladeKept(aBlade.z, dist, turf);
    // Density-LOD clip — SAME curve as GrassSystem::draw()'s prefix cut.
    if (key > mix(1.0, uGrassLodInfo.z, thin) *
                  mix(1.0, kDistantShare, sparse) || kept <= 0.0 ||
        (rosette && !bears)) {
        gl_Position = kNowhere;
        return;
    }
    vec4 shape = uGrassSpeciesShape[species];
    float lodOut = smoothstep(uGrassShapeInfo.z, uGrassShapeInfo.w, dist);

    // --- how tall
    // Tufts sink into the ground at the end of their reach, each at its own
    // distance: the ring's edge dissolves instead of moving as one wall.
    float reach = turf ? uGrassBladeInfo.z : uGrassTipTint.w;
    float fadeFrom = turf ? reach * 0.55 : uGrassBaseTint.w;
    fadeFrom += jitter * 0.7 * (reach - fadeFrom);
    float height = uGrassShapeInfo.x * aRoot.w *
                   (1.0 - smoothstep(fadeFrom, reach, dist));
    // The burn front: tufts shrivel as their cell chars, then are gone.
    float fireCharred, fireGlow;
    fireFront(aRoot.xz, fireCharred, fireGlow);
    float fireBurnt = fireBurn(fireCharred, fireGlow);
    vFire = vec2(fireCharred, fireGlow);
    height *= 1.0 - 0.8 * fireBurnt;
    // A trodden path (pathmap.glsl): nothing on the bare strip, short blades
    // on its verge and on the ribbon between the wheel tracks. Each tuft
    // reads the border a little off its place: ragged, never a mown line.
    if (nearPath) {
        vec2 pathS = pathAt(aRoot.xz);
        if (pathS.y > 0.001) {
            float hw = pathHalfWidth(aRoot.xz, pathS.y);
            float d = pathBorderDistance(aRoot.xz, pathS.x) +
                      (hash21(aRoot.xz * 5.71) - 0.5) * 0.6;
            float bare = 1.0 - smoothstep(hw - 0.2, hw + 0.4, d);
            float ribbon = pathCentreRibbon(aRoot.xz, pathS.x);
            float verge = 1.0 - smoothstep(hw, hw + uPathLook.y, d);
            float keep = max(max(1.0 - bare, 0.35 * ribbon),
                             0.5 * pathRegrowth(aRoot.xz)) *
                         mix(1.0, 0.5, verge);
            height *= mix(1.0, keep,
                          pathEndGate(aRoot.xz, pathS.y) * uPathLook2.z);
        }
    }
    float push = 0.0;
    vec2 pushDir = vec2(0.0);
    if (uGrassBendInfo.w > 0.0) {
        vec2 away = aRoot.xz - uGrassBendInfo.xy;
        float d = length(away);
        if (d < uGrassBendInfo.w && abs(aRoot.y - uGrassBendInfo.z) < 2.0) {
            push = 1.0 - d / uGrassBendInfo.w;
            push *= push;
            pushDir = away / max(d, 0.05);
            height *= 1.0 - push * 0.45; // squash under the step
        }
    }
    if (height < 0.004 || fireBurnt > uFireCharInfo.w) {
        gl_Position = kNowhere;
        return;
    }

    // --- this blade
    // The rosette sits on blade 0: the same numbers must place both.
    float number = rosette ? 0.0 : aBlade.z;
    uint seed = floatBitsToUint(aRoot.x) ^ (floatBitsToUint(aRoot.z) * 0x68e31da4u);
    vec4 h = hash4(seed + uint(number) * 0x9e3779b9u);
    vec4 g = hash4(seed * 31u + uint(number) * 0x85ebca6bu + 7u);
    float around = h.x * 6.2831853;
    vec2 out2 = vec2(cos(around), sin(around));
    vec2 offset = out2 * (shape.y * sqrt(h.y));
    vec3 ground = vec3(0.0);
    ground.x = float(normalBits & 4095u) / 4095.0 * 2.0 - 1.0;
    ground.z = float(normalBits >> 12u) / 4095.0 * 2.0 - 1.0;
    ground.y = sqrt(max(1.0 - dot(ground.xz, ground.xz), 0.04));
    vec3 root = aRoot.xyz +
                vec3(offset.x, -dot(ground.xz, offset) / ground.y, offset.y);
    // The one that bears stands the tallest.
    float tall = height * (number < 0.5 && bears ? 1.05
                           : turf                ? mix(0.65, 1.0, h.z)
                                                 : mix(0.65, 1.0, h.z)) *
                 kept;
    float t = rosette ? 1.0 : aBlade.y;
    float side = rosette ? 0.0 : aBlade.x;

    // Blades of a short tuft are finer: the width follows the height, or a
    // small one reads as a spatula. The mass those gone at this distance had
    // goes to those left.
    float massLeft = turf ? 1.0 + 0.8 * smoothstep(5.0, 10.0, dist)
                          : 1.0 + 0.45 * smoothstep(9.0, 16.0, dist) +
                                0.85 * smoothstep(24.0, 40.0, dist) +
                                0.7 * smoothstep(55.0, 75.0, dist);
    float halfWidth = shape.x * uGrassShapeInfo.y * mix(0.7, 1.25, g.x) *
                      massLeft * (1.0 + thin * uGrassLodInfo.w) *
                      (1.0 + 0.4 * sparse);
    // Never thinner than the screen can show (60 degrees of view).
    halfWidth = max(halfWidth, dist * 0.55 * uScreenInfo.w);
    float roundness = uGrassSpeciesBase[species].w;
    float pointed = 1.0 - t * t * (0.6 + 0.4 * t);
    float leaf = sqrt(max(sin(3.14159 * (0.08 + 0.92 * t)), 0.0));
    halfWidth *= mix(pointed, leaf, roundness);

    // --- the wind: a slow field turns it, a busier one makes its gusts
    float heading = atan(uWindDirInfo.y, uWindDirInfo.x) +
                    (vnoise(aRoot.xz * 0.05 + uWindInfo.x * 0.05) * 2.0 - 1.0) *
                        0.9;
    float gust = mix(0.25, 1.0, vnoise(aRoot.xz * 0.25 + uWindInfo.x));
    float bend = gust * gust * 1.25 * t * uWindInfo.y * (1.0 - shape.w);
    // Each blade breathes on its own.
    float breath = sin(uWindInfo.x * (1.3 + g.y) + g.z * 6.28) * 0.05 *
                   (1.0 - shape.w);
    // Lean outward, more or less: a tuft opens.
    float lean = shape.z * mix(0.25, 1.0, g.w) * mix(0.75, 1.25, leanShare);
    if (number < 0.5 && bears) {
        lean *= 0.35; // a stalk stands under its head
    }
    lean += breath;
    float curl = lean * mix(t * t, t, 0.35);
    // The blade's own frame: `across` its width, bending toward `forward`.
    float facing = around + (g.y - 0.5) * 1.8;
    vec3 forward = vec3(cos(facing), 0.0, sin(facing));
    vec3 across = vec3(-forward.z, 0.0, forward.x);
    // Seen edge-on it widens, so a meadow never dissolves into hairlines.
    vec2 toEye = normalize(uCameraPos.xz - aRoot.xz + 1.0e-4);
    float edge = abs(dot(forward.xz, toEye));
    halfWidth *= 1.0 + 0.5 * (1.0 - edge * edge);

    mat3 windTurn =
        rotAxis(vec3(-sin(heading), 0.0, cos(heading)), -bend);
    vec3 spine = (forward * sin(curl) + vec3(0.0, cos(curl), 0.0)) * (t * tall);
    vec3 along = normalize(forward * sin(curl + lean * t * 0.8) +
                           vec3(0.0, cos(curl + lean * t * 0.8), 0.0));
    vec3 world = root + windTurn * (spine + across * (side * halfWidth));
    world.xz += pushDir * (push * 0.9 * t * tall);

    // --- colour: the ground's, shifted by the species, dark at the foot
    vec3 groundColour = srgbToLinear(
        vec3(albedoBits & 255u, (albedoBits >> 8u) & 255u,
             (albedoBits >> 16u) & 255u) / 255.0);
    vec4 own = uGrassSpeciesColour[species];
    vec3 plant = mix(groundColour, own.rgb, own.a);
    vec4 tipShift = uGrassSpeciesTip[species];
    vec3 foot = plant * uGrassSpeciesBase[species].rgb * uGrassBaseTint.rgb *
                mix(uGrassShadeInfo.x, 0.75, lodOut);
    vec3 tip = plant * tipShift.rgb * uGrassTipTint.rgb *
               mix(vec3(0.88, 0.95, 0.85), vec3(1.2, 1.1, 0.9), h.w);
    if (g.z < tipShift.a) { // straw
        tip = mix(tip, plant.g * vec3(1.75, 1.35, 0.72), 0.75);
    }
    if (turf) {
        // In the very colour of the ground the short sward cannot be told
        // from its picture: a darker foot and a lighter tip part them.
        foot *= 0.6;
        tip *= 1.3;
    }
    float bright = mix(uGrassBladeInfo.x, uGrassBladeInfo.y, shade) *
                   mix(0.9, 1.1, g.x);
    vec3 colour = mix(foot, tip, sqrt(t)) * bright;

    vec3 normal = ground;
    float shaped = uGrassShadeInfo.z * (1.0 - 0.6 * lodOut);
    vec3 bladeNormal =
        normalize(cross(across, along) * (dot(cross(across, along),
                                              vec3(toEye.x, 0.4, toEye.y)) < 0.0
                                              ? -1.0
                                              : 1.0) +
                  across * (side * 0.7));

    // --- what it bears
    vec4 head = uGrassSpeciesHead[species];
    if (rosette) {
        vec4 heart = uGrassSpeciesHeart[species];
        // Heads thin out with the far blades, and grow a little first: the
        // colour of a flowered meadow must reach further than its petals.
        float size = heart.w * mix(0.75, 1.2, g.x) *
                     (1.0 + 0.8 * smoothstep(8.0, 30.0, dist)) *
                     (1.0 - smoothstep(26.0, 38.0, dist));
        size *= clamp(height / max(uGrassShapeInfo.x * aRoot.w, 0.01), 0.0,
                      1.0);
        if (size < 0.0005) {
            gl_Position = kNowhere;
            return;
        }
        vec3 up = windTurn * along;
        vec3 right = normalize(cross(up, vec3(toEye.x, 0.3, toEye.y)));
        float parity = aBlade.w > 1.5 ? 0.0 : aBlade.z;
        vec2 p = aBlade.xy;
        vec3 at;
        if (head.a > 2.5 && head.a < 3.5) { // a flower: petals round a heart
            vec3 face = normalize(up + vec3(toEye.x, 0.8, toEye.y) * 0.8);
            vec3 u = normalize(cross(face, right));
            vec3 v = cross(face, u);
            float petal = mix(1.0, 0.45, parity);
            at = (u * p.x + v * p.y) * (size * petal);
            bladeNormal = face;
        } else if (head.a > 3.5) { // a cattail: a dense cylinder
            at = right * (p.x * size * 0.085) + up * ((p.y * 0.5 - 0.55) * size);
        } else if (head.a > 1.5) { // a plume, loose and drooping
            float high = p.y * 0.5 + 0.35;
            at = right * (p.x * size * 0.075 * mix(1.0, 0.5, parity)) +
                 up * (high * size) +
                 (forward * 0.35 - vec3(0.0, 0.2, 0.0)) * (high * high * size);
        } else { // an ear, tight
            at = right * (p.x * size * 0.055 * mix(1.0, 0.7, parity)) +
                 up * ((p.y * 0.5 + 0.3) * size);
        }
        world += at;
        colour = mix(head.rgb, heart.rgb, aBlade.w > 1.5 ? 1.0 : 0.0) *
                 mix(0.85, 1.15, h.w);
        shaped = 0.5;
    }
    vNormal = normalize(mix(normal, bladeNormal, shaped));
    vColor = colour;
    vT = rosette ? 0.35 : t; // a head has none of a blade tip's gloss
    vLodOut = lodOut;
    vWorldPos = world;
    gl_Position = uViewProj * vec4(world, 1.0);
}
