#include "engine/render/landscape/SkySystem.hpp"

#include <cmath>

#include <glm/gtc/constants.hpp>

#include "engine/render/ShaderLibrary.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/render/PipelinePresets.hpp"

namespace render {

namespace {

constexpr const char* kSkyShader = "sky";
constexpr const char* kCloudBakeShader = "cloud_bake";
constexpr const char* kWeatherShader = "cloud_weather";

// The palette below is authored in display (sRGB-ish) space — the intuitive
// space to pick colors in. The HDR pipeline lights in linear and re-encodes
// at the tonemap pass, so authored colors convert on the way in.
Vec3 linearize(const Vec3& srgb) {
    return glm::pow(srgb, Vec3 { 2.2f });
}

// Sun radiance in daylight: > 1 on purpose, so lit slopes exceed the display
// range and the filmic curve rolls them off instead of clipping.
constexpr f32 kSunIntensity = 2.6f;

const Vec3 kLuma { 0.299f, 0.587f, 0.114f };

// The dome in the palette's own levels: the air's scattering by day, the
// painted hours where they are lovelier than the truth — the gold of a low
// sun, the indigo of dusk — and the night, which has no sun to scatter.
void paintScattered(SkySystem::SkyState& state, f32 elevation,
                    const ScatteredSky& now) {
    static const f32 kNoonLight =
        glm::dot(atmosphere::sunTransmittance(1.0f), kLuma);
    static const f32 kNoonSky =
        glm::dot(Vec3 { atmosphere::scatter(1.0f).table[33] }, kLuma);
    // The eye makes up for part of what a sinking sun takes away, in the sun
    // and in the sky alike.
    const f32 overhead = glm::dot(Vec3 { now.table[33] }, kLuma);
    const f32 lift = glm::clamp(
        std::pow(kNoonSky / glm::max(overhead, 1.0e-6f), 0.3f), 1.0f, 3.0f);
    const f32 level = kSunIntensity / kNoonLight * lift;
    // Under the truth: the screen has a tenth of the range between a sky and
    // the shade under a tree. hand-tuned
    constexpr f32 kSkyLevel = 0.6f;
    const f32 irradiance = level * glm::pi<f32>() * kSkyLevel;
    const f32 daySky = glm::smoothstep(0.0f, 0.34f, elevation);
    const f32 daySun = glm::smoothstep(0.05f, 0.50f, elevation);

    // The painted gradient is a polynomial of the azimuth too: it fits the
    // same table exactly, its glow around the sun taking the haze's place.
    const SkySystem::SkyState painted = state;
    const Vec3 turned = painted.horizonColor - painted.horizonFarColor;
    for (u32 row = 0; row < ScatteredSky::kRows; ++row) {
        const f32 x = static_cast<f32>(row) / (ScatteredSky::kRows - 1);
        const f32 low = std::pow(1.0f - x * x, 2.5f);
        const Vec3 terms[3] {
            glm::mix(painted.zenithColor,
                     painted.horizonFarColor + turned * 0.25f, low),
            turned * (0.5f * low), turned * (0.25f * low)
        };
        for (u32 term = 0; term < 3; ++term) {
            const u32 at = row * 3 + term;
            state.dome.table[at] =
                glm::mix(Vec4 { terms[term], 0.0f },
                         now.table[at] * irradiance, daySky);
        }
        state.dome.haze[row] =
            glm::mix(Vec4 { painted.glowColor * 0.14f, 0.0f },
                     now.haze[row] * irradiance, daySky);
    }
    state.sunColor =
        glm::mix(painted.sunColor,
                 atmosphere::sunTransmittance(elevation) * level, daySun);

    const Vec3 toward = glm::normalize(Vec3 {
        state.sunDirection.x, 0.0f, state.sunDirection.z });
    const auto low = [&](f32 side) {
        // Across the sun's way, so that its glow does not count as horizon.
        const Vec3 across { -toward.z, 0.0f, toward.x };
        return state.radiance(glm::normalize(
            toward * side + across * 0.6f + Vec3 { 0.0f, 0.06f, 0.0f }));
    };
    state.zenithColor = state.radiance({ 0.0f, 1.0f, 0.0f });
    state.horizonColor = low(1.0f);
    state.horizonFarColor = low(-1.0f);
}

} // namespace

Vec3 SkySystem::SkyState::radiance(const Vec3& dir) const {
    if (scattered) {
        return dome.radiance(dir, sunDirection);
    }
    const Vec2 sunH { sunDirection.x, sunDirection.z };
    const Vec2 dirH { dir.x, dir.z };
    const f32 sunward =
        glm::dot(dirH / glm::max(glm::length(dirH), 1e-4f),
                 sunH / glm::max(glm::length(sunH), 1e-4f)) *
            0.5f +
        0.5f;
    const Vec3 horizon =
        glm::mix(horizonFarColor, horizonColor, sunward * sunward);
    const f32 horizonT =
        std::pow(1.0f - glm::clamp(dir.y, 0.0f, 1.0f), 2.5f);
    Vec3 color = glm::mix(zenithColor, horizon, horizonT);
    const f32 sunAmount = glm::max(glm::dot(dir, sunDirection), 0.0f);
    const f32 lowSun = 1.0f - glm::smoothstep(0.05f, 0.35f, sunDirection.y);
    color += glowColor * (std::pow(sunAmount, 24.0f) * 0.30f);
    color += glowColor * (std::pow(sunAmount, 5.0f) * 0.24f * lowSun);
    return color;
}

SkySystem::SkyState SkySystem::evaluate() const { return evaluate(Weather {}); }

SkySystem::SkyState SkySystem::evaluate(const Weather& weather) const {
    // Sun path: rises +X at 6h, zenith at 12h, sets -X at 18h; a slight +Z
    // tilt keeps noon shadows from degenerating to a point.
    const f32 theta =
        (timeOfDay - 6.0f) / 12.0f * glm::pi<f32>();
    const Vec3 sunDirection = glm::normalize(
        Vec3 { std::cos(theta), std::sin(theta), 0.22f });
    const f32 elevation = sunDirection.y;

    // day: overall daylight amount (ambient + base sky palette).
    const f32 day = glm::smoothstep(-0.08f, 0.25f, elevation);
    // sunUp: the sun stays BRIGHT until the disc actually dips — a cinematic
    // sunset is a red sun, not a dim one.
    const f32 sunUp = glm::smoothstep(-0.06f, 0.03f, elevation);
    // golden: low sun (golden hour); reddening: the last degrees above the
    // horizon, where the disc goes deep red.
    const f32 golden = 1.0f - glm::smoothstep(0.08f, 0.45f, elevation);
    const f32 reddening = 1.0f - glm::smoothstep(-0.02f, 0.15f, elevation);
    // twilight: peaks while the sun crosses the horizon and decays slowly
    // below it — l'heure entre chien et loup: the disc is gone but its
    // scattered light is not (fades out ~50 min after sunset).
    const f32 twilight = glm::smoothstep(-0.22f, -0.02f, elevation) *
                         (1.0f - glm::smoothstep(0.10f, 0.35f, elevation));

    // Dawn/dusk asymmetry. Overnight the air cools and settles: fewer
    // aerosols, more humidity — mornings are clearer and PASTEL (rose,
    // salmon, pale lavender). Daytime convection loads the evening air with
    // dust — sunsets are the fiery orange/indigo ones. `morning` fades over
    // midday; both seams (noon, midnight) sit where twilight is ~0.
    const f32 morning = 1.0f - glm::smoothstep(10.0f, 14.0f, timeOfDay);
    const Vec3 goldenColor = glm::mix(Vec3 { 1.00f, 0.55f, 0.20f },
                                      Vec3 { 1.00f, 0.72f, 0.46f }, morning);
    const Vec3 redColor = glm::mix(Vec3 { 1.00f, 0.22f, 0.05f },
                                   Vec3 { 1.00f, 0.46f, 0.32f }, morning);
    const Vec3 duskZenith = glm::mix(Vec3 { 0.16f, 0.09f, 0.46f },
                                     Vec3 { 0.32f, 0.30f, 0.60f }, morning);
    const Vec3 duskHorizon = glm::mix(Vec3 { 1.00f, 0.38f, 0.10f },
                                      Vec3 { 1.00f, 0.62f, 0.54f }, morning);
    const Vec3 duskAmbient = glm::mix(Vec3 { 0.28f, 0.20f, 0.30f },
                                      Vec3 { 0.30f, 0.27f, 0.35f }, morning);

    SkyState state;
    state.sunDirection = sunDirection;
    Vec3 sun = glm::mix(Vec3 { 1.00f, 0.97f, 0.90f }, goldenColor, golden);
    sun = glm::mix(sun, redColor, reddening);
    state.sunColor = linearize(sun) * (sunUp * kSunIntensity);
    // The halo/afterglow follows the same palette but outlives the disc;
    // cleaner morning air scatters less, so the dawn glow is softer.
    state.glowColor = linearize(sun) * glm::max(sunUp, twilight) *
                      (1.0f - 0.25f * morning) * 1.4f;

    Vec3 zenith = glm::mix(Vec3 { 0.015f, 0.025f, 0.060f },
                           Vec3 { 0.22f, 0.45f, 0.80f }, day);
    // Indigo (dusk) / pale lavender (dawn) band overhead, blending into the
    // warm horizon as a purple-to-rose gradient midway down.
    zenith = glm::mix(zenith, duskZenith, twilight * 0.70f);
    state.zenithColor = linearize(zenith);

    const Vec3 horizonBase = glm::mix(Vec3 { 0.040f, 0.050f, 0.100f },
                                      Vec3 { 0.60f, 0.75f, 0.90f }, day);
    // Sun side gets the warm twilight band; the opposite horizon is already
    // sliding into night while the sun sets.
    state.horizonColor =
        linearize(glm::mix(horizonBase, duskHorizon, twilight * 0.90f));
    state.horizonFarColor =
        linearize(glm::mix(horizonBase, Vec3 { 0.040f, 0.050f, 0.100f },
                           twilight * 0.45f));

    Vec3 ambient = glm::mix(Vec3 { 0.045f, 0.055f, 0.095f },
                            Vec3 { 0.34f, 0.39f, 0.47f }, day);
    // Between dog and wolf the world stays readable: a dim indigo-warm
    // ambient lingers with the afterglow instead of dropping to night.
    ambient = glm::mix(ambient, duskAmbient, twilight * 0.45f);
    state.ambientColor = linearize(ambient);

    if (scatteredSky) {
        state.scattered = true;
        // The sun moves little between two frames: the last sky serves until
        // it has turned by a twentieth of a degree.
        if (std::abs(elevation - scatteredFor) > 0.0009f) {
            scatteredNow = atmosphere::scatter(elevation);
            scatteredFor = elevation;
        }
        paintScattered(state, elevation, scatteredNow);
    }

    // Overcast: heavy cover eats the direct sun first (real overcast light is
    // all-diffuse), grays the sky toward its own luminance, and dims the
    // ambient a little — the world turns gloomy, not just spotted.
    const f32 overcast = glm::clamp(weather.cloudCoverage, 0.0f, 1.0f);
    if (overcast > 0.0f) {
        const auto grayed = [&](const Vec3& c) {
            const f32 luma = glm::dot(c, Vec3 { 0.299f, 0.587f, 0.114f });
            return glm::mix(c, Vec3 { luma * 0.85f + 0.015f },
                            overcast * 0.65f);
        };
        state.sunColor *= 1.0f - 0.75f * overcast;
        state.glowColor *= 1.0f - 0.55f * overcast;
        state.ambientColor *= 1.0f - 0.25f * overcast;
        state.zenithColor = grayed(state.zenithColor);
        state.horizonColor = grayed(state.horizonColor);
        state.horizonFarColor = grayed(state.horizonFarColor);
        if (state.scattered) {
            // The same greying, written for a polynomial's terms: linear,
            // but for its constant, which the first one alone takes.
            const f32 much = overcast * 0.65f;
            for (u32 i = 0; i < std::size(state.dome.table); ++i) {
                const Vec3 c { state.dome.table[i] };
                const f32 luma = glm::dot(c, Vec3 { 0.299f, 0.587f, 0.114f });
                state.dome.table[i] = {
                    glm::mix(c, Vec3 { luma * 0.85f +
                                       (i % 3 == 0 ? 0.015f : 0.0f) }, much),
                    0.0f };
            }
            for (Vec4& haze : state.dome.haze) {
                haze *= 1.0f - 0.55f * overcast;
            }
        }
        state.sunDiscIntensity *= 1.0f - 0.8f * overcast;
    }

    // Weather grading, on top of time-of-day and overcast.
    // Warmth first (a color shift only the low sun feels — haze reddens
    // sunsets), then the intensity multipliers, saturation last so gray
    // weathers stay gray whatever warmth asked for.
    if (weather.warmth > 0.0f) {
        const f32 lowSun = 1.0f - glm::smoothstep(0.05f, 0.35f, elevation);
        const Vec3 warmGain = glm::mix(
            Vec3 { 1.0f }, Vec3 { 1.30f, 0.88f, 0.55f },
            glm::clamp(weather.warmth, 0.0f, 1.0f) * lowSun);
        state.sunColor *= warmGain;
        state.glowColor *= warmGain;
        state.horizonColor *= warmGain;
        // The dust that reddens an evening hangs low.
        for (u32 row = 0; row < ScatteredSky::kRows; ++row) {
            const f32 low = 1.0f - static_cast<f32>(row) /
                                       (ScatteredSky::kRows - 1);
            const Vec4 gain { glm::mix(Vec3 { 1.0f }, warmGain, low * low),
                              0.0f };
            for (u32 term = 0; term < 3; ++term) {
                state.dome.table[row * 3 + term] *= gain;
            }
            state.dome.haze[row] *= Vec4 { warmGain, 0.0f };
        }
    }
    state.sunColor *= weather.sunIntensity;
    state.glowColor *= weather.sunIntensity;
    for (Vec4& haze : state.dome.haze) {
        haze *= weather.sunIntensity;
    }
    state.sunDiscIntensity *= weather.sunIntensity;
    state.ambientColor *= weather.ambientIntensity;
    if (weather.saturation != 1.0f) {
        const auto resaturate = [&](Vec3& c) {
            const f32 luma = glm::dot(c, Vec3 { 0.299f, 0.587f, 0.114f });
            c = glm::mix(Vec3 { luma }, c, weather.saturation);
        };
        resaturate(state.sunColor);
        resaturate(state.glowColor);
        resaturate(state.ambientColor);
        resaturate(state.zenithColor);
        resaturate(state.horizonColor);
        resaturate(state.horizonFarColor);
        for (Vec4& lane : state.dome.table) {
            Vec3 c { lane };
            resaturate(c);
            lane = { c, 0.0f };
        }
        for (Vec4& lane : state.dome.haze) {
            Vec3 c { lane };
            resaturate(c);
            lane = { c, 0.0f };
        }
    }
    return state;
}

void SkySystem::create(rhi::Device& device, ShaderLibrary& shaders) {
    shaders.load(kSkyShader, { render::kFrameUbo },
                 { { "uCloudMap", 2 }, { "uWeatherMap", 16 } });

    if (device.caps().offscreenTargets && device.caps().hdrFormats) {
        for (u32 i = 0; i < 2; ++i) {
            cloudMap[i] = { device, device.createTexture(
                { .width = kCloudMapSize,
                  .height = kCloudMapSize,
                  .format = rhi::TextureFormat::RGBA16F,
                  .filter = rhi::FilterMode::Linear,
                  .usage = rhi::TextureUsage_Sampled |
                           rhi::TextureUsage_RenderAttachment },
                nullptr) };
            cloudMapFb[i] = { device, device.createFramebuffer(
                { .colorAttachments = { { .texture = cloudMap[i] } } }) };
        }
        cloudMapSampler = { device, device.createSampler({}) }; // linear clamp
        weatherMap = { device, device.createTexture(
            { .width = kWeatherMapSize,
              .height = kWeatherMapSize,
              .format = rhi::TextureFormat::RGBA8,
              .filter = rhi::FilterMode::Linear,
              .wrap = rhi::AddressMode::Repeat,
              .usage = rhi::TextureUsage_Sampled |
                       rhi::TextureUsage_RenderAttachment },
            nullptr) };
        weatherMapFb = { device, device.createFramebuffer(
            { .colorAttachments = { { .texture = weatherMap } } }) };
        weatherMapSampler = { device, device.createSampler(
            { .addressU = rhi::AddressMode::Repeat,
              .addressV = rhi::AddressMode::Repeat }) };
        for (u32 i = 0; i < 2; ++i) {
            cloudMapGroup[i] = { device, device.createBindGroup(
                { .entries = { { .binding = 2,
                                 .texture = cloudMap[i],
                                 .sampler = cloudMapSampler },
                               { .binding = 16,
                                 .texture = weatherMap,
                                 .sampler = weatherMapSampler } } }) };
            weatherBakeGroup[i] = { device, device.createBindGroup(
                { .entries = { { .binding = 2,
                                 .texture = cloudMap[1 - i],
                                 .sampler = cloudMapSampler },
                               { .binding = 16,
                                 .texture = weatherMap,
                                 .sampler = weatherMapSampler } } }) };
        }
        shaders.load(kCloudBakeShader, { render::kFrameUbo },
                     { { "uCloudHistory", 2 },
                       { "uNoiseVolume", 9 },
                       { "uWeatherMap", 16 } },
                     "fullscreen");
        shaders.load(kWeatherShader, {}, {}, "fullscreen");
    }
    refreshPipeline(device, shaders);
}

void SkySystem::destroy(rhi::Device& device) {
    (void)device; // Unique handles free through their device
    *this = SkySystem {};
}

void SkySystem::refreshPipeline(rhi::Device& device, ShaderLibrary& shaders) {
    pipeline.ensure(device, shaders, [&] {
        // Fullscreen triangle from gl_VertexID: no vertex buffers at all.
        // Depth GreaterEqual against the reversed far-plane clear (0.0), no
        // write: sky pixels are exactly those the opaque pass left untouched.
        return device.createPipeline(
            { .shader = shaders.get(kSkyShader),
              .depth = render::kDepthBackdrop });
    });
    if (cloudMapFb[0].id() != 0) {
        bakePipeline.ensure(device, shaders, [&] {
            return device.createPipeline(
                { .shader = shaders.get(kCloudBakeShader) });
        });
        weatherPipeline.ensure(device, shaders, [&] {
            return device.createPipeline(
                { .shader = shaders.get(kWeatherShader) });
        });
    }
}

void SkySystem::bakeCloudMap(rhi::CommandBuffer& cmd,
                             rhi::BindGroupHandle frameBindGroup,
                             rhi::BindGroupHandle noiseVolumeGroup) {
    if (cloudMapFb[0].id() == 0 || bakePipeline.id() == 0) {
        return;
    }
    if (!weatherBaked && weatherPipeline.id() != 0) {
        cmd.beginRenderPass({ .framebuffer = weatherMapFb,
                              .loadOp = rhi::LoadOp::DontCare,
                              .depthLoadOp = rhi::LoadOp::DontCare });
        cmd.setPipeline(weatherPipeline);
        cmd.draw(3);
        cmd.endRenderPass();
        weatherBaked = true;
    }
    cloudMapCurrent = 1 - cloudMapCurrent;
    cmd.beginRenderPass({ .framebuffer = cloudMapFb[cloudMapCurrent],
                          .loadOp = rhi::LoadOp::DontCare,
                          .depthLoadOp = rhi::LoadOp::DontCare });
    cmd.setPipeline(bakePipeline);
    cmd.setBindGroup(0, frameBindGroup);
    // The weather map and the PREVIOUS cloud map: the current one is
    // this pass's target.
    cmd.setBindGroup(3, weatherBakeGroup[cloudMapCurrent]);
    if (noiseVolumeGroup.id != 0) {
        cmd.setBindGroup(4, noiseVolumeGroup);
    }
    cmd.draw(3);
    cmd.endRenderPass();
}

void SkySystem::draw(rhi::CommandBuffer& cmd,
                     rhi::BindGroupHandle frameBindGroup) {
    cmd.setPipeline(pipeline);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.draw(3);
}

} // namespace render
