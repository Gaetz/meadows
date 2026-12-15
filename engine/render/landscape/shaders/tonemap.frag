#version 460 core
#include "common.glsl"
#include "view_util.glsl"
#include "cloud_slab.glsl"

layout(binding = 0) uniform sampler2D uSceneColor;
layout(binding = 1) uniform sampler2D uBloom;
layout(binding = 2) uniform sampler2D uGodRays;
layout(binding = 3) uniform sampler2D uVolumetric;
layout(binding = 4) uniform sampler2D uMist;     // ground mist (§3.5)
layout(binding = 5) uniform sampler2D uExposure; // 1x1 adaptation
layout(binding = 6) uniform sampler2D uContact;  // white = lit
layout(binding = 7) uniform sampler2D uSkyClouds; // volumetric clouds
layout(binding = 8) uniform sampler2D uSceneDepth; // bilateral weights
layout(binding = 9) uniform sampler2D uSsao;     // white = open
layout(binding = 10) uniform sampler2D uScreenGi; // debug viewer only

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

// Depth-weighted 4-tap (joint bilateral): the ½-res volumetric targets
// are fetched with the rotated-grid offsets, but each tap is weighted by
// how close its FULL-RES depth sits to the center pixel's — silhouette
// edges (a crisp ridge in front of a bright mist bank / a mountain
// against the clouds) stop bleeding 1-px halos across. hand-tuned
// raw-z tolerance. Weights are computed once (bilateralWeights) and
// shared by every ½-res target fetched at the same offsets.
const vec2 kBilateralOffsets[4] =
    vec2[4](vec2(0.6, 0.2), vec2(-0.2, 0.6), vec2(-0.6, -0.2),
            vec2(0.2, -0.6));

vec4 bilateralWeights(vec2 uv, vec2 texel, float centerDepth) {
    vec4 w;
    for (int i = 0; i < 4; ++i) {
        float d = texture(uSceneDepth, uv + texel * kBilateralOffsets[i]).r;
        // The relative term separates what the raw one cannot: under
        // reversed-Z a far summit sits within 1e-4 of the sky.
        float apart = abs(d - centerDepth);
        w[i] = 1.0 / (0.05 + apart * 400.0 +
                      8.0 * apart / max(max(d, centerDepth), 1.0e-12));
    }
    return w;
}

vec4 bilateral4(sampler2D tex, vec2 uv, vec2 texel, vec4 w) {
    vec4 sum = vec4(0.0);
    for (int i = 0; i < 4; ++i) {
        sum += texture(tex, uv + texel * kBilateralOffsets[i]) * w[i];
    }
    return sum / (w.x + w.y + w.z + w.w);
}

// The sky clouds' own upsample. Their half-res texels were marched with
// the FARTHEST depth of the pixels they cover (skyclouds.frag), so each
// tap is matched against that depth, texel by texel (no bilinear mix of
// a sky texel and a geometry one). A pixel no tap matches is NEARER
// than what its texels were marched to: in front of the slab (a leaf, a
// ridge against the sky) it gets no cloud at all rather than its
// neighbours'; past the slab's entry (a far tree behind a cumulus) the
// cloud is in front of it and it takes the taps' as they are.
vec4 cloudUpsample(vec2 uv, vec2 texel, float centerDepth) {
    vec4 sum = vec4(0.0);
    float total = 0.0;
    float best = 0.0;
    vec4 plain = vec4(0.0);
    float plainCount = 0.0;
    for (int i = 0; i < 4; ++i) {
        vec2 at = (floor((uv + texel * kBilateralOffsets[i]) / texel) + 0.5) *
                  texel;
        vec4 covered = textureGather(uSceneDepth, at, 0);
        float marched =
            min(min(covered.x, covered.y), min(covered.z, covered.w));
        float apart = abs(marched - centerDepth);
        float w = 1.0 / (0.05 + apart * 400.0 +
                         8.0 * apart / max(max(marched, centerDepth), 1.0e-12));
        vec4 tap = textureLod(uSkyClouds, at, 0.0);
        sum += tap * w;
        total += w;
        best = max(best, w);
        // Taps marched at least as far as this pixel, hidden ones out
        // (alpha above 1: skyclouds.frag's kHidden).
        float usable = marched <= centerDepth && tap.a <= 1.0 + 1.0 / 1024.0
                           ? 1.0
                           : 0.0;
        plain += tap * usable;
        plainCount += usable;
    }
    const vec4 kNone = vec4(0.0, 0.0, 0.0, 1.0);
    float matched = smoothstep(1.0, 6.0, best); // a perfect match weighs 20
    vec4 result = mix(kNone, sum / total, matched);
    if (matched < 1.0 && plainCount > 0.0 && centerDepth > 1e-8) {
        vec3 toPixel = worldFromDepth(uv, centerDepth) - uCameraPos.xyz;
        float dist = length(toPixel);
        vec2 slab = cloudViewSlab(toPixel / max(dist, 1e-4));
        // The share of the slab in front of the pixel; most of a
        // cloud's opacity builds within its first kilometre or two.
        float inFront =
            slab.y > slab.x
                ? smoothstep(slab.x,
                             slab.x + min(slab.y - slab.x, 2000.0), dist)
                : 0.0;
        result = mix(result, plain / plainCount, inFront * (1.0 - matched));
    }
    return result;
}

