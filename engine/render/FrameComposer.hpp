#pragma once

#include <array>

#include "engine/render/landscape/FrameUniforms.hpp"
#include "engine/render/landscape/ShadowMapper.hpp"
#include "engine/render/landscape/GrassSpecies.hpp"
#include "engine/render/landscape/SkySystem.hpp"
#include "engine/render/AtmosphereParams.hpp"

// The per-frame UBO assembly, extracted from LandscapeScene::render().
// Pure values in, FrameUniforms out — no World, no device — so the
// ~110-line composition is unit-testable headless and the
// WorldRenderer consumes it unchanged. The scene still owns what
// is genuinely frame STATE: the shadow-sun hysteresis, cascade fitting, GPU
// availability checks (they feed `shadowStrength` / `reflectionsActive`), and
// every updateBuffer.

namespace render {

// Everything render() feeds into the frame UBO, as plain values.
struct FrameComposerInputs {
    // View.
    Mat4 viewProj { 1.0f };
    Vec3 cameraPosition { 0.0f };
    u32 width { 1 };
    u32 height { 1 };
    f32 dt { 0.0f };
    f32 timeSeconds { 0.0f };
    f32 frameIndex { 0.0f }; // FrameUniforms::time.y

    // Sky + shadows, evaluated by the caller (SkySystem state, cascade math,
    // GPU-availability gates).
    render::SkySystem::SkyState sky {};
    render::ShadowMapper::Cascades cascades {};
    f32 shadowStrength { 0.0f };

    // Atmosphere + interior reshape.
    AtmosphereParams atmos {};
    bool interiorMode { false };
    f32 interiorReach { 0.0f }; // m, 0 = kInteriorReach
    Vec3 interiorAmbient { 0.0f };
    // H1 (docs/RENDERING.md): how much the interior ambient follows the
    // OUTSIDE (sun elevation x the weather's ambientIntensity) — the
    // Helios model. 0 = the old constant; 1 = fully coupled.
    f32 interiorDaylightWeight { 0.6f };
    // V4/H4: froxel fog active (reach + interior dust routing).
    bool froxelFog { false };
    f32 interiorDustDensity { 0.025f };

    // Terrain / tuning scalars.
    f32 seaLevel { 0.0f };
    f32 snowLine { 0.0f };
    f32 splatUvScale { 0.0f };
    f32 splatBlendDepth { 0.15f }; // height-blend band (0 = plain blend)
    f32 terrainTintStrength { 0.3f }; // macro tint (0 = off)
    f32 splatDetailFade { 24.0f }; // detail-normal fade end (m)
    f32 pomDistance { 12.0f }; // parallax occlusion reach (m, 0 = off)
    f32 splatVariety { 0.5f }; // anti-repetition second tap (0 = off)
    f32 pomShadowStrength { 0.6f }; // POM self-shadow (0 = off)
    f32 pomDepth { 0.03f }; // parallax relief depth (uv units)
    // Terrain surface response (uSurfSheenInfo): AO needs the cooked
    // ORM array — the renderer zeroes it on the procedural fallback.
    f32 surfAoStrength { 0.7f };
    f32 wetDarken { 0.6f };
    f32 wetSheen { 0.5f };
    f32 snowSheen { 0.04f };
    bool barkEnabled { false }; // tree bark textures resident (uVegInfo.x)
    f32 ssaoStrength { 0.85f }; // ssao.frag lanes
    f32 ssaoRadius { 0.7f };    // world radius (m)
    f32 ssdmAmplitude { 0.0f };    // ssdm warp amplitude (m, 0 = off)
    f32 shadowFarUvScale { 1.0f }; // far-cascade viewport scale (shadow.glsl)
    bool reflectionsActive { false };
    // Horizon-closure distance (m) for applyFog — the far-terrain
    // reach when it stands in, else the streaming ring (0 = off).
    f32 drawDistance { 0.0f };
    // The streaming ring itself (m) — the far mesh's sink bias.
    f32 nearRingDistance { 0.0f };
    // Real-tree fade-out distance — the far impostors fade IN against
    // it (uVegInfo.z) so the handoff tracks the vegetation ring.
    f32 treeFadeEnd { 880.0f };
    // Real-tree / impostor handoff (uVegInfo.w): band in metres of the
    // dither dissolve.
    f32 treeHandoffBand { 40.0f };
    // Seasons: autumn tint blend and leaf fall (0..1 each), applied per
    // leaf-mask atlas slot through `leafSeason` (rgb tint, a =
    // seasonality — VegetationSystem::leafSeason()).
    f32 seasonAutumn { 0.0f };
    f32 seasonLeafFall { 0.0f };
    array<Vec4, 8> leafSeason {};

