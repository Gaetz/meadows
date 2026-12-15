#version 460 core
#include "common.glsl"
#include "sky.glsl"

// Volumetric sky clouds (docs/RENDERING.md §8 contract, built on the
// ground-mist socle): ½-res march of an altitude slab
// [cloudInfo.y, +cloudVolInfo.y]. The COVERAGE is the same analytic
// field as the 2D dome and the shadow bake (cloudDensityAnalytic), so
// the baked ground shadows match the volumetric clouds by construction
// — the §8 seam (cloudShadowFactor) does not move. Shape = coverage ×
// vertical profile × Perlin-Worley erosion (NoiseVolume R channel, the
// lane reserved for the sky); lighting = short sun march fed to the
// multi-octave scattering approximation + directional powder + a
// height-graded ambient. Temporal EMA like the mist. The tonemap
// composites this FIRST (binding 7) — clouds are the farthest medium,
// mist and fog veil them.
// Two implementations behind uCloudWeatherInfo.x: the FBM clouds above,
// and the weather-map clouds (cloud_volume.glsl) — a 3D form thresholded
// by a weather-map envelope, lit through the baked sun optical depth
// (uCloudMap) instead of a sun march, marched almost to the horizon and
// dissolved into the sky by distance.
#define CLOUD_WEATHER_MAP
#include "clouds.glsl" // full version: uCloudMap, the baked 512² field
#include "volumetric_media.glsl"
#include "cloud_volume.glsl"
#include "temporal_resolve.glsl"
#include "view_util.glsl"
#include "cloud_slab.glsl"

layout(binding = 0) uniform sampler2D uSceneDepth;
layout(binding = 10) uniform sampler2D uCloudsHistory;

layout(std140, binding = 3) uniform CloudTemporalUbo {
    mat4 uPrevViewProj;
    vec4 uPrevCamera;
    vec4 uTemporalInfo; // x = alpha (1 = no history), y = frame index
};

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

// NoiseVolume R tile mapped so its freq-4 Perlin-Worley billows span
// ~400 m — cumulus-scale features. hand-tuned.
const float kShapeScale = 1.0 / 1600.0;
// Billow wavelength = tile/freq8 = 200 m; florets at 3.7x = ~54 m. The
// sampling LOD below fades each octave once a segment exceeds half its
// wavelength (the mist lesson: under-sampled noise + jitter = flicker;
// its integral limit is the MEAN).
const float kBillowHalfWave = 100.0;
const float kFloretHalfWave = 27.0;
const int kStepsMax = 40;
const int kLightSteps = 3;
// The weather-map clouds read the FBM clouds' light gains through these
// shares, so one set of sliders drives both. hand-tuned.
const float kWeatherEdgeShare = 0.1;  // lining
const float kWeatherRimShare = 0.02;  // view-thin rim
const float kWeatherBodyShare = 0.034; // sun body

