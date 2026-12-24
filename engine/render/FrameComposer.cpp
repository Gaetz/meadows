#include "engine/render/FrameComposer.hpp"

#include "engine/terrain/WindField.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "engine/render/landscape/GrassSpecies.hpp"
#include "engine/render/landscape/SkyAmbient.hpp"

namespace render {

ComposedFrame composeFrameUniforms(const FrameComposerInputs& in) {
    // Sun position on screen for the god rays; shafts fade as the sun
    // leaves the frame or dips below the horizon.
    Vec2 sunUv { 0.5f, 0.5f };
    f32 shaftFade = 0.0f;
    {
        const Vec4 clip =
            in.viewProj *
            Vec4 { in.cameraPosition + in.sky.sunDirection * 1000.0f, 1.0f };
        if (clip.w > 0.0f) {
            const Vec2 ndc { clip.x / clip.w, clip.y / clip.w };
            sunUv = ndc * 0.5f + Vec2 { 0.5f };
            const f32 edge = glm::max(std::abs(ndc.x), std::abs(ndc.y));
            // The radial march converges fine toward an OFF-SCREEN sun:
            // keep the shafts alive until the sun sits a full screen
            // beyond the edge (side-lit rays), fading gently after.
            shaftFade = (1.0f - glm::smoothstep(1.0f, 2.2f, edge)) *
                        glm::smoothstep(-0.02f, 0.05f, in.sky.sunDirection.y);
        }
    }

    constexpr f32 kCloudCell =
        render::SkySystem::kCloudMapSpan / render::SkySystem::kCloudMapSize;
    render::FrameUniforms base {
        .viewProj = in.viewProj,
        .invViewProj = glm::inverse(in.viewProj),
        .cameraPos = { in.cameraPosition, 1.0f },
        .time = { in.timeSeconds, in.frameIndex, in.atmos.volumetric,
                  static_cast<f32>(in.debugBuffer) },
        .sunDirection = { in.sky.sunDirection, 0.0f },
        .sunColor = { in.sky.sunColor, in.sky.sunDiscIntensity },
        .sunGlowColor = { in.sky.glowColor, 0.0f },
        .ambientColor = { in.sky.ambientColor, in.stylized ? 1.0f : 0.0f },
        .zenithColor = { in.sky.zenithColor, 0.0f },
        .horizonColor = { in.sky.horizonColor, 0.0f },
        .horizonFarColor = { in.sky.horizonFarColor, 0.0f },
        .terrainInfo = { in.seaLevel, in.snowLine, in.splatUvScale,
                         in.reflectionsActive ? 1.0f : 0.0f },
        .postInfo = { in.tonemap ? 1.0f : 0.0f, in.exposure,
                      in.cascadeDebug ? 1.0f : 0.0f,
                      in.atmos.bloomIntensity },
        .fogInfo = { in.atmos.fogDensity, in.atmos.fogHeightFalloff,
                     in.atmos.fogLowBoost, in.atmos.fogStart },
        .sunViewProj = in.cascades.viewProj,
        .cascadeSplits = { in.cascades.splitFar[0], in.cascades.splitFar[1],
                           in.cascades.splitFar[2], 0.0f },
        .shadowInfo = { in.cascades.texelWorld[0], in.cascades.texelWorld[1],
                        in.cascades.texelWorld[2], in.shadowStrength },
        .screenInfo = { static_cast<f32>(in.width),
                        static_cast<f32>(in.height),
                        1.0f / static_cast<f32>(in.width),
                        1.0f / static_cast<f32>(in.height) },
        .cloudInfo = { in.atmos.cloudCoverage, in.atmos.cloudHeight,
                       in.atmos.cloudScale, in.atmos.cloudShadow },
        .sunScreen = { sunUv.x, sunUv.y, shaftFade,
                       in.atmos.godRayIntensity },
        .cloudMapInfo = { std::floor(in.cameraPosition.x / kCloudCell) *
                              kCloudCell,
                          std::floor(in.cameraPosition.z / kCloudCell) *
                              kCloudCell,
                          1.0f / render::SkySystem::kCloudMapSpan, 0.0f },
        .waterMapInfo = in.waterMapInfo,
        .windInfo = { in.windTime, in.atmos.windStrength, in.atmos.waveChop,
                      0.0f },
        // In BASE so the planar-reflection pass gets the same meadow
        // tuning as the main view.
        .grassShapeInfo = in.grassShapeInfo,
        .grassLodInfo = in.grassLodInfo,
        .grassBaseTint = in.grassBaseTint,
        .grassTipTint = in.grassTipTint,
        // BASE too: the reflection pass draws the tree cards.
        // BASE too: the fog applies in the reflection as well.
        .fogSunInfo = { in.atmos.fogSunScatter, in.atmos.fogSunPhase, 0.0f,
                        0.0f },
        // BASE too: the reflection shades with the same ramp.
        .stylizedDiffuseInfo = in.stylizedDiffuseInfo,
        .stylizedShadowInfo = in.stylizedShadowInfo,
        // BASE: the reflection pass shades the meadow identically.
        .grassShadeInfo = in.grassShadeInfo,
        .grassBladeInfo = in.grassBladeInfo,
        .stylizedSpecInfo = in.stylizedSpecInfo,
        // BASE too: the fog's altitude envelope applies in the
        // reflection as well (applyFog reads it).
        .fogLayerInfo = { in.atmos.fogCeiling, in.drawDistance,
                          in.nearRingDistance, 0.0f },
        // BASE: the reflection pass draws the same bark, the same
        // impostor handoff and shades its props with the same interior
        // flag as the main view.
        .vegInfo = { in.barkEnabled ? 1.0f : 0.0f,
                     in.interiorMode ? 1.0f : 0.0f, in.treeFadeEnd,
                     in.treeHandoffBand },
    };

    // Post-init (a C array cannot take a designated initializer from
    // array<>): season lanes are BASE — the reflection pass must show
    // the same autumn/bare canopies as the main view.
    base.seasonInfo = { in.seasonAutumn, in.seasonLeafFall, 0.0f, 0.0f };
    for (u32 i = 0; i < in.leafSeason.size(); ++i) {
        base.leafSeason[i] = in.leafSeason[i];
        base.leafColour[i] = in.leafColour[i];
    }
    base.splatDetailInfo = { in.splatBlendDepth, in.terrainTintStrength,
                             in.splatDetailFade, in.pomDistance };
    // BASE: the reflection dissolves its horizon like the main view.
    // Knee fixed above the froxel reach cap (2 400), so the volumetric
    // band and the weather TOMLs never see the compression.
    base.fogTailInfo = { 2500.0f, in.fogHorizonTail,
                         in.seaQuadHalfSpan, 0.0f };
    base.splatVarietyInfo = { in.splatVariety, in.pomShadowStrength,
                              in.pomDepth, 0.0f };
    // .w = the far-cascade viewport scale (shadow.glsl samples the
    // lower-left quarter of far layers — ShadowMapper contract).
    base.ssaoInfo = { in.ssaoStrength, in.ssaoRadius, in.ssdmAmplitude,
                      in.shadowFarUvScale };
    base.surfSheenInfo = { in.surfAoStrength, in.wetDarken, in.wetSheen,
                           in.snowSheen };
    if (in.grassFlora) {
        const vector<GrassSpeciesParams>& species = in.grassFlora->species;
        const size_t count =
            glm::min<size_t>(species.size(), render::kGrassSpeciesCount);
        for (size_t i = 0; i < count; ++i) {
            const GrassSpeciesParams& s = species[i];
            base.grassSpeciesShape[i] = { s.halfWidth, s.spread, s.lean,
                                          s.stiffness };
            base.grassSpeciesBase[i] = { s.base, s.roundness };
            base.grassSpeciesTip[i] = { s.tip, s.dead };
            base.grassSpeciesColour[i] = { s.colour, s.own };
            base.grassSpeciesHead[i] = { s.headColour,
                                         static_cast<f32>(s.head) };
            base.grassSpeciesHeart[i] = { s.headHeart, s.headSize };
        }
    }

    // Appended lanes (declared after the designated block above): the
    // wind's heading, in BASE so the mirror pass sways the same way.
    base.windDirInfo = { render::terrain::windDirectionFromDegrees(
                             in.atmos.windDirectionDeg),
                         in.windDrift.x, in.windDrift.y };
    // The weather map follows the weather's pattern scale, as the FBM does.
    base.cloudWeatherInfo = in.cloudWeatherInfo;
    base.cloudLayerInfo = in.cloudLayerInfo;
    base.cloudSheetInfo = in.cloudSheetInfo;
    base.heathInfo = in.heathInfo;
    base.steepInfo = in.steepInfo;
    base.stableViewProj = in.stableViewProj;
    base.aaInfo = in.aaInfo;
    if (in.sky.scattered) {
        std::copy(std::begin(in.sky.dome.table), std::end(in.sky.dome.table),
                  base.skyTable);
        std::copy(std::begin(in.sky.dome.haze), std::end(in.sky.dome.haze),
                  base.skyMie);
        base.airInfo = { atmosphere::kRayleigh[0] * in.airDensity,
                         atmosphere::kRayleigh[1] * in.airDensity,
                         atmosphere::kRayleigh[2] * in.airDensity, 1.0f };
    }
    base.reflectInfo = in.reflectInfo;
    base.localExposureInfo = in.localExposureInfo;
    base.farHorizonInfo = in.farHorizonInfo;
    if (in.skyAmbientAmount > 0.0f) {
        const SkyAmbient ambient = evaluateSkyAmbient(
            in.sky, { .cloudCoverage = in.atmos.cloudCoverage,
                      .skyTint = in.skyAmbientTint,
                      .skyEnergy = in.skyAmbientEnergy,
                      .weatherLevel = in.atmos.ambientIntensity,
                      .groundBounce = in.skyAmbientGround });
        base.skyAmbient0 = { ambient.constant, in.skyAmbientAmount };
        base.skyAmbientX = { ambient.x, in.skyBounceBaked ? 1.0f : 0.0f };
        base.skyAmbientY = { ambient.y, in.skyBounceSlope };
        base.skyAmbientZ = { ambient.z, 0.0f };
        base.skyBounce = { ambient.sunBounce, ambient.flatGroundLit };
    }
    base.cloudInfo.y += in.cloudHeightOffset;
    base.cloudWeatherInfo.y *=
        in.atmos.cloudScale / render::SkySystem::kWeatherReferenceScale;
    if (base.cloudWeatherInfo.x > 0.5f) {
        constexpr f32 kSpan = render::SkySystem::kCloudMapSpanWeather;
        constexpr f32 kCell = kSpan / render::SkySystem::kCloudMapSize;
        base.cloudMapInfo = { std::floor(in.cameraPosition.x / kCell) * kCell,
                              std::floor(in.cameraPosition.z / kCell) * kCell,
                              1.0f / kSpan, 0.0f };
        base.cloudMapHistory = in.cloudMapHistory;
    }
    render::FrameUniforms resolved = base;
    resolved.screenGiViewProj = in.screenGiViewProj;
    resolved.screenGiInfo = { in.screenGiHistory ? 1.0f : 0.0f,
                              in.screenGiOcclusion, in.screenGiBounce,
                              in.screenGiRadius };
    resolved.screenGiInfo2 = { static_cast<f32>(in.screenGiSlices),
                               static_cast<f32>(in.screenGiSteps),
                               in.screenGiDistance, in.screenGiThickness };
    if (in.interiorMode) {
        // Interior mode: no sun, no sky glow, dim constant ambient, no
        // fog, no god rays/volumetric — local lights carry the room.
        resolved.sunColor = { 0.0f, 0.0f, 0.0f, 0.0f };
        resolved.sunGlowColor = { 0.0f, 0.0f, 0.0f, 0.0f };
        // H1 (docs/RENDERING.md): the room's ambient follows the outside
        // — daylight from the sun's ELEVATION (same signal as the
        // sun-linked window shafts) times the weather's own ambient scale
        // (storms darken, §2.11: WeatherForm.ambientIntensity reused).
        // The base value stays the artistic floor: at night or with
        // weight 0, the room keeps (1 - weight) of it.
        const f32 daylight =
            glm::smoothstep(-0.08f, 0.25f, in.sky.sunDirection.y);
        const f32 outside = daylight * in.atmos.ambientIntensity;
        const f32 couple =
            glm::clamp(in.interiorDaylightWeight, 0.0f, 1.0f);
        resolved.ambientColor = { in.interiorAmbient *
                                      glm::mix(1.0f, outside, couple),
                                  base.ambientColor.w };
        // The room ambient is authored, not the sky's.
        resolved.skyAmbient0.w = 0.0f;
        resolved.fogInfo = { 0.0f, 0.02f, 0.0f, 100000.0f };
        resolved.airInfo = Vec4 { Vec3 { 0.0f }, resolved.airInfo.w };
        resolved.sunScreen = { 0.5f, 0.5f, 0.0f, 0.0f };
        if (!in.froxelFog) {
            // The 2D march has no business indoors; the froxel volume
            // DOES (H4 dust — its sun term dies with the zeroed
            // sunColor, the lamps and the GI carry the air).
            resolved.time.z = 0.0f;
        }
    }
    // Grade parameters on free .w slots — AFTER the
    // interior override (which zeroes sunGlowColor), so the grade applies
    // in both modes. Neutral values when the A/B toggle is off.
    resolved.sunGlowColor.w = in.grading ? in.gradeVibrance : 0.0f;
    resolved.zenithColor.w = in.grading ? in.gradeSplitTone : 0.0f;
    resolved.horizonColor.w = in.grading ? in.gradeContrast : 1.0f;
    // The effective water surface above the camera (sea /
    // volume top / dry) — the tonemap submersion input.
    resolved.submersionInfo.x = in.waterSurfaceY;
    // The terrain light map info (w = strength, 0 until the first
    // bake lands or when toggled off / indoors).
    resolved.terrainLightInfo = in.terrainLightInfo;
    resolved.terrainLightInfo.w = in.terrainLightActive ? 1.0f : 0.0f;
    // V2 (docs/RENDERING.md): when the volumetric march runs, it OWNS
    // the fog inside its reach — the surfaces' analytic fog starts where
    // the march ends (uFogSunInfo.z, read by applyFog AND as the march
    // length). RESOLVED only: the reflection pass has no volumetric
    // composite and keeps the full analytic fog; night (the march
    // early-outs below the horizon) and interiors stay analytic too.
    if (in.froxelFog && in.atmos.volumetric > 0.003f) {
        // V4/H4: the froxel volume owns the fog to the CSM range — day,
        // night and interiors alike (lamps glow in the dust). INDOORS the
        // reach shrinks to the room scale: all 64 depth slices concentrate
        // inside — ~2.5x finer dust where it is actually seen.
        resolved.fogSunInfo.z =
            volumetricReach(in.interiorMode, in.atmos.fogStart,
                            in.interiorReach);
        if (in.interiorMode) {
            resolved.fogSunInfo.w = in.interiorDustDensity;
        }
    } else if (!in.interiorMode && in.atmos.volumetric > 0.003f &&
               in.sky.sunDirection.y > -0.05f) {
        resolved.fogSunInfo.z = 1400.0f; // 2D march reach (m)
    }
    // Ground mist rides RESOLVED only (no mist composite in the
    // reflection pass) and dies indoors. mistInfo.x == 0 is the one gate
    // every consumer checks.
    if (in.mistActive && !in.interiorMode && in.atmos.mistDensity > 1e-5f) {
        resolved.mistInfo = { in.atmos.mistDensity, in.mistReach,
                              1.0f - in.atmos.mistCoverage,
                              in.mistCoverageSoftness };
        resolved.mistShapeInfo = in.mistShapeInfo;
        resolved.mistMapInfo = in.mistMapInfo;
        resolved.mistDetailInfo = in.mistDetailInfo;
        resolved.mistLightInfo = in.mistLightInfo;
        resolved.mistPuffInfo = in.mistPuffInfo;
    } else {
        resolved.mistInfo = Vec4 { 0.0f };
    }
    resolved.waterDebugInfo = in.waterDebugInfo;
    resolved.waterSimMapInfo = in.waterSimMapInfo;
    resolved.waterSimTuneInfo = in.waterSimTuneInfo;
    for (size_t k = 0; k < in.waterSimFrozen.size(); ++k) {
        resolved.waterSimFrozen[k] = in.waterSimFrozen[k];
    }
    resolved.terrainShadeMapInfo = in.terrainShadeMapInfo;
    resolved.fireScorchInfo = in.fireScorchInfo;
    resolved.fireEmberInfo = in.fireEmberInfo;
    resolved.fireEmberHot = in.fireEmberHot;
    resolved.fireEmberCold = in.fireEmberCold;
    resolved.fireCharInfo = in.fireCharInfo;
    resolved.fireFlameInfo = in.fireFlameInfo;
    resolved.fireFlameLook = in.fireFlameLook;
    resolved.pathMapInfo = in.pathMapInfo;
    resolved.pathLook = in.pathLook;
    resolved.pathLook2 = in.pathLook2;
    resolved.buildingLook = in.buildingLook;
    resolved.buildingLook2 = in.buildingLook2;
    resolved.waterSimOwnerRect = in.waterSimOwnerRect;
    // Volumetric sky clouds ride RESOLVED only: the reflection pass has
    // no clouds composite, so it keeps the 2D dome layer (cloudVolInfo.x
    // stays 0 in base and applyClouds draws there).
    if (!in.interiorMode) {
        resolved.cloudVolInfo = in.cloudVolInfo;
        resolved.cloudVolLightInfo = in.cloudVolLightInfo;
        resolved.cloudVolShapeInfo = in.cloudVolShapeInfo;
        resolved.cloudVolRimInfo = in.cloudVolRimInfo;
    }
    // The GI switch rides RESOLVED only (base = the
    // reflection pass stays Classic — no cascade sampler needed there).
    resolved.giInfo = in.giInfo;
    resolved.giGridInfo = in.giGridInfo;
    resolved.giBandInfo = in.giBandInfo;
    // Clustered forward + the key-shadow atlas ride RESOLVED only (the
    // reflection pass keeps the legacy loop and an empty atlas). The
    // grid's far reach is the froxel slicing's (interior room scale /
    // exterior CSM reach) so both grids share their z slices by
    // construction.
    resolved.clusterInfo = { in.clusteredLights ? 1.0f : 0.0f,
                             volumetricReach(in.interiorMode,
                                             in.atmos.fogStart,
                                             in.interiorReach),
                             0.0f, 0.0f };
    resolved.keyShadowAtlasViewProj = in.keyShadowAtlasViewProj;
    // The player's feet part the grass (off in Fly).
    resolved.grassBendInfo =
        in.grassBend ? Vec4 { in.playerFeet.x, in.playerFeet.z,
                              in.playerFeet.y, 0.85f }
                     : Vec4 { 0.0f };
    // The crossfaded storm front + rain intensity, and the top-down
    // rain-occlusion matrix (ortho, 40 m around the camera). .x carries
    // the raw storm front; rain, wetness and the occlusion matrix all
    // ride .y.
    resolved.stormInfo.x = in.atmos.stormFront;
    resolved.stormInfo.y = in.interiorMode ? 0.0f : in.atmos.rainIntensity;
    if (resolved.stormInfo.y > 0.003f) {
        const Vec3 eye = in.cameraPosition;
        const Mat4 rainView = glm::lookAt(eye + Vec3 { 0.0f, 60.0f, 0.0f },
                                          eye, Vec3 { 0.0f, 0.0f, 1.0f });
        const Mat4 rainProj =
            glm::ortho(-40.0f, 40.0f, -40.0f, 40.0f, 0.0f, 140.0f);
        resolved.rainOcclusionViewProj = rainProj * rainView;
    }
    // Auto-exposure parameters on free .w slots (adapt.frag
    // + the tonemap tap flag).
    resolved.sunDirection.w = in.dt;
    resolved.horizonFarColor.w = in.autoExposureMin;
    resolved.cloudMapInfo.w = in.autoExposureMax;
    resolved.windInfo.w = in.autoExposure ? 1.0f : 0.0f;

    return { base, resolved };
}

} // namespace render