// ACES-fitted filmic curve (Krzysztof Narkowicz).
vec3 acesFilm(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

void main() {
    // Debug buffer viewer (uTime.w): 1 = bloom, 2 = god rays,
    // 3 = volumetric, 4 = mist, 5 = sky clouds, 6 = screen-space
    // occlusion, 7 = screen-space bounce.
    if (uTime.w > 5.5) {
        vec4 gi = texture(uScreenGi, vUv);
        vec3 shown = uTime.w < 6.5 ? vec3(gi.a) : gi.rgb * 4.0;
        fragColor = vec4(pow(shown, vec3(1.0 / 2.2)), 1.0);
        return;
    }
    if (uTime.w > 0.5) {
        vec3 debugColor = uTime.w < 1.5   ? texture(uBloom, vUv).rgb * 2.0
                          : uTime.w < 2.5 ? texture(uGodRays, vUv).rgb * 2.0
                          : uTime.w < 3.5 ? texture(uVolumetric, vUv).rgb * 2.0
                          : uTime.w < 4.5 ? texture(uMist, vUv).rgb * 2.0
                                          : texture(uSkyClouds, vUv).rgb * 2.0;
        fragColor = vec4(pow(debugColor, vec3(1.0 / 2.2)), 1.0);
        return;
    }

    vec4 scene = texture(uSceneColor, vUv);
    vec3 hdr = scene.rgb;
    // SSAO — contact-scale crevice darkening (ssao.frag documents the
    // contract: short radius, distance-faded, the RC GI owns macro
    // occlusion). Grass blades stay exempt via the alpha flag, like the
    // contact pass — the meadow reads as one mass.
    // step(): the alpha now PACKS the SSDM relief height above the 0.5
    // grass-flag threshold — the exempt/receive decision is binary.
    hdr *= mix(1.0, texture(uSsao, vUv).r, step(0.5, scene.a));
    // Screen-space contact shadows — surface darkening before
    // the added airlight below. The texture is the toggle: the scene
    // clears it to white when the feature is off. The scene ALPHA is a
    // receive flag (1 = receive, 0 = exempt — grass opts out so the
    // meadow stays one flat mass; it still casts into the march).
    hdr *= mix(1.0, texture(uContact, vUv).r, step(0.5, scene.a));
    // Volumetric: alpha REMOVES the fog in-scatter where distant air is
    // cloud-shadowed (dark far curtains), rgb ADDS the near shafts. Then
    // bloom (uPostInfo.w) and god rays (uSunScreen.w), all in linear HDR
    // before exposure and the filmic curve.
    // Rotated-grid 4-tap fetch (16 effective bilinear samples) smooths the
    // marching dither out of both the shafts and the dark curtains.
    vec2 volTexel = 1.0 / vec2(textureSize(uVolumetric, 0));
    float centerDepth = texture(uSceneDepth, vUv).r;
    vec4 w = bilateralWeights(vUv, volTexel, centerDepth);
    // Sky clouds FIRST — the farthest medium; mist and fog veil them.
    vec4 clouds = cloudUpsample(vUv, volTexel, centerDepth);
    hdr = hdr * clouds.a + clouds.rgb;
    // Ground mist BEFORE the fog term: the mist hugs the terrain at the
    // far end of the ray, the fog fills the air in front of it — fog
    // veils distant mist, never the reverse.
    vec4 mist = bilateral4(uMist, vUv, volTexel, w);
    hdr = hdr * mist.a + mist.rgb;
    vec4 volumetric =
        (texture(uVolumetric, vUv + volTexel * vec2(0.6, 0.2)) +
         texture(uVolumetric, vUv + volTexel * vec2(-0.2, 0.6)) +
         texture(uVolumetric, vUv + volTexel * vec2(-0.6, -0.2)) +
         texture(uVolumetric, vUv + volTexel * vec2(0.2, -0.6))) *
        0.25;
    hdr = hdr * volumetric.a + volumetric.rgb;
    // The bloom is gathered from the scene BEFORE the clouds: on a sky
    // pixel it is the sun's glow, and a cloud in front of the sun must
    // hide it with the disc (weather-map clouds).
    float bloomVeil =
        uCloudWeatherInfo.x > 0.5 && centerDepth < 1e-8 ? clouds.a : 1.0;
    hdr += texture(uBloom, vUv).rgb * (uPostInfo.w * bloomVeil);
    hdr += texture(uGodRays, vUv).rgb * uSunScreen.w;
    hdr *= uPostInfo.y; // exposure (becomes the EV bias when auto is on)
    // The adapted exposure, one tap. The scene
    // flags it on uWindInfo.w so the toggle costs nothing when off.
    if (uWindInfo.w > 0.5) {
        hdr *= texelFetch(uExposure, ivec2(0), 0).r;
    }
    // Submerged camera: the whole frame breathes water — teal absorption
    // that deepens with how far below the surface the camera sits. The
    // scene sends the EFFECTIVE surface: sea level outdoors, a
    // water volume's top when the camera is inside one (flooded rooms
    // included), -1e6 = dry (plain interiors — the greenish-interior bug
    // stays fixed by construction).
    float submersion =
        clamp((uSubmersionInfo.x - uCameraPos.y) * 0.35, 0.0, 1.0);
    hdr = mix(hdr, hdr * vec3(0.18, 0.55, 0.60) + vec3(0.004, 0.030, 0.036),
              submersion * 0.85);
    // A/B toggle: raw path clips instead of rolling off (same gamma encode,
    // so the comparison isolates the tonemap curve).
    vec3 color = uPostInfo.x > 0.5 ? acesFilm(hdr) : clamp(hdr, 0.0, 1.0);
    // Per-channel ACES skews saturated warm light toward yellow-green
    // as it brightens (R rolls off first, G catches up). INDOORS
    // (uVegInfo.y) blend toward a hue-preserving mapping: ACES on
    // the luminance, original color ratio kept. The exterior keeps the
    // classic curve — sunsets live off exactly that desaturation.
    if (uVegInfo.y > 0.5 && uPostInfo.x > 0.5) {
        float l = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
        vec3 hueKept = hdr * (acesFilm(vec3(l)).r / max(l, 1e-4));
        color = mix(color, clamp(hueKept, 0.0, 1.0), 0.55);
    }
    // Analytical BotW grade between the curve and
    // the gamma encode. Parameters ride free .w slots — uSunGlowColor.w =
    // vibrance, uZenithColor.w = split-tone strength, uHorizonColor.w =
    // contrast; the scene sends neutral (0 / 0 / 1) when the toggle is off.
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float vibrance = uSunGlowColor.w;
    if (vibrance > 0.001) {
        // Weighted saturation: pale colors get the boost, already-vivid
        // ones barely move (greens sing without going neon at noon).
        float sat = max(color.r, max(color.g, color.b)) -
                    min(color.r, min(color.g, color.b));
        color = mix(vec3(luma), color, 1.0 + vibrance * (1.0 - sat));
    }
    float splitTone = uZenithColor.w;
    if (splitTone > 0.001) {
        vec3 shadowTint = vec3(-0.04, 0.00, 0.06);  // cool shadows
        vec3 highTint = vec3(0.06, 0.015, -0.05);   // warm highlights
        color += splitTone *
                 mix(shadowTint, highTint, smoothstep(0.15, 0.85, luma));
    }
    float contrast = uHorizonColor.w;
    if (contrast > 0.001) {
        color = mix(vec3(0.5), color, contrast); // pivot 0.5
    }
    color = clamp(color, 0.0, 1.0);
    // Manual gamma encode — no global GL_FRAMEBUFFER_SRGB, the 2D sprite
    // path stays untouched.
    color = pow(color, vec3(1.0 / 2.2));
    fragColor = vec4(color, 1.0);
}