// Local extinction. `cover` = the shared 2D coverage field at p.xz;
// `thick` = the frame's effective slab thickness (coverage-scaled);
// `detailAmt` = the puffiness edge pass (0 for the light march — the
// Nubis practice: light samples use the coarse density); `segLen` =
// the caller's segment length, driving the anti-flicker sampling LOD.
float cloudDensityVol(vec3 p, float cover, float thick, float detailAmt,
                      float segLen) {
    if (cover <= 0.0) {
        return 0.0;
    }
    float h = (p.y - uCloudInfo.y) / thick;
    if (h <= 0.0 || h >= 1.0) {
        return 0.0;
    }
    vec3 windOfs = vec3(uWindDirInfo.z, 0.0, uWindDirInfo.w) * 18.0;
    // Per-column TOP variation (a fixed-z volume tap ≈ tileable 2D
    // noise): tops rise and dip independently of coverage — the Nubis
    // height gradient. Kills the single flat lid.
    float topVar =
        texture(uNoiseVolume,
                vec3((p.xz + windOfs.xz) * (kShapeScale * 0.5), 0.37)).r;
    // Rounded vertical profile: quick rise off the flat-ish base, domed
    // top that climbs with coverage (dense cores tower higher).
    float topH = mix(0.5, 1.0, cover) * mix(0.55, 1.0, topVar);
    float profile = smoothstep(0.0, 0.12, h) *
                    (1.0 - smoothstep(topH * 0.5, topH, h));
    float shaped = cover * profile;
    if (shaped <= 0.0) {
        return 0.0;
    }
    // Height-mixed erosion (the Nubis signature): WISPY Perlin-Worley
    // at the base, round WORLEY BILLOWS toward the top — one RGB tap
    // carries both frequencies. Drifts with the coverage wind.
    float lodBase = clamp(kBillowHalfWave / max(segLen, 1.0), 0.0, 1.0);
    // Curl-style domain warp (the Nubis turbulence, in its cheap
    // domain-warp form): a low-frequency vector field bends the erosion
    // sampling domain so the texture SWIRLS instead of reading as a
    // static decal; the slow vertical advection makes the edges boil.
    // View march only, amplitude rides the puffiness knob, and the
    // sampling LOD fades it with the erosion it feeds.
    vec3 warp = vec3(0.0);
    if (detailAmt > 0.0 && lodBase > 0.02) {
        vec3 warpCoord = (p + windOfs) * (kShapeScale * 0.35) +
                         vec3(0.0, uTime.x * 0.004, 0.0);
        warp = (texture(uNoiseVolume, warpCoord).rgb - 0.5) *
               (90.0 * detailAmt * lodBase);
    }
    vec3 noise =
        texture(uNoiseVolume, (p + windOfs + warp) * kShapeScale).rgb;
    float baseErode = mix(noise.r, noise.g, clamp(h * 1.4, 0.0, 1.0));
    baseErode = mix(0.5, baseErode, lodBase);
    shaped = mediaErosionRemap(shaped, (1.0 - baseErode) * uCloudVolInfo.w);
    if (shaped <= 0.0) {
        return 0.0;
    }
    // Fractal EDGE pass (view march only): a finer billow tap carves
    // the silhouette into cauliflower florets. Fires only in the
    // low-density edge band, so the cores stay cheap and solid.
    float lodFine = clamp(kFloretHalfWave / max(segLen, 1.0), 0.0, 1.0);
    if (detailAmt > 0.0 && shaped < 0.35 && lodFine > 0.02) {
        float fine = texture(uNoiseVolume,
                             (p + windOfs + warp) * (kShapeScale * 3.7)).g;
        fine = mix(0.5, fine, lodFine);
        shaped = mediaErosionRemap(shaped,
                                   (1.0 - fine) * detailAmt *
                                       (1.0 - shaped / 0.35) * 0.8);
    }
    return shaped * uCloudVolInfo.z;
}

// Sun optical depth from `p` to the top of the slab (weather-map clouds),
// in two ranges:
//   - the first kCloudNearSun metres: two taps of the density itself. The
//     bake's 32 m texels cannot hold a cloud's flank — read alone, its
//     grid shows on every steep side as strata;
//   - beyond: the bake (uCloudMap), as the share of the slab's depth
//     that lies between `p` and the lit surface. `dither` (two values in
//     [0,1], new every frame) spreads the tap over a texel and a half, the
//     temporal resolve makes a smooth filter of it: the bake only carries
//     the large shadows, a cloud's own bulk and its neighbours'.
// Past the baked field the second range falls back to one coarse tap.
const float kCloudNearSun = 90.0;

float cloudSunDepth(vec3 p, float h, float density, float thick,
                    vec2 dither) {
    vec3 lightDir = cloudLightDir();
    vec3 p1 = p + lightDir * 20.0;
    vec3 p2 = p + lightDir * 62.0;
    float near =
        cloudDensityWeather(p1, cloudWeatherCover(p1.xz), thick, 0.0, 40.0) *
            35.0 +
        cloudDensityWeather(p2, cloudWeatherCover(p2.xz), thick, 0.0, 55.0) *
            55.0;
    vec2 foot = p.xz - lightDir.xz * ((p.y - uCloudInfo.y) / lightDir.y);
    vec2 uv = (foot - uCloudMapInfo.xy) * uCloudMapInfo.z + 0.5 +
              (dither - 0.5) * (1.5 / 512.0);
    float edge =
        smoothstep(0.44, 0.49, max(abs(uv.x - 0.5), abs(uv.y - 0.5)));
    float path = (1.0 - h) * thick / lightDir.y;
    float fallback = 0.0;
    if (edge > 0.0) {
        vec3 lp = p + lightDir * (kCloudNearSun + path * 0.33);
        fallback = cloudDensityWeather(lp, cloudWeatherCover(lp.xz), thick,
                                       0.0, path) *
                   max(path - kCloudNearSun, 0.0) * 0.6;
    }
    if (edge >= 1.0) {
        return near + fallback;
    }
    vec4 lit = texture(uCloudMap, uv);
    float under = max(lit.g - h, 0.0) * thick / lightDir.y;
    // The cloud between `p` and the lit surface is as dense as the slab
    // is on average along this light ray — NOT as dense as it is at `p`:
    // the march lights a pixel from just under the cloud's surface, where
    // the density is near zero, and a thick cloud's base would glow.
    float column = max(lit.g * thick / lightDir.y, 1.0);
    float far = lit.r * clamp(max(under - kCloudNearSun, 0.0) / column,
                              0.0, 1.0);
    return near + mix(far, fallback, edge);
}

