#pragma once

#include <cstddef> // offsetof (the std140 layout lock below)

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"
#include "engine/render/landscape/FrameLanes.hpp"

namespace render {

// Per-frame constants shared by every landscape shader, uploaded once per
// frame to UBO binding 0. Generated lane by lane from MEADOWS_FRAME_LANES
// (FrameLanes.hpp — the table carries each channel's meaning); the GLSL
// FrameUbo block of shaders/frame_ubo.glsl is generated from the same
// table, so both sides cannot drift. std140: every member vec4/mat4-sized.
// To change the UBO: edit the table, regenerate the shader block, run
// tests/FrameLanesTest.cpp (see FrameLanes.hpp for the workflow).
struct FrameUniforms {
#define MEADOWS_FRAME_LANE_INIT(...) { __VA_ARGS__ }
#define MEADOWS_FRAME_LANE_MEMBER(cppType, cppName, init, glslType, glslName, \
                                  count, doc)                                 \
    cppType cppName MEADOWS_FRAME_LANE_INIT init;
    MEADOWS_FRAME_LANES(MEADOWS_FRAME_LANE_MEMBER)
#undef MEADOWS_FRAME_LANE_MEMBER
#undef MEADOWS_FRAME_LANE_INIT
};

// --- std140 layout lock -----------------------------------------------------
// The shaders compile against the GLSL block generated from the same table,
// so a table edit moves both sides together; these asserts pin the byte
// offsets independently of the generator, catching a non-vec4-multiple
// member (std140 padding the C++ struct does not have) and a frame_ubo.glsl
// not regenerated after the edit (its block would then disagree with these
// numbers). After a table edit, rewrite the list: tests/FrameLanesTest.cpp
// walks the lanes and checks each offset against the running std140 size.
static_assert(offsetof(FrameUniforms, viewProj) == 0);
static_assert(offsetof(FrameUniforms, invViewProj) == 64);
static_assert(offsetof(FrameUniforms, cameraPos) == 128);
static_assert(offsetof(FrameUniforms, time) == 144);
static_assert(offsetof(FrameUniforms, sunDirection) == 160);
static_assert(offsetof(FrameUniforms, sunColor) == 176);
static_assert(offsetof(FrameUniforms, sunGlowColor) == 192);
static_assert(offsetof(FrameUniforms, ambientColor) == 208);
static_assert(offsetof(FrameUniforms, zenithColor) == 224);
static_assert(offsetof(FrameUniforms, horizonColor) == 240);
static_assert(offsetof(FrameUniforms, horizonFarColor) == 256);
static_assert(offsetof(FrameUniforms, terrainInfo) == 272);
static_assert(offsetof(FrameUniforms, postInfo) == 288);
static_assert(offsetof(FrameUniforms, fogInfo) == 304);
static_assert(offsetof(FrameUniforms, sunViewProj) == 320);
static_assert(offsetof(FrameUniforms, cascadeSplits) == 512);
static_assert(offsetof(FrameUniforms, shadowInfo) == 528);
static_assert(offsetof(FrameUniforms, screenInfo) == 544);
static_assert(offsetof(FrameUniforms, cloudInfo) == 560);
static_assert(offsetof(FrameUniforms, sunScreen) == 576);
static_assert(offsetof(FrameUniforms, cloudMapInfo) == 592);
static_assert(offsetof(FrameUniforms, waterMapInfo) == 608);
static_assert(offsetof(FrameUniforms, windInfo) == 624);
static_assert(offsetof(FrameUniforms, terrainLightInfo) == 640);
static_assert(offsetof(FrameUniforms, submersionInfo) == 656);
static_assert(offsetof(FrameUniforms, stormInfo) == 672);
static_assert(offsetof(FrameUniforms, rainOcclusionViewProj) == 688);
static_assert(offsetof(FrameUniforms, grassBendInfo) == 752);
static_assert(offsetof(FrameUniforms, grassShapeInfo) == 768);
static_assert(offsetof(FrameUniforms, grassLodInfo) == 784);
static_assert(offsetof(FrameUniforms, grassBaseTint) == 800);
static_assert(offsetof(FrameUniforms, grassTipTint) == 816);
static_assert(offsetof(FrameUniforms, giInfo) == 832);
static_assert(offsetof(FrameUniforms, giGridInfo) == 848);
static_assert(offsetof(FrameUniforms, giBandInfo) == 864);
static_assert(offsetof(FrameUniforms, fogSunInfo) == 880);
static_assert(offsetof(FrameUniforms, stylizedDiffuseInfo) == 896);
static_assert(offsetof(FrameUniforms, stylizedShadowInfo) == 912);
static_assert(offsetof(FrameUniforms, clusterInfo) == 928);
static_assert(offsetof(FrameUniforms, keyShadowAtlasViewProj) == 944);
static_assert(offsetof(FrameUniforms, grassShadeInfo) == 1200);
static_assert(offsetof(FrameUniforms, grassBladeInfo) == 1216);
static_assert(offsetof(FrameUniforms, stylizedSpecInfo) == 1232);
static_assert(offsetof(FrameUniforms, mistInfo) == 1248);
static_assert(offsetof(FrameUniforms, mistShapeInfo) == 1264);
static_assert(offsetof(FrameUniforms, mistMapInfo) == 1280);
static_assert(offsetof(FrameUniforms, mistDetailInfo) == 1296);
static_assert(offsetof(FrameUniforms, mistLightInfo) == 1312);
static_assert(offsetof(FrameUniforms, fogLayerInfo) == 1328);
static_assert(offsetof(FrameUniforms, cloudVolInfo) == 1344);
static_assert(offsetof(FrameUniforms, cloudVolLightInfo) == 1360);
static_assert(offsetof(FrameUniforms, cloudVolShapeInfo) == 1376);
static_assert(offsetof(FrameUniforms, cloudVolRimInfo) == 1392);
static_assert(offsetof(FrameUniforms, mistPuffInfo) == 1408);
static_assert(offsetof(FrameUniforms, waterDebugInfo) == 1424);
static_assert(offsetof(FrameUniforms, seasonInfo) == 1440);
static_assert(offsetof(FrameUniforms, leafSeason) == 1456);
static_assert(offsetof(FrameUniforms, splatDetailInfo) == 1712);
static_assert(offsetof(FrameUniforms, terrainShadeMapInfo) == 1728);
static_assert(offsetof(FrameUniforms, splatVarietyInfo) == 1744);
static_assert(offsetof(FrameUniforms, grassSpeciesShape) == 1760);
static_assert(offsetof(FrameUniforms, grassSpeciesBase) == 2016);
static_assert(offsetof(FrameUniforms, grassSpeciesTip) == 2272);
static_assert(offsetof(FrameUniforms, grassSpeciesColour) == 2528);
static_assert(offsetof(FrameUniforms, grassSpeciesHead) == 2784);
static_assert(offsetof(FrameUniforms, grassSpeciesHeart) == 3040);
static_assert(offsetof(FrameUniforms, ssaoInfo) == 3296);
static_assert(offsetof(FrameUniforms, surfSheenInfo) == 3312);
static_assert(offsetof(FrameUniforms, waterSimMapInfo) == 3328);
static_assert(offsetof(FrameUniforms, waterSimTuneInfo) == 3344);
static_assert(offsetof(FrameUniforms, waterSimFrozen) == 3360);
static_assert(offsetof(FrameUniforms, fireScorchInfo) == 3424);
static_assert(offsetof(FrameUniforms, fireEmberInfo) == 3440);
static_assert(offsetof(FrameUniforms, fireEmberHot) == 3456);
static_assert(offsetof(FrameUniforms, fireEmberCold) == 3472);
static_assert(offsetof(FrameUniforms, fireCharInfo) == 3488);
static_assert(offsetof(FrameUniforms, fireFlameInfo) == 3504);
static_assert(offsetof(FrameUniforms, fireFlameLook) == 3520);
static_assert(offsetof(FrameUniforms, windDirInfo) == 3536);
static_assert(offsetof(FrameUniforms, fogTailInfo) == 3552);
static_assert(offsetof(FrameUniforms, vegInfo) == 3568);
static_assert(offsetof(FrameUniforms, pathMapInfo) == 3584);
static_assert(offsetof(FrameUniforms, pathLook) == 3600);
static_assert(offsetof(FrameUniforms, pathLook2) == 3616);
static_assert(offsetof(FrameUniforms, buildingLook) == 3632);
static_assert(offsetof(FrameUniforms, buildingLook2) == 3648);
static_assert(offsetof(FrameUniforms, waterSimOwnerRect) == 3664);
static_assert(offsetof(FrameUniforms, cloudWeatherInfo) == 3680);
static_assert(offsetof(FrameUniforms, cloudLayerInfo) == 3696);
static_assert(offsetof(FrameUniforms, skyAmbient0) == 3712);
static_assert(offsetof(FrameUniforms, skyAmbientX) == 3728);
static_assert(offsetof(FrameUniforms, skyAmbientY) == 3744);
static_assert(offsetof(FrameUniforms, skyAmbientZ) == 3760);
static_assert(offsetof(FrameUniforms, skyBounce) == 3776);
static_assert(offsetof(FrameUniforms, screenGiViewProj) == 3792);
static_assert(offsetof(FrameUniforms, screenGiInfo) == 3856);
static_assert(offsetof(FrameUniforms, screenGiInfo2) == 3872);
static_assert(offsetof(FrameUniforms, cloudMapHistory) == 3888);
static_assert(offsetof(FrameUniforms, farHorizonInfo) == 3904);
static_assert(offsetof(FrameUniforms, cloudSheetInfo) == 3920);
static_assert(offsetof(FrameUniforms, heathInfo) == 3936);
static_assert(offsetof(FrameUniforms, steepInfo) == 3952);
static_assert(offsetof(FrameUniforms, stableViewProj) == 3968);
static_assert(offsetof(FrameUniforms, aaInfo) == 4032);
static_assert(offsetof(FrameUniforms, skyTable) == 4048);
static_assert(offsetof(FrameUniforms, skyMie) == 4624);
static_assert(offsetof(FrameUniforms, airInfo) == 4816);
static_assert(offsetof(FrameUniforms, reflectInfo) == 4832);
static_assert(offsetof(FrameUniforms, localExposureInfo) == 4848);
static_assert(offsetof(FrameUniforms, leafColour) == 4864);
static_assert(sizeof(FrameUniforms) == 5120,
              "FrameUniforms changed: regenerate frame_ubo.glsl and rewrite "
              "the offset list above (tests/FrameLanesTest.cpp prints both)");

} // namespace render
