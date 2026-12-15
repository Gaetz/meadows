// Stylized cloud layer + matching ground shadows (requires common.glsl).
// One noise field drives both: the clouds you see overhead are exactly the
// shadows drifting across the terrain.

float cloudHash(vec2 p) {
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float cloudNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float a = cloudHash(i);
    float b = cloudHash(i + vec2(1.0, 0.0));
    float c = cloudHash(i + vec2(0.0, 1.0));
    float d = cloudHash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float cloudFbm(vec2 p) {
    float sum = 0.0;
    float amplitude = 0.5;
    for (int i = 0; i < 4; ++i) {
        sum += cloudNoise(p) * amplitude;
        p = p * 2.13 + vec2(31.7, 17.3);
        amplitude *= 0.5;
    }
    return sum;
}

// Cloud density [0,1] at a point of the (world-anchored) cloud plane. The
// pattern drifts with time — one global wind for layer and shadows alike.
// ANALYTIC evaluation: used by the sky dome (whose rays reach far beyond
// the baked field) and by the once-per-frame bake pass itself.
float cloudDensityAnalytic(vec2 planePos) {
    // Drift = the accumulated wind VECTOR (uWindDirInfo.zw), not
    // direction x clock: a changing speed or heading bends the path, it
    // never teleports the pattern. 18 m of drift per unit at strength 1.
    vec2 uv = (planePos + uWindDirInfo.zw * 18.0) * uCloudInfo.z;
    float f = cloudFbm(uv);
    float threshold = 1.0 - uCloudInfo.x * 0.9;
    return smoothstep(threshold - 0.18, threshold + 0.22, f);
}

#ifdef CLOUD_WEATHER_MAP
// The weather map (SkySystem, cloud_weather.frag): a tileable field the sky
// layer reads instead of the FBM when uCloudWeatherInfo.x is set.
layout(binding = 16) uniform sampler2D uWeatherMap;

// x = the 2D cloud envelope [0,1] (0 clear sky, 1 a cloud core), y = the
// cloud type (0 flat and low, 1 towering; for a sheet, the local height of
// its top — the cells become the swell). The weather's coverage is the
// threshold; the map's bank channel pushes it up and down across the sky.
vec2 cloudWeatherCover(vec2 planePos) {
    vec2 uv = (planePos + uWindDirInfo.zw * 18.0) * uCloudWeatherInfo.y;
    vec3 weather = texture(uWeatherMap, uv).rgb;
    float coverage = clamp(uCloudInfo.x, 0.0, 1.0);
    float local = clamp(coverage * (1.0 + (weather.g - 0.5) * 2.0 *
                                              uCloudWeatherInfo.z),
                        0.0, 1.0);
    // A full sky is full everywhere: the banks stop opening lanes.
    local = mix(local, 1.0, smoothstep(0.8, 1.0, coverage));
    float cover = clamp((weather.r - (1.0 - local) + 0.05) / 0.2, 0.0, 1.0);
    // A sheet has no gaps (the sea of clouds), whatever the coverage.
    return vec2(mix(cover, 1.0, uCloudLayerInfo.z),
                mix(weather.b, weather.r, uCloudLayerInfo.z));
}

// The thin high layer (cirrus): a 2D sheet far above the low clouds,
// painted on the dome BEFORE them, so the march composites over it.
vec3 applyHighClouds(vec3 sky, vec3 dir) {
    if (uCloudWeatherInfo.x <= 0.5 || uCloudLayerInfo.x <= 0.0 ||
        dir.y <= 0.02 || uCameraPos.y >= uCloudLayerInfo.y) {
        return sky;
    }
    float t = (uCloudLayerInfo.y - uCameraPos.y) / dir.y;
    vec2 uv = (uCameraPos.xz + dir.xz * t + uWindDirInfo.zw * 18.0) *
              (1.0 / 36000.0);
    float fibres = textureLod(uWeatherMap, uv, 0.0).a * 0.75 +
                   textureLod(uWeatherMap, uv * 2.3 + 0.31, 0.0).a * 0.25;
    // The cover is the share of the sky the layer veils: at 1 the
    // faintest fibre shows.
    float amount =
        smoothstep(0.0, 0.5, fibres - (1.0 - uCloudLayerInfo.x) * 0.7) *
        smoothstep(0.02, 0.16, dir.y);
    if (amount <= 0.0) {
        return sky;
    }
    // Ice crystals: lit by the whole sky, glowing toward the sun.
    float sunAlign = max(dot(dir, uSunDirection.xyz), 0.0);
    vec3 lit = uAmbientColor.rgb * 1.7 + uSunGlowColor.rgb * 0.4 +
               uSunGlowColor.rgb * (pow(sunAlign, 6.0) * 0.8);
    return mix(sky, lit, amount * 0.75);
}
#endif

// The 2D cloud field of the active implementation: what the dome paints.
float cloudCover2D(vec2 planePos) {
#ifdef CLOUD_WEATHER_MAP
    if (uCloudWeatherInfo.x > 0.5) {
        return cloudWeatherCover(planePos).x;
    }
#endif
    return cloudDensityAnalytic(planePos);
}

#ifndef CLOUD_BAKE_PASS
// Baked cloud field (SkySystem renders it once per frame): every shadow
// consumer — terrain/tree/grass lighting and the 20-step volumetric march —
// reads ONE texture tap instead of a 4-octave FBM. With the weather-map
// clouds it holds the slab seen from the sun instead (r = the optical depth
// through it; cloud_bake.frag).
layout(binding = 2) uniform sampler2D uCloudMap;

float cloudDensityAt(vec2 planePos) {
    vec2 uv = (planePos - uCloudMapInfo.xy) * uCloudMapInfo.z + 0.5;
    // Past the baked field (±4.1 km) the CLAMP sampler would stretch
    // the border texel into frozen streaks across the whole far
    // landscape: fade to the coverage mean instead — the same bank
    // idiom as the dome's horizon LOD.
    float edge = smoothstep(0.45, 0.5,
                            max(abs(uv.x - 0.5), abs(uv.y - 0.5)));
    float mean = clamp(uCloudInfo.x, 0.0, 1.0) * 0.6;
    float density = texture(uCloudMap, uv).r;
    if (uCloudWeatherInfo.x > 0.5) {
        density = 1.0 - exp(-0.15 * density); // optical depth -> opacity
    }
    return mix(density, mean, edge);
}
#endif

// Blends the cloud layer over the sky color for an upward view ray.
// Analytic density: horizon rays reach tens of km, far past the baked field.
vec3 applyClouds(vec3 sky, vec3 dir) {
    // With the volumetric clouds (skyclouds.frag) active the dome keeps
    // only the HORIZON band the raymarch hands off — the classical
    // far-cloud flattening, and both read the same coverage field so
    // the patterns agree across the seam. (The reflection pass has
    // cloudVolInfo.x = 0 and keeps the full 2D layer.)
    // Seen from ABOVE the layer (ridges over the base height) the same
    // handoff applies mirrored to the DOWNWARD rays: the march draws
    // the sunlit tops at steep angles, the dome paints the far deck
    // past its reach — the same field on both sides of the seam.
    bool above = uCameraPos.y >= uCloudInfo.y;
    float rayDown = above ? -dir.y : dir.y;
    float domeShare = 1.0;
    if (uCloudVolInfo.x > 0.5) {
        // The weather-map march reaches almost to the horizon: the dome
        // keeps only the last sliver (the same band as skyclouds.frag).
        vec2 band = uCloudWeatherInfo.x > 0.5 ? vec2(0.012, 0.035)
                                              : vec2(0.04, 0.10);
        domeShare = 1.0 - smoothstep(band.x, band.y, rayDown);
        if (domeShare <= 0.0) {
            return sky;
        }
    }
    float horizonFade = smoothstep(0.006, 0.04, rayDown);
    if (horizonFade <= 0.0) {
        return sky;
    }
    float t = (uCloudInfo.y - uCameraPos.y) / dir.y;
    vec2 planePos = uCameraPos.xz + dir.xz * t;
    float density = cloudCover2D(planePos);
    // Horizon LOD: at grazing angles the drifting pattern compresses
    // below pixel size (shimmer) while real cloud banks visually MERGE
    // through perspective — so the pattern's contrast fades toward its
    // coverage mean: a soft, stable distant cloud bank instead of the
    // old hard fade-to-empty.
    float bank = smoothstep(0.06, 0.015, dir.y);
    density = mix(density, clamp(uCloudInfo.x, 0.0, 1.0), bank * 0.85);
    if (density <= 0.0) {
        return sky;
    }
    // skyFill skies go dark and matte (the Ghibli storm-slab look — and the
    // backdrop volumetric shafts need); sparse skies keep bright clouds
    // with jewel edges.
    float skyFill = clamp(uCloudInfo.x, 0.0, 1.0);

    // Two-tone stylized shading, tinted by the day palette: white at noon,
    // rose/orange embers at dusk, faint slabs at night. The CORE darkening
    // scales with coverage: fair-weather cumulus
    // keep bright puffy interiors (0.80 of the lit tone); the storm-slab
    // darkness (0.38) only arrives as the sky fills in.
    vec3 lit = (uAmbientColor.rgb * 1.9 + uSunGlowColor.rgb * 0.34) *
               (1.0 - 0.35 * skyFill);
    vec3 core = lit * mix(0.80, 0.38, skyFill);
    float coreAmount = smoothstep(mix(0.35, 0.22, skyFill), 0.9, density);
    if (above) {
        // Top deck: the dark core is the UNDERSIDE's shadowing — from
        // above the sun hits the tops, keep them mostly lit.
        coreAmount *= 0.35;
    }
    vec3 cloudColor = mix(lit, core, coreAmount);

    // Sparse-sky jewelry, fading out as the sky fills in:
    float sparse = 1.0 - 0.75 * skyFill;
    // Forward scattering: THIN cloud transmits sunlight, so looking toward
    // the sun the wispy parts glow — a broad soft lobe plus a tight halo
    // right around the disc.
    float sunAlign = max(dot(dir, uSunDirection.xyz), 0.0);
    float thin = 1.0 - coreAmount;
    float diffusion = pow(sunAlign, 8.0) * 0.5 + pow(sunAlign, 32.0) * 0.9;
    cloudColor += uSunGlowColor.rgb * (diffusion * thin * sparse);

    // Silver lining: the bright fringe where sun-facing cloud EDGES thin
    // out. Tinted by the live sun palette — silver at noon, gold/rose at
    // dawn and dusk.
    float edge = smoothstep(0.02, 0.20, density) *
                 (1.0 - smoothstep(0.25, 0.60, density));
    vec3 liningColor = uSunColor.rgb * 0.30 + uSunGlowColor.rgb * 0.30;
    cloudColor += liningColor * (edge * pow(sunAlign, 4.0) * sparse);

    return mix(sky, cloudColor, density * horizonFade * domeShare * 0.92);
}

// Sun attenuation from cloud cover, for terrain/vegetation lighting. The
// sample point is pushed along the sun ray up to the cloud layer, so shadows
// sit where the cloud actually blocks the sun (not straight above).
#ifndef CLOUD_BAKE_PASS
float cloudShadowFactor(vec3 worldPos) {
    if (uCloudInfo.w <= 0.0 || uSunDirection.y <= 0.08) {
        return 1.0;
    }
    float t = (uCloudInfo.y - worldPos.y) / uSunDirection.y;
    vec2 planePos = worldPos.xz + uSunDirection.xz * t;
    // Sharpened response: even a moderate cloud throws a solid patch — the
    // soft visual density would only dim the sun by a few percent.
    float shade = smoothstep(0.06, 0.55, cloudDensityAt(planePos));
    // Fade out at low sun: the projected sample point runs off the baked
    // field (offset ~ height/sin(elevation)), and grazing-light cloud
    // shadows are washed out anyway.
    float sunFade = smoothstep(0.08, 0.18, uSunDirection.y);
    // Weather-map clouds: a point ABOVE the layer is in the sun (a summit
    // over the sea of clouds), a point inside it partly.
    float under = 1.0;
    if (uCloudWeatherInfo.x > 0.5) {
        under = 1.0 - smoothstep(uCloudInfo.y,
                                 uCloudInfo.y + uCloudLayerInfo.w,
                                 worldPos.y);
    }
    return 1.0 - shade * uCloudInfo.w * sunFade * under;
}
#endif
