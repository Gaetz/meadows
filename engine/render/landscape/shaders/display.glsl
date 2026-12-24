// From linear light to the screen: the filmic curve, the grade, the gamma
// (displayColor). Shared by tonemap.frag and present.frag. Requires
// common.glsl and view_util.glsl.
// ACES-fitted filmic curve (Krzysztof Narkowicz).
vec3 acesFilm(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

// `pixel` = where it is shown, for the last noise.
vec3 displayColor(vec3 hdr, vec2 pixel) {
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
    // The screen has 8 bits: half a step of noise breaks the bands a slow
    // gradient (sky, fog) would show.
    color = pow(color, vec3(1.0 / 2.2)) +
            (ignJitter(pixel) - 0.5) / 255.0;
    return color;
}