// What a texel behind geometry writes: neutral for the display, with a
// transmittance a hair above 1 (two half-float steps) that no marched
// texel can reach — the mark the temporal resolve reads back.
const vec4 kHidden = vec4(0.0, 0.0, 0.0, 1.0 + 2.0 / 1024.0);
const float kHiddenTest = 1.0 + 1.0 / 1024.0;

void main() {
    if (uCloudVolInfo.x <= 0.5) {
        fragColor = vec4(0.0, 0.0, 0.0, 1.0); // neutral: feature off
        return;
    }
    // The FARTHEST of the full-res pixels this half-res texel covers
    // (reversed-Z: the smallest): a texel holding any sky is marched as
    // sky, or a leaf one pixel wide would punch a cloudless square into
    // the sky around it. The display side (postblur_depth, the tonemap's
    // cloudUpsample) matches pixels against this same depth.
    vec4 covered = textureGather(uSceneDepth, vUv, 0);
    float depthS =
        min(min(covered.x, covered.y), min(covered.z, covered.w));
    vec3 end = worldFromDepth(vUv, depthS);
    vec3 ray = end - uCameraPos.xyz;
    float rayLen = length(ray);
    vec3 dir = ray / max(rayLen, 1e-4);
    // SKY pixels: the depth reconstruction lands on the far plane, which
    // sits closer than the slanted slab entry — without this, clouds
    // exist only overhead (t0 small) and vanish toward the horizon.
    // Reversed-Z: sky is EXACTLY the far clear (0.0) — a symmetric
    // epsilon is a trap, the reversed hyperbola puts kilometre-distant
    // TERRAIN under 1e-4 and the clouds marched over the far hills.
    if (depthS < 1e-8) {
        rayLen = 1.0e8;
    }

    // Slab intersection, GENERALIZED: the camera may sit below, INSIDE
    // or above the layer (ridges and the free camera cross it) — a
    // below-only test made the clouds vanish the frame the camera hit
    // the base, with nothing drawn until past the tops.
    // Effective thickness scales with the WEATHER's coverage: filling
    // skies tower (storm slabs), sparse skies stay shallow cumulus.
    float base = uCloudInfo.y;
    float thick = cloudViewThickness();
    float top = base + thick;
    vec2 slab = cloudViewSlab(dir);
    float t0 = slab.x;
    float t1 = slab.y;
    // Toward the grazing band the 2D dome takes over (the classical
    // far-cloud flattening: a grazing slab subtends no vertical angle —
    // one 2D sample says it all, and the dome IS that sample, on the
    // same coverage field). The two fades are complementary — EXCEPT
    // from inside the slab, where the dome has no plane to intersect:
    // the march owns every direction there (the in-cloud whiteout).
    float inside = smoothstep(base - 40.0, base, uCameraPos.y) *
                   (1.0 - smoothstep(top, top + 40.0, uCameraPos.y));
    bool weatherClouds = uCloudWeatherInfo.x > 0.5;
    vec2 band = weatherClouds ? vec2(0.012, 0.035) : vec2(0.04, 0.10);
    float horizonFade = max(smoothstep(band.x, band.y, abs(dir.y)), inside);
    if (horizonFade <= 0.0) {
        fragColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    float span = min(min(t1, rayLen) - t0, weatherClouds ? 30000.0 : 15000.0);
    bool marchSlab = rayLen >= t0 && span > 0.0;
    if (!marchSlab) {
        // Geometry IN FRONT of the slab: neutral, and NO temporal
        // resolve — the anchor sits at the slab entry BEHIND the
        // surface, so resolving here blends the previous sky's cloud
        // history onto freshly disoccluded trunks/props (white smears
        // that fade with the EMA on every camera turn).
        fragColor = kHidden;
        return;
    }

    // Amortized march: one pixel in N is marched per frame (N = 2: a
    // checkerboard, 4: one of each 2x2 block); the others carry their
    // reprojected history as is. A pixel with no usable history (off
    // screen last frame, or behind geometry) is marched whatever its
    // turn.
    int every = int(uCloudSheetInfo.w + 0.5);
    if (every > 1 && uTemporalInfo.x < 1.0) {
        ivec2 px = ivec2(gl_FragCoord.xy);
        int frame = int(uTemporalInfo.y);
        bool mine = every >= 4
                        ? ((px.x & 1) + ((px.y & 1) << 1)) ==
                              // 0, 3, 1, 2: opposite corners in turn
                              ((frame & 1) * 3 ^ ((frame >> 1) & 1))
                        : ((px.x + px.y + frame) & 1) == 0;
        if (!mine) {
            vec3 anchorKept =
                uCameraPos.xyz +
                dir * min(t0 + max(span, 0.0) * 0.3, 12000.0);
            vec2 keptUv = temporalReprojectUv(anchorKept, uPrevViewProj);
            if (keptUv.x >= 0.0) {
                vec4 beforeKept = textureGather(uCloudsHistory, keptUv, 3);
                if (max(max(beforeKept.x, beforeKept.y),
                        max(beforeKept.z, beforeKept.w)) <= kHiddenTest) {
                    fragColor = texture(uCloudsHistory, keptUv);
                    return;
                }
            }
        }
    }

    float jitter = ignJitterRolled(gl_FragCoord.xy, uTemporalInfo.y);

    float mu = dot(dir, uSunDirection.xyz);
    float sunUp = max(uSunDirection.y, 0.25);
    float transmit = 1.0;
    vec3 inscatter = vec3(0.0);

    // Step count targets a fixed ~40 m segment (bounded, so tall storm
    // slabs keep resolving their 200 m billows instead of jittering
    // across them), capped for grazing spans — the sampling LOD in
    // cloudDensityVol absorbs whatever the cap under-samples. Geometry
    // before the slab skips it (the air rays above still apply).
    int steps = marchSlab
                    ? int(clamp(span / 40.0, 8.0, float(kStepsMax)))
                    : 0;
    float stepLen = marchSlab ? span / float(steps) : 0.0;
    // Weather-map clouds: the steps GROW with distance (a geometric
    // series over the span), so a grazing ray keeps short segments in the
    // near clouds and spends long ones on the far bank, where a pixel
    // covers a whole cloud anyway.
    float growth = weatherClouds ? max(span / 4000.0, 1.0) : 1.0;
    bool geometric = growth > 1.05;
    float logGrowth = log(growth);
    float emptyUntil = t0; // the last sample found clear air this far
    bool wasEmpty = true;
    for (int i = 0; i < steps; ++i) {
        float d = t0 + (float(i) + jitter) * stepLen;
        if (geometric) {
            float x = (float(i) + jitter) / float(steps);
            float grown = exp(logGrowth * x);
            d = t0 + span * (grown - 1.0) / (growth - 1.0);
            stepLen = span * logGrowth * grown /
                      ((growth - 1.0) * float(steps));
        }
        vec3 p = uCameraPos.xyz + dir * d;
        float density =
            weatherClouds
                ? cloudDensityWeather(p, cloudWeatherCover(p.xz), thick,
                                      uCloudVolShapeInfo.w, stepLen)
                : cloudDensityVol(p, cloudDensityAnalytic(p.xz), thick,
                                  uCloudVolShapeInfo.w, stepLen);
        if (density <= 0.0) {
            emptyUntil = d;
            wasEmpty = true;
            continue;
        }
        float absorb = exp(-density * stepLen);
        if (weatherClouds && wasEmpty) {
            // ENTERING a cloud: one step is optically thick, so the
            // sample that first lands inside decides the pixel — and how
            // deep it happens to land (a few metres, or most of a step)
            // decides how shadowed it reads: the sample shells show as
            // contour lines across the flanks. Bisect back to the surface
            // and light the pixel from just under it.
            float clear = emptyUntil;
            float inside = d;
            for (int k = 0; k < 4; ++k) {
                float mid = 0.5 * (clear + inside);
                vec3 mp = uCameraPos.xyz + dir * mid;
                if (cloudDensityWeather(mp, cloudWeatherCover(mp.xz), thick,
                                        uCloudVolShapeInfo.w, stepLen) >
                    0.0) {
                    inside = mid;
                } else {
                    clear = mid;
                }
            }
            p = uCameraPos.xyz + dir * (inside + min(stepLen * 0.15, 12.0));
        }
        wasEmpty = false;
        float h = clamp((p.y - base) / thick, 0.0, 1.0);
        // Short sun march: 3 taps toward the slab exit, coverage PER
        // TAP — a mid-only tap reported thick cloud at the edges and
        // killed the silver lining exactly where it lives. Distant
        // samples drop to ONE tap (the ½-res pixel out there covers a
        // whole cloud anyway).
        float tauSun = 0.0;
        if (weatherClouds) {
            tauSun = cloudSunDepth(
                p, h, density, thick,
                fract(vec2(jitter, jitter * 7.31) + float(i) * 0.618));
        } else {
            int lightSteps = d > 3000.0 ? 1 : kLightSteps;
            float lightLen = min((top - p.y) / sunUp, thick * 1.5);
            float lstep = lightLen / float(lightSteps);
            for (int j = 0; j < lightSteps; ++j) {
                vec3 lp =
                    p + uSunDirection.xyz * ((float(j) + 0.5) * lstep);
                tauSun += cloudDensityVol(lp, cloudDensityAnalytic(lp.xz),
                                          thick, 0.0, lstep) *
                          lstep;
            }
        }
        // STORM DIMMING, exponential (darkness perception is log — a
        // linear knob on exp(-x) gives even control all the way to
        // black): the whole cloud falls with the weather's coverage the
        // way the ground ambient does, bases fastest. It dims the
        // AMBIENT fully and the sun BODY at 85% — only the edge
        // phenomena (lining, rim) keep their fire: black slabs rimmed
        // with light is the stormy-sunset look.
        // Weather-map clouds: fair-weather cumulus stay white — the
        // dimming only sets in as the sky closes.
        float storm =
            uCloudVolRimInfo.z *
            (weatherClouds ? 0.15 * smoothstep(0.45, 1.0, uCloudInfo.x)
                           : clamp(uCloudInfo.x, 0.0, 1.0));
        float dim = exp(-storm * (0.6 + 0.8 * (1.0 - h)));
        // TWO sun terms: the multi-octave BODY (progressively isotropic
        // by construction — luminous cores, no rim) and the
        // direct-transmission LINING exp(-tau)·HG(high g), which
        // explodes at thin sun-facing edges — THE silver lining.
        // Weather-map clouds: the sun body is the DIFFUSE transmission of
        // a strongly forward-scattering slab, 1 / (1 + k tau) — white at
        // the lit surface whatever the view direction, grey under a
        // thick cloud, never black.
        float body =
            weatherClouds
                ? kWeatherBodyShare / (1.0 + 0.45 * tauSun)
                : mediaMultiOctaveScattering(tauSun, mu,
                                             uCloudVolLightInfo.y);
        float lining =
            exp(-tauSun) * mediaHgPhase(mu, uCloudVolShapeInfo.y);
        float powder = mix(2.0 * mediaPowder(tauSun), 1.0,
                           clamp(mu * 0.5 + 0.5, 0.0, 1.0));
        // The diffuse law already holds the depth falloff.
        powder = weatherClouds ? 1.0 : mix(1.0, powder, uCloudVolShapeInfo.z);
        // The baked depth is exact where the sun march of the FBM clouds
        // over-estimates it, so the same lining gain burns out: the
        // weather-map clouds take a share of it.
        float liningGain =
            uCloudVolLightInfo.w * (weatherClouds ? kWeatherEdgeShare : 1.0);
        float sheetShade = 1.0;
        if (weatherClouds && uCloudLayerInfo.z > 0.0) {
            // A sheet's swell is too gentle to shadow itself (its slopes
            // are flatter than the sun is high), and an evenly lit white
            // surface reads flat. Two cues model it:
            //  - a slope turned away from the sun: a probe 45 m toward
            //    the sun's azimuth lands inside the cloud there;
            //  - a trough sees less sky than a crest.
            vec2 toSun = uSunDirection.xz /
                         max(length(uSunDirection.xz), 1e-3);
            vec3 probe = p + vec3(toSun.x * 45.0, 5.0, toSun.y * 45.0);
            float facing =
                clamp(cloudDensityWeather(probe, cloudWeatherCover(probe.xz),
                                          thick, 0.0, 60.0) /
                          (0.6 * uCloudVolInfo.z),
                      0.0, 1.0);
            float trough = 1.0 - smoothstep(0.5, 0.95, h);
            sheetShade = mix(1.0,
                             (1.0 - uCloudSheetInfo.y * facing) *
                                 (1.0 - uCloudSheetInfo.z * trough),
                             uCloudLayerInfo.z);
            body *= sheetShade;
        }
        vec3 sunTerm =
            uSunColor.rgb *
            ((body * uCloudVolLightInfo.x * mix(1.0, dim, 0.85) +
              lining * liningGain) *
             powder);
        vec3 ambient;
        if (weatherClouds) {
            // Ambient by HEIGHT in the cloud, not by view direction: the
            // tops take the open sky, the bases the light off the ground
            // and the horizon, both shut out by the cloud above.
            vec3 skySide =
                skyGradient(normalize(vec3(dir.x, 0.12, dir.z)));
            // The whole dome lights a top, not the zenith alone: the
            // pale horizon takes the blue out of it.
            vec3 skyTop =
                mix(skyGradient(vec3(0.0, 1.0, 0.0)), skySide, 0.55);
            const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722);
            // The blue fill is what turns the warm sun white on a top.
            skyTop *= 1.1;
            // A base is GREY: lit by the ground and the far horizon, it
            // must not take the sky's blue or it reads as a veil of haze.
            vec3 below =
                vec3(dot(mix(uAmbientColor.rgb, skySide, 0.5), kLuma)) * 0.42;
            float open = mix(0.25, 1.0, exp(-0.15 * tauSun));
            ambient = mix(below, skyTop, h) *
                      (uCloudVolLightInfo.z * dim * open *
                       mix(1.0, sheetShade, 0.6));
        } else {
            ambient = skyGradient(dir) *
                      (uCloudVolLightInfo.z * mix(0.45, 1.1, h) * dim);
        }
        vec3 source = ambient + sunTerm;
        if (weatherClouds) {
            // Aerial perspective: a far cloud takes the colour of the sky
            // behind it, so the layer sinks into the horizon haze.
            source = mix(skyGradient(dir), source,
                         exp(-d / uCloudWeatherInfo.w));
        }
        inscatter += transmit * source * (1.0 - absorb);
        transmit *= absorb;
        if (transmit < 0.005) {
            // An opaque cloud lets NOTHING through: half a percent of the
            // sun disc is still a white disc on the cloud.
            if (weatherClouds) {
                transmit = 0.0;
            }
            break;
        }
    }

    // Silhouette RIM: strongly forward-scattered sun through the pixels
    // where the cloud is thin along the VIEW ray (intermediate final
    // transmittance = the silhouette band). The sun-path lining cannot
    // produce this — its tau knows nothing of the view thickness.
    float rimBand = smoothstep(0.15, 0.55, transmit) *
                    (1.0 - smoothstep(0.85, 0.995, transmit));
    float rimHaze = weatherClouds
                        ? exp(-t0 / uCloudWeatherInfo.w) * kWeatherRimShare
                        : 1.0;
    inscatter += uSunColor.rgb *
                 (rimBand * mediaHgPhase(mu, uCloudVolRimInfo.y) *
                  uCloudVolRimInfo.x * rimHaze);

    vec4 current = vec4(inscatter, transmit);
    current = mix(vec4(0.0, 0.0, 0.0, 1.0), current, horizonFade);

    // Temporal resolve anchored on the slab-entry world point (clouds
    // are world-fixed; the entry point reprojects correctly under
    // camera motion). Distant medium: no near-ghosting concern, use the
    // wide clamp so the EMA converges.
    float alpha = uTemporalInfo.x;
    if (alpha < 1.0) {
        vec3 anchor =
            uCameraPos.xyz +
            dir * min(t0 + max(span, 0.0) * 0.3, 12000.0);
        vec2 prevUv = temporalReprojectUv(anchor, uPrevViewProj);
        // A texel that was behind geometry last frame holds no cloud
        // history: resolving against it draws the trail of every tree
        // the camera slides past, in cloudless sky fading back to cloud.
        vec4 before = textureGather(uCloudsHistory, prevUv, 3);
        bool uncovered =
            max(max(before.x, before.y), max(before.z, before.w)) >
            kHiddenTest;
        if (prevUv.x >= 0.0 && !uncovered) {
            current = temporalResolve(current,
                                      texture(uCloudsHistory, prevUv),
                                      alpha, 3.0);
        }
    }
    fragColor = current;
}