    // Dev toggles (the render panel's A/B state).
    i32 debugBuffer { 0 };
    bool stylized { false };
    bool tonemap { true };
    f32 exposure { 1.0f };
    bool cascadeDebug { false };
    bool grading { false };
    f32 gradeVibrance { 0.0f };
    f32 gradeSplitTone { 0.0f };
    f32 gradeContrast { 1.0f };
    bool autoExposure { false };
    f32 autoExposureMin { 0.0f };
    f32 autoExposureMax { 0.0f };

    // Aux maps, already resolved by their owning systems.
    Vec4 waterMapInfo { 0.0f };
    Vec4 terrainLightInfo { 0.0f }; // xyz from the bake; w rewritten below
    bool terrainLightActive { false };

    // Submersion, wind, grass bend.
    f32 waterSurfaceY { -1.0e6f }; // effective surface above the camera
    f32 windTime { 0.0f };
    Vec2 windDrift { 0.0f };
    bool grassBend { false };  // Play mode with a live body
    Vec3 playerFeet { 0.0f };

    // The meadow grass tuning, pre-packed by the renderer from
    // GrassRenderTuning (see FrameUniforms for the lane meanings).
    Vec4 grassShapeInfo { 0.95f, 0.045f, 12.5f, 25.0f };
    Vec4 grassLodInfo { 10.0f, 70.0f, 0.20f, 1.7f };
    Vec4 grassBaseTint { 1.0f, 1.0f, 1.0f, 140.0f };
    Vec4 grassTipTint { 1.0f, 1.0f, 1.0f, 190.0f };
    Vec4 grassShadeInfo { 1.0f, 0.5f, 0.0f, 0.0f };
    Vec4 grassBladeInfo { 1.0f, 1.0f, 0.0f, 0.0f };
    const GrassFlora* grassFlora { nullptr }; // what grows
    // Foliage-card leaf cutout -> solid mip window (Tree builder).
    Vec4 leafLodInfo { 4.0f, 7.0f, 0.0f, 0.0f };
    // Stylized ramp lanes (see FrameUniforms).
    Vec4 stylizedDiffuseInfo { 0.02f, 0.09f, 0.32f, 0.40f };
    Vec4 stylizedShadowInfo { 0.45f, 0.55f, 0.0f, 0.6f };
    Vec4 stylizedSpecInfo { 0.35f, 0.35f, 24.0f, 0.0f };

    // The GI switch, RESOLVED only — the reflection pass
    // (which copies `base`) keeps the Classic ambient, so it never needs
    // the cascade sampler bound. Defaults = Classic (x = 0).
    Vec4 giInfo {};
    Vec4 giGridInfo {};
    Vec4 giBandInfo { 0.0f, 0.3f, 0.7f, 0.0f }; // band count + AA + floor

    // Clustered forward + key-shadow atlas, RESOLVED only (the reflection
    // pass keeps the legacy nearest-lights loop and an empty atlas): the
    // renderer's GPU-availability gate, and this frame's picked tile
    // matrices (world -> tile clip per slot, zero = empty slot).
    bool clusteredLights { false };
    array<Mat4, 4> keyShadowAtlasViewProj {};

