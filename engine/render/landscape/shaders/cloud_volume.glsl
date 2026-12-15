// The weather-map cloud volume (requires common.glsl, clouds.glsl built
// with CLOUD_WEATHER_MAP, volumetric_media.glsl). ONE density function for
// the view march (skyclouds.frag) and the sun optical-depth bake
// (cloud_bake.frag): the shadows on the ground and inside the clouds are
// the clouds the sky shows.
//
// The Nubis construction: a 2D envelope from the weather map × a height
// gradient chosen by the cloud type, used as the THRESHOLD of a
// low-frequency 3D noise — the cloud is a 3D form (overhangs, towers,
// detached pieces at the edges), not an extruded mask — then eroded by the
// finer octaves.

layout(binding = 9) uniform sampler3D uNoiseVolume;

// NoiseVolume R tile over 2.5 km: its freq-4 Perlin-Worley lobes span
// ~600 m, the towers of a cumulus. hand-tuned.
const float kCloudFormScale = 1.0 / 2500.0;
const float kCloudFormHalfWave = 300.0;
// The erosion octaves: billows ~200 m, florets ~54 m.
const float kCloudErodeScale = 1.0 / 1600.0;
const float kCloudBillowHalfWave = 100.0;
const float kCloudFloretHalfWave = 27.0;

// The low layer's thickness (m): filling skies tower, sparse skies stay
// shallow, a sheet has its own (WorldRenderer composes it).
float cloudSlabThickness() {
    return uCloudLayerInfo.w;
}

// The direction the sun optical depth is integrated along. Clamped off the
// horizon: a grazing path would run for kilometres through the slab, and
// both the bake and its readers must walk the same line.
vec3 cloudLightDir() {
    vec3 d = uSunDirection.xyz;
    d.y = max(d.y, 0.25);
    return normalize(d);
}

// Local extinction (1/m). `cw` = cloudWeatherCover(p.xz); `detailAmt` = the
// floret edge pass and the domain warp (0 for light samples); `segLen` =
// the caller's segment length — every octave fades to its mean once a
// segment exceeds half its wavelength (under-sampled noise flickers).
float cloudDensityWeather(vec3 p, vec2 cw, float thick, float detailAmt,
                          float segLen) {
    if (cw.x <= 0.0) {
        return 0.0;
    }
    float h = (p.y - uCloudInfo.y) / thick;
    if (h <= 0.0 || h >= 1.0) {
        return 0.0;
    }
    // Height gradient: a flat base, a top set by the cloud type. The
    // envelope NARROWS with height, so the 3D form below decides what
    // rises: a wide base, separate towers above it.
    float sheet = uCloudLayerInfo.z;
    // A sheet's top follows the weather map's cells (crests ~1.6 km
    // apart, troughs uCloudSheetInfo.x of the thickness lower): the
    // swell.
    float topH = mix(mix(0.4, 1.0, cw.y),
                     mix(1.0 - uCloudSheetInfo.x, 1.0, cw.y), sheet);
    float rise = h / topH;
    if (rise >= 1.0) {
        return 0.0;
    }
    // A sheet is full in its lower third, then thins out: the 3D form
    // carves the rest into billows riding the swell.
    float profile = mix(pow(1.0 - rise, 0.6),
                        1.0 - smoothstep(0.3, 1.0, rise), sheet);
    float envelope = cw.x * smoothstep(0.0, 0.07, h) * profile;
    if (envelope <= 0.0) {
        return 0.0;
    }
    vec3 windOfs = vec3(uWindDirInfo.z, 0.0, uWindDirInfo.w) * 18.0;
    float lodForm = clamp(kCloudFormHalfWave / max(segLen, 1.0), 0.0, 1.0);
    float form = texture(uNoiseVolume, (p + windOfs) * kCloudFormScale).r;
    // The Perlin-Worley lane lives in ~[0.35, 0.9]: stretch it to [0, 1]
    // so the envelope threshold sweeps the whole of it.
    form = clamp((mix(0.62, form, lodForm) - 0.35) / 0.55, 0.0, 1.0);
    // How far the form clears the envelope's threshold. The erosion
    // octaves are taken off THIS margin, not off a saturated density: they
    // move the surface itself, so billows and florets carve the whole
    // silhouette instead of fraying a soft rim.
    float margin = form - (1.0 - envelope);
    if (margin <= -0.3) {
        return 0.0;
    }
    float lodBillow =
        clamp(kCloudBillowHalfWave / max(segLen, 1.0), 0.0, 1.0);
    // Domain warp: the erosion swirls and its edges boil instead of
    // sliding past as a decal.
    vec3 warp = vec3(0.0);
    if (detailAmt > 0.0 && lodBillow > 0.02) {
        vec3 warpCoord = (p + windOfs) * (kCloudErodeScale * 0.35) +
                         vec3(0.0, uTime.x * 0.004, 0.0);
        warp = (texture(uNoiseVolume, warpCoord).rgb - 0.5) *
               (90.0 * detailAmt * lodBillow);
    }
    // Wispy Perlin-Worley at the base, round Worley billows at the top.
    vec3 noise =
        texture(uNoiseVolume, (p + windOfs + warp) * kCloudErodeScale).rgb;
    float erode = mix(noise.r, noise.g, clamp(h * 1.4, 0.0, 1.0));
    erode = mix(0.5, erode, lodBillow);
    margin += (erode - 0.5) * uCloudVolInfo.w * 1.3;
    float lodFloret =
        clamp(kCloudFloretHalfWave / max(segLen, 1.0), 0.0, 1.0);
    if (detailAmt > 0.0 && margin < 0.25 && margin > -0.15 &&
        lodFloret > 0.02) {
        float fine =
            texture(uNoiseVolume,
                    (p + windOfs + warp) * (kCloudErodeScale * 3.7))
                .g;
        margin += (mix(0.5, fine, lodFloret) - 0.5) * detailAmt * 0.45;
    }
    float shaped = clamp(margin / 0.15, 0.0, 1.0);
    if (shaped <= 0.0) {
        return 0.0;
    }
    // Denser toward the top: the base stays a little veiled.
    return shaped * uCloudVolInfo.z * mix(0.8, 1.1, h);
}
