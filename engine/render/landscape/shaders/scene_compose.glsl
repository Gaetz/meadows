// The finished picture in linear light: the scene, the crevices, the media
// that stand in front of it, the glow, then the exposure (composeScene).
// Shared by the pass that keeps it for the temporal anti-aliasing
// (compose.frag) and by the one that shows it at once (tonemap.frag).
// Requires common.glsl, view_util.glsl, cloud_slab.glsl, depth_footprint.glsl.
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
        float marched = farthestDepth2x2(uSceneDepth, at);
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

vec3 composeScene(vec2 uv) {
    vec4 scene = texture(uSceneColor, uv);
    vec3 hdr = scene.rgb;
    // SSAO — contact-scale crevice darkening (ssao.frag documents the
    // contract: short radius, distance-faded, the RC GI owns macro
    // occlusion). Grass blades stay exempt via the alpha flag, like the
    // contact pass — the meadow reads as one mass.
    // step(): the alpha now PACKS the SSDM relief height above the 0.5
    // grass-flag threshold — the exempt/receive decision is binary.
    hdr *= mix(1.0, texture(uSsao, uv).r, step(0.5, scene.a));
    // Screen-space contact shadows — surface darkening before
    // the added airlight below. The texture is the toggle: the scene
    // clears it to white when the feature is off. The scene ALPHA is a
    // receive flag (1 = receive, 0 = exempt — grass opts out so the
    // meadow stays one flat mass; it still casts into the march).
    hdr *= mix(1.0, texture(uContact, uv).r, step(0.5, scene.a));
    // Volumetric: alpha REMOVES the fog in-scatter where distant air is
    // cloud-shadowed (dark far curtains), rgb ADDS the near shafts. Then
    // bloom (uPostInfo.w) and god rays (uSunScreen.w), all in linear HDR
    // before exposure and the filmic curve.
    // Rotated-grid 4-tap fetch (16 effective bilinear samples) smooths the
    // marching dither out of both the shafts and the dark curtains.
    vec2 volTexel = 1.0 / vec2(textureSize(uVolumetric, 0));
    float centerDepth = texture(uSceneDepth, uv).r;
    vec4 w = bilateralWeights(uv, volTexel, centerDepth);
    // Sky clouds FIRST — the farthest medium; mist and fog veil them.
    vec4 clouds = cloudUpsample(uv, volTexel, centerDepth);
    hdr = hdr * clouds.a + clouds.rgb;
    // Ground mist BEFORE the fog term: the mist hugs the terrain at the
    // far end of the ray, the fog fills the air in front of it — fog
    // veils distant mist, never the reverse.
    vec4 mist = bilateral4(uMist, uv, volTexel, w);
    hdr = hdr * mist.a + mist.rgb;
    vec4 volumetric =
        (texture(uVolumetric, uv + volTexel * vec2(0.6, 0.2)) +
         texture(uVolumetric, uv + volTexel * vec2(-0.2, 0.6)) +
         texture(uVolumetric, uv + volTexel * vec2(-0.6, -0.2)) +
         texture(uVolumetric, uv + volTexel * vec2(0.2, -0.6))) *
        0.25;
    hdr = hdr * volumetric.a + volumetric.rgb;
    // The bloom is gathered from the scene BEFORE the clouds: on a sky
    // pixel it is the sun's glow, and a cloud in front of the sun must
    // hide it with the disc (weather-map clouds).
    float bloomVeil =
        uCloudWeatherInfo.x > 0.5 && centerDepth < 1e-8 ? clouds.a : 1.0;
    hdr += texture(uBloom, uv).rgb * (uPostInfo.w * bloomVeil);
    hdr += texture(uGodRays, uv).rgb * uSunScreen.w;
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
    return hdr;
}
