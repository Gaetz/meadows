#pragma once

#include "engine/core/Defines.hpp"
#include "engine/render/landscape/Atmosphere.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/WatchedPipeline.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

#include <glm/glm.hpp>

namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

class ShaderLibrary;

// Analytic gradient sky + day/night cycle (docs/RENDERING.md). Evaluates the sun and
// sky palette from a time of day; the scene pushes the result into
// FrameUniforms so every shader (terrain lighting now, fog later) reads the
// SAME sun/sky the dome is painted with. The dome itself is one fullscreen
// triangle drawn after the opaque pass at far depth (LessEqual, no write):
// only background pixels get shaded.
class SkySystem {
public:
    // Sun/sky palette for one moment of the day, in LINEAR HDR: the sun
    // exceeds 1 so the filmic tonemap rolls highlights off, and the disc is
    // bright enough to bloom later.
    struct SkyState {
        Vec3 sunDirection {};
        Vec3 sunColor {};
        Vec3 glowColor {};  // sky halo/afterglow — outlives the sun disc
        Vec3 ambientColor {};
        Vec3 zenithColor {};
        Vec3 horizonColor {};     // sun side of the horizon ring
        Vec3 horizonFarColor {};  // opposite side (night arrives there first)
        f32 sunDiscIntensity { 12.0f };
        // The dome itself, when the air's scattering makes it: the three
        // colours above are then read from it, for what needs only one.
        bool scattered { false };
        ScatteredSky dome {};
        // The dome's colour along `dir`, without the sun disc — KEEP IN SYNC
        // with skyGradient (sky.glsl).
        Vec3 radiance(const Vec3& dir) const;
    };

    // Baked cloud field around the camera, rendered once per frame so
    // shadow consumers (terrain/tree/grass lighting, volumetric march)
    // sample a texture: the drifting 2D density of the FBM clouds, or the
    // sun optical depth through the weather-map clouds (cloud_bake.frag).
    static constexpr u32 kCloudMapSize = 512;
    static constexpr f32 kCloudMapSpan = 8192.0f; // meters covered
    // The weather-map clouds are lit through this map, so it reaches the
    // clouds the eye rests on: twice the span, at the weather map's grain.
    static constexpr f32 kCloudMapSpanWeather = 16384.0f;

    // The weather map (cloud_weather.frag): a tileable field baked once,
    // the 2D layout of the weather-map clouds. One tile spans
    // kWeatherMapSpan metres at the reference pattern scale.
    static constexpr u32 kWeatherMapSize = 1024;
    static constexpr f32 kWeatherMapSpan = 32768.0f;
    static constexpr f32 kWeatherReferenceScale = 0.0011f;

    void create(rhi::Device& device, ShaderLibrary& shaders);
    void destroy(rhi::Device& device);
    void refreshPipeline(rhi::Device& device, ShaderLibrary& shaders);

    // Renders the cloud field for this frame. Call before any pass that
    // lights with cloud shadows. Bakes the weather map on its first call.
    // `noiseVolumeGroup` = the shared noise volume the weather-map clouds
    // are shaped with (0 = none: FBM clouds only).
    void bakeCloudMap(rhi::CommandBuffer& cmd,
                      rhi::BindGroupHandle frameBindGroup,
                      rhi::BindGroupHandle noiseVolumeGroup);
    // The cloud field (unit 2) and the weather map (unit 16) for every
    // consumer; bind once per render pass.
    rhi::BindGroupHandle cloudMapBindGroup() const {
        return cloudMapGroup[cloudMapCurrent];
    }
    bool weatherMapReady() const { return weatherBaked; }

    // Draw last in the opaque pass (background pixels only).
    void draw(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup);

    // Weather modifiers layered over the time-of-day palette.
    // `cloudCoverage` [0,1] grays and dims everything toward overcast gloom;
    // the rest lets a weather state color-grade the moment: `warmth` reddens
    // the low-sun palette (haze makes sunsets burn — Porco Rosso skies),
    // `saturation` washes the world toward gray (overcast, storm), and the
    // intensity multipliers dim the light beyond what coverage does.
    struct Weather {
        f32 cloudCoverage { 0.0f };
        f32 sunIntensity { 1.0f };
        f32 ambientIntensity { 1.0f };
        f32 saturation { 1.0f };
        f32 warmth { 0.0f };
    };

    // Pure function of timeOfDay — headless-testable.
    // Two overloads rather than a `= {}` default argument: forming `{}` there
    // needs Weather's default member initializers, which are not available
    // inside the enclosing class definition (Apple clang enforces this rule;
    // gcc accepted it). Callers are unaffected.
    SkyState evaluate(const Weather& weather) const;
    SkyState evaluate() const; // clear-weather defaults

    f32 timeOfDay { 10.5f }; // hours, [0, 24)
    // The sky scattered by the air (Atmosphere.hpp) against the painted
    // gradient (A/B).
    bool scatteredSky { true };

private:
    // evaluate()'s last sky and the sun it was made for (sin(elevation)).
    mutable f32 scatteredFor { -2.0f };
    mutable ScatteredSky scatteredNow {};
    WatchedPipeline pipeline;

    // Two maps, swapped every bake: the bake reads the previous one as
    // its history (cloud_bake.frag averages its dithered samples over
    // the frames).
    rhi::UniqueTexture cloudMap[2];
    rhi::UniqueFramebuffer cloudMapFb[2];
    rhi::UniqueSampler cloudMapSampler;
    rhi::UniqueBindGroup cloudMapGroup[2]; // cloudMap + weatherMap
    u32 cloudMapCurrent { 0 }; // the one last baked
    WatchedPipeline bakePipeline;

    rhi::UniqueTexture weatherMap;
    rhi::UniqueFramebuffer weatherMapFb;
    rhi::UniqueSampler weatherMapSampler; // repeat: the map tiles
    // For the bake of map i: the weather map + the OTHER cloud map.
    rhi::UniqueBindGroup weatherBakeGroup[2];
    WatchedPipeline weatherPipeline;
    bool weatherBaked { false };
};

} // namespace render