    // Ground mist (mist.frag), RESOLVED only — no mist in the reflection
    // pass or indoors. Density/coverage ride `atmos` (weather-crossfaded);
    // these are the renderer-tuning knobs. atmos.mistDensity == 0 keeps
    // the pass off and its target neutral.
    bool mistActive { false };
    f32 mistCoverageSoftness { 0.6f };
    f32 mistReach { 1200.0f };
    f32 fogHorizonTail { 0.30f }; // applyFog tail past the 2.5 km knee
    f32 seaQuadHalfSpan { 9000.0f }; // water sheet reach (m)
    Vec4 mistShapeInfo { 0.0035f, 0.02f, 0.2f, 49.0f };
    Vec4 mistMapInfo {};    // from MistMap::info()
    // x = NoiseVolume active, y = steps, z = dropout (m), w = sun gain.
    Vec4 mistDetailInfo { 0.0f, 16.0f, 400.0f, 10.0f };
    // x = forward HG lobe g, y = backscatter weight, z = ambient gain,
    // w = ambient floor in shadow.
    Vec4 mistLightInfo { 0.95f, 0.8f, 1.25f, 0.6f };
    // Volumetric sky clouds (RESOLVED only — the reflection pass keeps
    // the 2D dome layer): x = active, y = thickness, z = sigma,
    // w = erosion strength; light = gain/g/ambient.
    Vec4 cloudVolInfo { 0.0f, 440.0f, 0.065f, 0.31f };
    Vec4 cloudVolLightInfo { 19.9f, 0.3f, 0.9f, 30.2f };
    Vec4 cloudVolShapeInfo { 3.4f, 0.8f, 1.0f, 0.5f };
    Vec4 cloudVolRimInfo { 25.0f, 0.75f, 7.4f, 0.0f };
    // Weather-map clouds (BASE: the mirror pass paints the same field):
    // x = active, y = weather-map UVs per metre at the reference cloud
    // scale, z = bank strength, w = haze distance (m).
    Vec4 cloudWeatherInfo { 0.0f, 0.0f, 0.6f, 25000.0f };
    // Cloud layers (BASE): x = high-layer cover, y = its altitude (m),
    // z = sheet amount of the low layer (0 cumulus, 1 one flat sheet),
    // w = the low layer's thickness (m).
    Vec4 cloudLayerInfo { 0.0f, 8000.0f, 0.0f, 440.0f };
    // FrameUniforms::cloudSheetInfo and ::farHorizonInfo, as is.
    Vec4 cloudSheetInfo { 0.38f, 0.45f, 0.4f, 1.0f };
    // FrameUniforms::heathInfo, as is.
    Vec4 heathInfo { 260.0f, 140.0f, 170.0f, 50.0f };
    // FrameUniforms::steepInfo, as is.
    Vec4 steepInfo { 1.0f, 0.28f, 0.45f, 0.0f };
    Vec4 farHorizonInfo { 0.0f };
    // Metres added to the weather's cloud height this frame.
    f32 cloudHeightOffset { 0.0f };
    // Directional sky ambient (BASE; off indoors): how far surfaces use
    // it, how much of the sky's own colour and level it takes, what the
    // ground returns (render::SkyAmbientParams).
    f32 skyAmbientAmount { 0.0f };
    f32 skyAmbientTint { 0.5f };
    f32 skyAmbientEnergy { 0.5f };
    Vec3 skyAmbientGround { 0.13f, 0.12f, 0.08f };
    // The sun bounce reads the terrain light map's baked returns (how
    // sunlit the surrounding ground is, what the slopes above the
    // horizon send) instead of the receiver's own sun visibility;
    // strength of the slope part.
    bool skyBounceBaked { false };
    f32 skyBounceSlope { 1.0f };
    // Screen-space occlusion + bounce (RESOLVED only: the mirror pass
    // has no history of its own). `screenGiHistory` = last frame's
    // result exists and was rendered through `screenGiViewProj`.
    bool screenGiHistory { false };
    Mat4 screenGiViewProj { 1.0f };
    // The view without the frame's sub-pixel offset, and that offset
    // (FrameUniforms::aaInfo).
    Mat4 stableViewProj { 1.0f };
    Vec4 aaInfo { 0.0f };
    // How much thicker than the real one the air is (the world is small).
    f32 airDensity { 3.0f };
    Vec4 reflectInfo { 0.0f };
    Vec4 localExposureInfo { 0.0f };
    // The cloud map baked last frame (FrameUniforms::cloudMapHistory);
    // zero when there is none.
    Vec4 cloudMapHistory { 0.0f };
    f32 screenGiOcclusion { 1.0f };
    f32 screenGiBounce { 1.0f };
    f32 screenGiRadius { 3.0f };   // gather radius (m)
    f32 screenGiDistance { 120.0f }; // faded out past this (m)
    i32 screenGiSlices { 2 };
    i32 screenGiSteps { 6 };
    f32 screenGiThickness { 0.4f };
    Vec4 mistPuffInfo { 0.5f, 0.0f, 0.0f, 0.0f };
    // x = water debug view mode (0 off).
    Vec4 waterDebugInfo { 0.0f, 0.0f, 0.0f, 0.0f };
    // Live water-sim window: xy = origin, z = 1/span, w = valid;
    // tune = trusted inset (m), fade band (m), debug mode.
    Vec4 waterSimMapInfo { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4 waterSimTuneInfo { 64.0f, 32.0f, 0.0f, 0.0f };
    // Frozen sim windows (oldest -> newest; z = 1/span, 0 = empty).
    std::array<Vec4, 4> waterSimFrozen {};
    // Region shading maps (TerrainShadeMap::info()).
    Vec4 terrainShadeMapInfo { 0.0f, 0.0f, 0.0f, 0.0f };
    // Fire scorch mask (FireScorchMap::info()).
    Vec4 fireScorchInfo { 0.0f, 0.0f, 0.0f, 0.0f };
    // The burn front's look (FireLook -> four lanes).
    Vec4 fireEmberInfo { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4 fireEmberHot { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4 fireEmberCold { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4 fireCharInfo { 0.0f, 0.0f, 0.0f, 1.0f };
    Vec4 fireFlameInfo { 0.0f, 0.0f, 30.0f, 1.0f };
    Vec4 fireFlameLook { 1.0f, 0.0f, 0.0f, 0.0f };
    // The trodden paths (TerrainPathMap::info() and its PathLook).
    Vec4 pathMapInfo { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4 pathLook { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4 pathLook2 { 0.0f, 0.0f, 0.0f, 0.0f };
    // Generated buildings (BuildingLook).
    Vec4 buildingLook { 2.4f, 0.0f, 0.0f, 0.0f };
    Vec4 buildingLook2 { 0.0f, 0.0f, 0.0f, 1.0f };
    // WaterSystem::simOwnerRect() (empty = the whole sim window).
    Vec4 waterSimOwnerRect { 0.0f, 0.0f, 0.0f, 0.0f };
};

// The volumetric fog's reach (froxel far AND cluster grid far — the two
// grids share their z slices by construction, docs/RENDERING.md §5 B5, so
// this is the ONE place the formula lives). Exterior: scales with the
// weather's fog start so a far-fog look (high start) pushes the froxel
// band — and its cloud-shadow ray curtains — into the distance instead of
// spending ~90% of the slices on clear air.
// Interior: the room scale by default — all the depth slices concentrate
// where the dust is seen — or what the worldspace asks for when it has
// voids to see across (`interiorReach`, 0 = the default).
inline constexpr f32 kInteriorReach = 48.0f;
inline f32 volumetricReach(bool interiorMode, f32 fogStart,
                           f32 interiorReach = 0.0f) {
    return interiorMode ? (interiorReach > 0.0f
                               ? glm::clamp(interiorReach, 24.0f, 240.0f)
                               : kInteriorReach)
                        : glm::clamp(fogStart * 3.0f, 800.0f, 2400.0f);
}

// The two variants one frame needs. `base` is the raw exterior composition —
// the planar-reflection pass copies it (with its own view matrices) WITHOUT
// the interior/grade/storm patches, exactly as render() always did.
// `resolved` is what the frame UBO uploads (interior override, grading,
// submersion, terrain light, grass bend, storm/rain, auto-exposure applied).
struct ComposedFrame {
    render::FrameUniforms base;
    render::FrameUniforms resolved;
};

ComposedFrame composeFrameUniforms(const FrameComposerInputs& in);

} // namespace render
