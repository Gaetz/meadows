#pragma once

#include "data/forms/Form.hpp"

// Landscape & weather tuning Forms. They live in this lib (not
// game/scenes) so TOOLS see them — the cooker and
// the Game DB editor register every family, and an exe-local Form type is
// invisible to both.
//
// LandscapeTuningForm: every startup value of the 3D landscape renderer
// (§5 precedent: StatsTuningForm). One record, canonical guid, resolved by
// resolveLandscapeTuning(); the scene copies it into plain params.
// WeatherForm: one full weather state, crossfaded by the scene (~30 s).

namespace data {

class FormTypeRegistry;
class FormDatabase;

struct LandscapeTuningForm : Form {
    // Terrain shape (render::TerrainParams).
    u32 terrainSeed { 1337 };
    f32 hillWavelength { 500.0f };
    f32 hillAmplitude { 75.0f };
    f32 mountainWavelength { 2000.0f };
    f32 mountainAmplitude { 270.0f };
    f32 seaLevel { 21.0f }; // keep equal to render::kDefaultSeaLevel
                            // (engine/terrain/TerrainBase.hpp)
    // Streaming ring radius in 64 m chunks — the draw distance
    // ("voir des paysages"); applyFog's horizon closure tracks it.
    // Perf-sensitive: chunks grow as (2r+1)^2.
    i32 terrainViewRadius { 30 };
    // Distant silhouettes past the ring (FarTerrain, ~12 km coarse mesh).
    bool farTerrain { true };
    // The far rings' baked horizons: relief shadows past the light map.
    bool farReliefLight { true };
    bool farHorizon { true }; // the 57.6 km horizon ring
    // Camera drift (m) before the horizon-occlusion table rebakes.
    f32 occlusionRebuildDistance { 24.0f };
    // Shared height pyramid (E3) master switch.
    bool sharedHeightField { true };
    // Tree-bark source textures (diffuse guid; the _nor_gl_/_disp_
    // siblings are derived by filename). Moddable like the terrain
    // arrays — defaults = the shipped oak/pine scans.
    core::Guid barkOakDiffuse {
        *core::Guid::fromString("52035a3f-8246-419a-aa69-a686b0c2e834")
    };
    core::Guid barkPineDiffuse {
        *core::Guid::fromString("8244825d-a9a7-4a30-a8e7-996670193884")
    };
    // Stone of the generated rocks, the same convention (diffuse guid,
    // _nor_gl_/_disp_ siblings): the photos of the terrain's cliff
    // layers, so a rock and the face it stands on agree.
    core::Guid stoneGreyDiffuse {
        *core::Guid::fromString("6d2f4b1e-93a7-4c58-b0e4-5a1c7e9d2f31")
    };
    core::Guid stoneBrownDiffuse {
        *core::Guid::fromString("b84e0c57-2a6d-4f19-8c3b-71d5e4a0963c")
    };
    // The ground's rock layer: what the boulders and pebbles lying on it
    // are made of.
    core::Guid stoneSlateDiffuse {
        *core::Guid::fromString("3c7e9a25-41d8-4b6f-9e02-8d5f1a47c6b3")
    };
    // The ground's cliff layer: what the masoned cliffs are made of, so
    // block and bare face are one stone.
    core::Guid stoneCliffDiffuse {
        *core::Guid::fromString("ef799e3a-c284-4d04-9b13-4a7e35134bcf")
    };
    // Terrain materials.
    f32 snowLine { 165.0f };     // meters
    f32 splatUvScale { 0.25f };  // tiles per meter
    // Height-blend band depth between splat layers (0 = plain weighted
    // blend; ~0.1-0.2 = crisp material interfaces). docs/PAYSAGE.md §1.6.
    f32 splatBlendDepth { 0.15f };
    // Macro-tint strength (0 = off; above ~0.4 the tint crushes the
    // materials' own variation — brief guardrail).
    f32 terrainTintStrength { 0.3f };
    // Near-field detail-normal fade end (meters; 0 = detail off). An
    // unfaded detail normal aliases in the background.
    f32 splatDetailFade { 24.0f };
    // Parallax occlusion mapping reach (meters; 0 = off). Dominant layer
    // only, faded out over the last stretch — THE close-range depth cue
    // of the texturing brief; also its perf hot spot, hence the knob.
    f32 pomDistance { 12.0f };
    // Anti-repetition variety strength (0 = off): a second albedo tap at
    // a non-harmonic frequency (0.37x) modulates each layer, so the 4 m
    // tile grid never repeats exactly. One extra fetch per visible layer.
    f32 splatVariety { 0.5f };
    // POM self-shadow strength (0 = off): sun-side occlusion taps darken
    // the crevices inside the POM reach.
    f32 pomShadowStrength { 0.6f };
    // Parallax relief depth (uv units): how far the POM march displaces.
    f32 pomDepth { 0.03f };
    // Terrain surface response: per-material AO from the cooked ORM
    // (ambient only), wetness darkening (per-pixel baked mask), and the
    // wet/snow sheen — the stylized terrain's only specular, gated to
    // wet or snowy ground.
    f32 surfAoStrength { 0.7f };
    f32 wetDarken { 0.6f };
    f32 wetSheen { 0.5f };
    f32 snowSheen { 0.04f };
    // Cooked terrain material arrays (.mtex asset guids, one per map —
    // docs/archive/audits/2026-07/TERRAIN-TEXTURING.md §4). 0 = procedural splat tiles.
    // Vulkan-only path (caps.textureCompressionBC).
    core::Guid terrainAlbedoArray;
    core::Guid terrainNormalArray;
    core::Guid terrainOrmArray;
    core::Guid terrainHeightArray;
    // Cooked building material arrays (docs/BATI.md): the same .mtex
    // container, the layers of render::BuildingLayer.
    core::Guid buildingAlbedoArray;
    core::Guid buildingNormalArray;
    core::Guid buildingOrmArray;
    core::Guid buildingHeightArray;
    // Cooked dungeon material arrays (docs/DUNGEON-GEN.md): the layers of
    // dungeon::DungeonLayer.
    core::Guid dungeonAlbedoArray;
    core::Guid dungeonNormalArray;
    core::Guid dungeonOrmArray;
    core::Guid dungeonHeightArray;
    // Fog / atmosphere.
    f32 fogDensity { 0.0012f };
    f32 fogHeightFalloff { 0.02f };
    f32 fogLowBoost { 1.6f };
    f32 fogStart { 450.0f };
    // Sun single-scatter phase exponent (docs/RENDERING.md V1): how
    // tightly the fog's sun glow hugs the sun direction. Strength is
    // per-weather (WeatherForm::fogSunScatter).
    f32 fogSunPhase { 4.1f };
    // Fog ceiling falloff baseline (1/m; per-weather override exists).
    f32 fogCeiling { 0.0035f };
    // Post processing.
    f32 exposure { 1.0f };
    f32 bloomIntensity { 0.35f };
    f32 godRayIntensity { 0.6f };
    f32 volumetricIntensity { 1.0f };
    // Deprecated: no screen-space AO in the engine (grounding = terrain
    // light map + contact shadows + baked vertex AO); existing records
    // keep resolving, nothing reads it.
    f32 ssaoStrength { 0.0f };
    // Clouds.
    f32 cloudCoverage { 0.3f };
    f32 cloudShadowStrength { 0.95f };
    f32 cloudHeight { 950.0f };   // meters
    f32 cloudScale { 0.0011f };   // pattern frequency (1/m)
    // Cloud layers of the weather-map clouds: a thin high layer on the
    // dome (cirrus), and how far the low layer turns from separate
    // cumulus into one flat sheet (the sea of clouds).
    f32 highCloudCover { 0.25f };
    f32 cloudStratus { 0.0f };
    // Interior ambient: the interior-mode base light; moddable per §5.
    Vec3 interiorAmbient { 0.16f, 0.15f, 0.14f };
    // H1 (docs/RENDERING.md): coupling of the interior ambient to the
    // outside (sun elevation x weather) — 0 = constant, 1 = full Helios.
    f32 interiorDaylightWeight { 0.6f };
    // Analytical grading:
    // applied in tonemap between ACES and gamma; the scene's A/B toggle
    // sends neutral values (0 / 0 / 1) when off.
    f32 gradeVibrance { 0.3f };   // weighted saturation boost
    f32 gradeSplitTone { 0.35f }; // cool shadows / warm highlights
    f32 gradeContrast { 1.06f };  // pivot 0.5; 1 = neutral
    // Auto-exposure bounds:
    // the adapted exposure is clamped to [min, max]; the Exposure slider
    // becomes the EV bias on top.
    f32 autoExposureMin { 0.4f };
    f32 autoExposureMax { 2.5f };
    // Stylized lighting ramp (stylized.glsl; defaults = the shipped
    // halisavakis cel model). Diffuse: two smoothstep edges (terminator
    // half-tone, then full light) mixed by halfTone; shadow: the CSM
    // snap window plus a floor that keeps shadow pools readable.
    f32 stylizedDiffuseEdge0Start { 0.02f };
    f32 stylizedDiffuseEdge0End { 0.09f };
    f32 stylizedDiffuseEdge1Start { 0.32f };
    f32 stylizedDiffuseEdge1End { 0.40f };
    f32 stylizedHalfTone { 0.6f };
    // CSM snap window: the BotW flat-pool look. Inert while the panel's
    // stylized A/B is off (the branch default — WorldRenderer::stylizedUi).
    f32 stylizedShadowStart { 0.45f };
    f32 stylizedShadowEnd { 0.55f };
    f32 stylizedShadowFloor { 0.0f };
    // Cel specular band on characters/props (mesh/skinned.frag).
    f32 stylizedSpecStrength { 0.35f };
    f32 stylizedSpecThreshold { 0.35f };
    f32 stylizedSpecExponent { 24.0f };
    // CSM texels per cascade side (1024/2048/4096 — the panel's combo).
    i32 shadowResolution { 2048 };
    // Planar-reflection resolution as a fraction of the window
    // (0.25..0.5) — mirror sharpness vs fill rate.
    f32 reflectionScale { 0.5f };
    // Clustered forward (docs/RENDERING.md §5): per-cluster light lists
    // replace the per-pixel 24-light loop and unlock the full budget.
    bool clusteredLights { true };
    // Directional sky ambient (render::SkyAmbient), A/B against the
    // single ambient colour: how much of the sky's own colour and of its
    // own level it takes, and what the ground returns of the light it
    // receives.
    bool skyAmbientDirectional { true };
    f32 skyAmbientTint { 0.5f };
    f32 skyAmbientEnergy { 0.5f };
    Vec3 skyAmbientGround { 0.13f, 0.12f, 0.08f };
    // The ambient's sun bounce from the terrain light map's baked
    // returns (A/B against the receiver's own sun visibility), and the
    // strength of what the slopes above the horizon send.
    bool skyBounceBaked { true };
    f32 skyBounceSlope { 1.0f };
    // Screen-space occlusion + one bounce on the ambient (screengi.frag,
    // half-res): strengths, gather radius, fade distance, and the two
    // sample counts its cost follows.
    bool screenGi { true };
    f32 screenGiOcclusion { 1.0f };
    f32 screenGiBounce { 1.0f };
    f32 screenGiRadius { 3.0f };
    f32 screenGiDistance { 120.0f };
    f32 screenGiThickness { 0.4f }; // m, taken for whatever is on screen
    i32 screenGiSlices { 1 };
    i32 screenGiSteps { 8 };
    // The clear sky as the air scatters it, and how much thicker than the
    // real one that air is (docs/RENDERING.md §3.6).
    bool scatteredSky { true };
    f32 airDensity { 3.0f };
    // What ordinary matter mirrors of the sky and of the sun, and the light
    // that comes through leaves (§3.4).
    f32 reflectSky { 1.0f };
    f32 reflectSun { 0.7f };
    f32 leafTranslucency { 1.0f };
    // The scene's size against the window's, and the temporal anti-aliasing
    // (§3.7).
    f32 renderScale { 1.0f };
    bool temporalAa { true };
    f32 temporalSharpening { 0.8f };
    f32 temporalMipBias { 0.0f };
    // Local exposure (§3.7): how far dark places are lifted and bright ones
    // held, and what the detail over them is given.
    bool localExposure { true };
    f32 localShadows { 0.15f };
    f32 localHighlights { 0.3f };
    f32 localDetail { 1.15f };
    // V4/H4 froxel fog: the A/B against the 2D march, and the interiors'
    // uniform dust density (window projectors carve their slabs in it).
    bool froxelFog { true };
    // Temporal accumulation strength: fraction of the current sample per
    // frame (0.1 = ~90% history; 1 = off).
    f32 froxelTemporalBlend { 0.1f };
    // Dust wisps: 0 = uniform dust, 1 = fully sparse drifting sheets.
    f32 froxelDustNoise { 0.6f };
    f32 interiorDustDensity { 0.025f };
    // Vegetation draw budget, moddable + live-tunable (the vegetation
    // pass is a major GPU cost driver). Radii in 64 m chunks.
    i32 vegViewRadius { 14 };       // resident/drawn ring (~900 m)
    i32 vegHighDetailRadius { 2 };  // full-detail canopies inside (~128 m)
    // 80-face twins inside; 20-face ultra lobes beyond.
    i32 vegLowDetailRadius { 4 };
    // Grass meadow — mirrors render::GrassRenderTuning field for field
    // (defaults MUST match; splatUvScale above feeds the scatter bake).
    // Tints multiply the ground albedo inherited at each blade's root.
    f32 grassHeightScale { 1.0f }; // over the species' own (GrassForms.hpp)
    f32 grassWidthScale { 1.0f };
    f32 grassBladeHeight { 0.95f };
    f32 grassBladeHalfWidth { 0.03f };
    f32 grassDetailNear { 12.5f };
    f32 grassDetailFar { 25.0f };
    f32 grassThinStart { 10.0f };
    f32 grassThinEnd { 70.0f };
    f32 grassFarDensity { 0.20f };
    f32 grassWidthCompensation { 1.7f };
    f32 grassFadeStart { 140.0f };
    f32 grassFadeEnd { 190.0f };
    Vec3 grassBaseTint { 1.0f, 1.0f, 1.0f };
    Vec3 grassTipTint { 1.0f, 1.0f, 1.0f };
    f32 grassRootShade { 0.5f }; // brightness at the foot of a blade
    f32 grassRoundness { 0.45f }; // light turned by the blade's own shape
    f32 grassTurfReach { 34.0f }; // m
    f32 grassRootAo { 1.0f };
    f32 grassSheen { 0.5f };
    f32 grassBladeNormals { 0.0f };
    f32 grassBrightMin { 0.85f };
    f32 grassBrightMax { 1.15f };
    f32 grassMiddleDarken { 0.0f };
    f32 grassBackscatter { 0.0f };
    // Scatter half (render::GrassScatterTuning — re-bakes on change).
    f32 grassSpacing { 0.15f };
    f32 grassTurfSpacing { 0.17f };
    f32 grassPatchBroadScale { 21.0f };
    f32 grassPatchDetailScale { 6.0f };
    f32 grassPatchThresholdLo { 0.47f };
    f32 grassPatchThresholdHi { 0.60f };
    f32 grassPresenceLo { 0.08f };
    f32 grassPresenceHi { 0.40f };
    f32 grassMaterialCutoff { 0.72f };
    // Root tint from a coarse ~8 m lattice instead of one macro-shading
    // eval per corner (A/B — docs/archive/chantiers/CPU-PERF.md).
    bool grassCoarseTint { true };
    // Ground mist structure (mist.frag; density/coverage are per-weather
    // — WeatherForm). Scales in 1/m, lift/reach in meters.
    // applyFog optical-tail factor past the 2.5 km knee (1 = legacy
    // exponential; lower opens the horizon without thinning near haze).
    f32 fogHorizonTail { 0.30f };
    bool mistEnabled { true };
    f32 mistReach { 1200.0f };
    f32 mistLift { 49.0f };
    f32 mistCoverageSoftness { 0.6f };
    f32 mistCoverageScale { 0.0035f };
    f32 mistErosionScale { 0.02f };
    f32 mistErosionStrength { 0.2f };
    f32 mistSunBoost { 10.0f };
    f32 mistSunLobe { 0.95f };     // forward HG g (silver-lining tightness)
    f32 mistBackscatter { 0.8f };  // back-lobe weight
    f32 mistAmbientGain { 1.25f }; // mist body brightness vs the sun beam
    f32 mistShadowFloor { 0.6f };  // ambient kept in CSM/cloud shadow
    bool mistNoiseTexture { true }; // baked volume vs analytic fbm3
    f32 mistDetailDropout { 400.0f };
    i32 mistSteps { 16 };
    f32 mistTemporalBlend { 0.15f };
    f32 mistPuffiness { 0.5f }; // fractal edge florets
    // Volumetric sky clouds (§8): shape + light; coverage/height/scale
    // stay the per-weather cloud fields above.
    bool skyCloudsVolumetric { true };
    f32 skyCloudThickness { 440.0f };
    f32 skyCloudDensity { 0.065f };
    f32 skyCloudErosion { 0.31f };
    f32 skyCloudSunGain { 19.9f };  // body (multi-octave) gain
    f32 skyCloudSunLobe { 0.3f };   // body HG g
    f32 skyCloudAmbientGain { 0.9f };
    f32 skyCloudLiningGain { 30.2f }; // direct-transmission silver lining
    f32 skyCloudLiningLobe { 0.8f };
    f32 skyCloudPowder { 1.0f };
    f32 skyCloudThicknessSpread { 3.4f }; // thickness <-> coverage
    f32 skyCloudPuffiness { 0.5f };       // fractal edge erosion
    f32 skyCloudRimGain { 25.0f };  // view-thin silhouette glow
    f32 skyCloudRimLobe { 0.75f };
    f32 skyCloudBaseDark { 7.4f }; // storm-base ambient occlusion
    // Weather-map clouds (A/B against the FBM clouds): cells and banks
    // from a tileable map, a 3D form, self-shadowing from a baked map.
    bool skyCloudsWeather { true };
    f32 skyCloudBanks { 0.6f };    // how far banks push the local coverage
    f32 skyCloudHaze { 25000.0f }; // fade into the sky behind (m)
    // The cloud base climbs through the day (the air dries as it warms):
    // metres added to the weather's cloud height at mid-afternoon.
    f32 skyCloudDailyRise { 400.0f };
    f32 skyCloudHighHeight { 8000.0f };    // the high layer's altitude (m)
    f32 skyCloudSheetThickness { 260.0f }; // the low layer as a sheet (m)
    // The sea of clouds' modelling: how deep the troughs sink (share of
    // the thickness), the shading of slopes turned from the sun and of
    // the troughs.
    f32 skyCloudSheetSwell { 0.38f };
    f32 skyCloudSheetSlope { 0.45f };
    f32 skyCloudSheetTrough { 0.4f };
    // The sky clouds march one pixel in N per frame (1, 2 or 4).
    i32 skyCloudAmortize { 4 };
    // Screen-space grounding and relief (Post-processing panel).
    bool contactShadows { true };
    bool ssao { false }; // the screen-space bounce holds its place
    f32 ssaoIntensity { 0.85f };
    f32 ssaoRadius { 0.7f }; // meters
    i32 ssdmMode { 2 };      // 0 off, 1 half res, 2 full res
    f32 ssdmAmp { 0.12f };   // meters
    // Subalpine heath stages (terrain.frag deposits): metres BELOW the
    // snow line where each ground starts and where it is fully settled
    // — the dry turf first, the alpine meadow above it.
    f32 heathTurfStart { 260.0f };
    f32 heathTurfFull { 140.0f };
    f32 heathMeadowStart { 170.0f };
    f32 heathMeadowFull { 50.0f };
    // Deprecated: the under-cloud sky-ray tail only lit the air BETWEEN
    // the clouds (the ground-to-cloud shafts are the froxels' job);
    // existing records keep resolving, nothing reads it.
    f32 skyCloudRays { 0.0f };

    // Terrain shape, continued (appended — reflection lists only grow).
    // Defaults MUST match render::TerrainParams.
    i32 terrainOctaves { 5 };
    f32 terrainLacunarity { 2.0f };
    f32 terrainGain { 0.5f };
    f32 mountainMaskLow { 0.45f };
    f32 mountainMaskHigh { 0.75f };
    // Sandbox mode: infinite generated terrain — super-tiles baked and
    // cached around the player (seed = terrainSeed), analytic macro as
    // the far fallback. The MAIN MENU drives this at runtime (story /
    // sandbox); true here forces sandbox from data (headless/mods).
    bool sandboxTerrain { false };
    // Snow altitude of the sandbox world (its peaks top ~1600 m; the
    // story world keeps `snowLine` above).
    f32 sandboxSnowLine { 950.0f };
    // The worldspace the game boots into, by GUID — replaces the old
    // editorId string lookup ("Overworld"), which broke the day two
    // records shipped with that name. Null = legacy editorId fallback.
    core::Guid startWorldspace;
    // Named tree-type records (editorId in the TreeCreationScene
    // library) assigned to the scatter's variant-slot partition:
    // broadleaf = the low slots, conifer = the high ones (the altitude
    // bands pick among them). Empty = every slot follows the default
    // *TreeTuningForm records.
    str broadleafTreeType {};
    str coniferTreeType {};
    str bushTreeType {};
    // The tree line as a fraction of the snow line (scatter + far
    // fringe); real treelines sit well under the permanent snow.
    f32 treeLineFactor { 0.82f };
    // The forest's scale range over the generated tree meshes (5 to 9 m
    // tall at scale 1): how tall the trees stand against a house.
    f32 treeScaleMin { 2.2f };
    f32 treeScaleMax { 4.5f };
    // The cliff outcrops (docs/PAYSAGE.md): on or off (A/B), the share
    // of its candidates a full cliff face keeps, and their scale range
    // over the generated masses (about 10 m wide at scale 1).
    bool outcrops { false };
    f32 outcropDensity { 1.0f };
    f32 outcropScaleMin { 0.8f };
    f32 outcropScaleMax { 2.5f };
    // The masoned cliffs (docs/PAYSAGE.md): steep ground rebuilt as
    // fitted blocks. On or off (A/B), how far they are drawn, and the
    // blocks: the largest bed and block, how many times a cell may
    // split, the beds' dip, how far a front stands off the ground.
    bool cliffMasonry { true };
    f32 cliffReach { 500.0f };
    f32 cliffBedThickness { 40.0f };
    f32 cliffBlockLength { 68.0f };
    i32 cliffLevels { 2 };
    f32 cliffSplitChance { 0.0f };
    f32 cliffBedSplitChance { 0.3f }; // a split cuts the height this often
    f32 cliffEdgeCutChance { 0.75f };  // a pillar's front edge cut off
    f32 cliffTopDrop { 6.0f };         // m: pillars of uneven height
    f32 cliffDipDeg { 4.0f };
    f32 cliffReliefMin { 3.5f };
    f32 cliffReliefMax { 8.0f };
    f32 cliffBedStep { 0.3f }; // ledges across a buttress, 0 = none
    f32 cliffUpright { 0.85f }; // 0 fronts lean as the ground, 1 vertical
    i32 cliffFrontFacets { 3 };     // folds of a front
    f32 cliffFacetBendDeg { 14.0f };
    f32 cliffBevel { 0.25f };       // m: rounded edges, 0 = sharp
    f32 cliffCrownBevel { 0.6f };   // m: the rounded shoulder of a top
    // Ledges on ground short of a wall (rock::CliffParams).
    f32 cliffWallSlope { 0.5f };
    f32 cliffWallUpright { 0.15f }; // fronts on walls: 0 lean, 1 vertical
    f32 cliffLedgePeriod { 30.0f }; // m of height, band + bare slope
    f32 cliffLedgeShare { 0.5f };   // 1 = no bare slope anywhere
    // Steep ground (terrain.frag, FrameUniforms::steepInfo): the rock
    // and cliff layers read from the side. Strength 0 = off (the A/B),
    // then the slopes (1 - normal.y) it starts at and is whole at.
    f32 steepSideStrength { 1.0f };
    f32 steepSideStart { 0.28f };
    f32 steepSideFull { 0.45f };
    // Seasons (until a season system drives them live): autumn color
    // blend and deciduous leaf fall, 0..1 — species weight them by
    // their own `seasonality`.
    f32 seasonAutumn { 0.0f };
    f32 seasonLeafFall { 0.0f };
    // Sandbox elevation recurve (MacroParams::recurve*): curve outputs
    // at normalized inputs 1/4, 1/2, 3/4 — 0.25/0.5/0.75 = identity.
    // Part of the map cache key (game::mapBakeKey) with seaLevel and
    // the generation pupitre: a change re-bakes the map on demand.
    f32 terrainRecurveLow { 0.25f };
    f32 terrainRecurveMid { 0.5f };
    f32 terrainRecurveHigh { 0.75f };
    // Windowed water sim (render panel "Water" / Sim window): the
    // panel edits WaterSystem::SimConfig live, these are the startup
    // values. Defaults mirror SimConfig — keep them in sync.
    bool waterSimEnabled { true };
    f32 waterSimSpan { 512.0f };
    f32 waterSimTexel { 2.0f };
    i32 waterSimMaxSubsteps { 4 };
    f32 waterSimTimeScale { 2.0f };
    f32 waterSimRainRate { 4.0e-6f }; // m/s (panel shows mm/h)
    f32 waterSimFadeBand { 32.0f };
    bool waterSimSettleGated { true };
    f32 waterSimPinRiverHalfWidth { 4.0f };
    f32 waterSimReservoirOutflow { 2.0f };
    // Baked river/spring inflow multiplier at the sim window's entries
    // (1 = the true runoff law).
    f32 waterSimBakedDischargeBoost { 3.0f };
    bool waterSimRainPuddles { true };

    REFLECT_BEGIN(LandscapeTuningForm, Form)
        REFLECT_FIELD(terrainSeed)
        REFLECT_FIELD(hillWavelength)
        REFLECT_FIELD(hillAmplitude)
        REFLECT_FIELD(mountainWavelength)
        REFLECT_FIELD(mountainAmplitude)
        REFLECT_FIELD_RANGE(seaLevel, 0.0f, 60.0f, 0)
        REFLECT_FIELD(terrainViewRadius)
        REFLECT_FIELD(farTerrain)
        REFLECT_FIELD(farReliefLight)
        REFLECT_FIELD(farHorizon)
        REFLECT_FIELD_RANGE(occlusionRebuildDistance, 8.0f, 64.0f, 0)
        REFLECT_FIELD(sharedHeightField)
        REFLECT_FIELD(barkOakDiffuse)
        REFLECT_FIELD(barkPineDiffuse)
        REFLECT_FIELD(stoneGreyDiffuse)
        REFLECT_FIELD(stoneBrownDiffuse)
        REFLECT_FIELD(stoneSlateDiffuse)
        REFLECT_FIELD(stoneCliffDiffuse)
        REFLECT_FIELD(snowLine)
        REFLECT_FIELD(splatUvScale)
        REFLECT_FIELD(splatBlendDepth)
        REFLECT_FIELD(terrainTintStrength)
        REFLECT_FIELD(splatDetailFade)
        REFLECT_FIELD(pomDistance)
        REFLECT_FIELD(splatVariety)
        REFLECT_FIELD(pomShadowStrength)
        REFLECT_FIELD(pomDepth)
        REFLECT_FIELD(surfAoStrength)
        REFLECT_FIELD(wetDarken)
        REFLECT_FIELD(wetSheen)
        REFLECT_FIELD(snowSheen)
        REFLECT_FIELD(terrainAlbedoArray)
        REFLECT_FIELD(terrainNormalArray)
        REFLECT_FIELD(terrainOrmArray)
        REFLECT_FIELD(terrainHeightArray)
        REFLECT_FIELD(buildingAlbedoArray)
        REFLECT_FIELD(buildingNormalArray)
        REFLECT_FIELD(buildingOrmArray)
        REFLECT_FIELD(buildingHeightArray)
        REFLECT_FIELD(dungeonAlbedoArray)
        REFLECT_FIELD(dungeonNormalArray)
        REFLECT_FIELD(dungeonOrmArray)
        REFLECT_FIELD(dungeonHeightArray)
        REFLECT_FIELD_RANGE(fogDensity, 0.0f, 0.004f, 4, true)
        REFLECT_FIELD_RANGE(fogHeightFalloff, 0.001f, 0.08f, 3, true)
        REFLECT_FIELD_RANGE(fogLowBoost, 0.0f, 5.0f, 1)
        REFLECT_FIELD_RANGE(fogStart, 0.0f, 500.0f, 0)
        REFLECT_FIELD_RANGE(fogSunPhase, 1.0f, 32.0f, 1, true)
        REFLECT_FIELD_RANGE(fogCeiling, 0.0005f, 0.03f, 4, true)
        REFLECT_FIELD_RANGE(exposure, 0.25f, 3.0f, 2)
        REFLECT_FIELD_RANGE(bloomIntensity, 0.0f, 1.5f, 2)
        REFLECT_FIELD_RANGE(godRayIntensity, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(volumetricIntensity, 0.0f, 3.0f, 2)
        REFLECT_FIELD_FLAGS(ssaoStrength, reflect::Deprecated)
        REFLECT_FIELD_RANGE(cloudCoverage, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cloudShadowStrength, 0.0f, 1.0f, 2)
        REFLECT_FIELD(cloudHeight)
        REFLECT_FIELD(cloudScale)
        REFLECT_FIELD_RANGE(highCloudCover, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cloudStratus, 0.0f, 1.0f, 2)
        REFLECT_FIELD(interiorAmbient)
        REFLECT_FIELD_RANGE(interiorDaylightWeight, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(gradeVibrance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(gradeSplitTone, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(gradeContrast, 0.8f, 1.4f, 2)
        REFLECT_FIELD_RANGE(autoExposureMin, 0.1f, 1.0f, 2)
        REFLECT_FIELD_RANGE(autoExposureMax, 1.0f, 6.0f, 2)
        REFLECT_FIELD_RANGE(stylizedDiffuseEdge0Start, -0.2f, 0.5f, 3)
        REFLECT_FIELD_RANGE(stylizedDiffuseEdge0End, -0.2f, 0.5f, 3)
        REFLECT_FIELD_RANGE(stylizedDiffuseEdge1Start, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(stylizedDiffuseEdge1End, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(stylizedHalfTone, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(stylizedShadowStart, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(stylizedShadowEnd, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(stylizedShadowFloor, 0.0f, 0.8f, 2)
        REFLECT_FIELD_RANGE(stylizedSpecStrength, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(stylizedSpecThreshold, 0.05f, 1.0f, 2)
        REFLECT_FIELD_RANGE(stylizedSpecExponent, 4.0f, 64.0f, 0)
        REFLECT_FIELD_RANGE(shadowResolution, 1024.0f, 4096.0f)
        REFLECT_FIELD_RANGE(reflectionScale, 0.25f, 0.5f, 2)
        REFLECT_FIELD(clusteredLights)
        REFLECT_FIELD(skyAmbientDirectional)
        REFLECT_FIELD_RANGE(skyAmbientTint, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(skyAmbientEnergy, 0.0f, 1.0f, 2)
        REFLECT_FIELD(skyAmbientGround)
        REFLECT_FIELD(skyBounceBaked)
        REFLECT_FIELD_RANGE(skyBounceSlope, 0.0f, 3.0f, 2)
        REFLECT_FIELD(screenGi)
        REFLECT_FIELD_RANGE(screenGiOcclusion, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(screenGiBounce, 0.0f, 4.0f, 2)
        REFLECT_FIELD_RANGE(screenGiRadius, 0.5f, 12.0f, 1)
        REFLECT_FIELD_RANGE(screenGiDistance, 20.0f, 400.0f, 0)
        REFLECT_FIELD_RANGE(screenGiThickness, 0.05f, 2.0f, 2)
        REFLECT_FIELD_RANGE(screenGiSlices, 1.0f, 4.0f)
        REFLECT_FIELD_RANGE(screenGiSteps, 2.0f, 12.0f)
        REFLECT_FIELD(scatteredSky)
        REFLECT_FIELD_RANGE(airDensity, 0.0f, 10.0f, 1)
        REFLECT_FIELD_RANGE(reflectSky, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(reflectSun, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(leafTranslucency, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(renderScale, 0.5f, 1.0f, 2)
        REFLECT_FIELD(temporalAa)
        REFLECT_FIELD_RANGE(temporalSharpening, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(temporalMipBias, -1.5f, 0.5f, 2)
        REFLECT_FIELD(localExposure)
        REFLECT_FIELD_RANGE(localShadows, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(localHighlights, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(localDetail, 0.5f, 2.0f, 2)
        REFLECT_FIELD(froxelFog)
        REFLECT_FIELD_RANGE(froxelTemporalBlend, 0.02f, 1.0f, 2)
        REFLECT_FIELD_RANGE(froxelDustNoise, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(interiorDustDensity, 0.0f, 0.12f, 3)
        REFLECT_FIELD_RANGE(vegViewRadius, 4.0f, 24.0f)
        REFLECT_FIELD_RANGE(vegHighDetailRadius, 0.0f, 8.0f)
        REFLECT_FIELD_RANGE(vegLowDetailRadius, 2.0f, 12.0f)
        REFLECT_FIELD_RANGE(grassHeightScale, 0.2f, 3.0f, 2)
        REFLECT_FIELD_RANGE(grassWidthScale, 0.2f, 4.0f, 2)
        REFLECT_FIELD_FLAGS(grassBladeHeight, reflect::Deprecated)
        REFLECT_FIELD_FLAGS(grassBladeHalfWidth, reflect::Deprecated)
        REFLECT_FIELD_RANGE(grassDetailNear, 2.0f, 60.0f, 0)
        REFLECT_FIELD_RANGE(grassDetailFar, 5.0f, 120.0f, 0)
        REFLECT_FIELD_RANGE(grassThinStart, 2.0f, 100.0f, 0)
        REFLECT_FIELD_RANGE(grassThinEnd, 20.0f, 200.0f, 0)
        REFLECT_FIELD_RANGE(grassFarDensity, 0.05f, 1.0f, 2)
        REFLECT_FIELD_RANGE(grassWidthCompensation, 0.0f, 3.0f, 1)
        REFLECT_FIELD_RANGE(grassFadeStart, 40.0f, 300.0f, 0)
        REFLECT_FIELD_RANGE(grassFadeEnd, 60.0f, 350.0f, 0)
        REFLECT_FIELD(grassBaseTint)
        REFLECT_FIELD(grassTipTint)
        REFLECT_FIELD_RANGE(grassRootShade, 0.1f, 1.0f, 2)
        REFLECT_FIELD_RANGE(grassRoundness, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(grassTurfReach, 0.0f, 90.0f, 0)
        REFLECT_FIELD_FLAGS(grassRootAo, reflect::Deprecated)
        REFLECT_FIELD_RANGE(grassSheen, 0.0f, 1.0f, 2)
        REFLECT_FIELD_FLAGS(grassBladeNormals, reflect::Deprecated)
        REFLECT_FIELD_RANGE(grassBrightMin, 0.5f, 2.0f, 2, false, 0.01f)
        REFLECT_FIELD_RANGE(grassBrightMax, 0.5f, 2.0f, 2, false, 0.01f)
        REFLECT_FIELD_FLAGS(grassMiddleDarken, reflect::Deprecated)
        REFLECT_FIELD_FLAGS(grassBackscatter, reflect::Deprecated)
        REFLECT_FIELD_RANGE(grassSpacing, 0.08f, 0.5f, 2)
        REFLECT_FIELD_RANGE(grassTurfSpacing, 0.15f, 1.0f, 2)
        REFLECT_FIELD_RANGE(grassPatchBroadScale, 4.0f, 60.0f, 0)
        REFLECT_FIELD_RANGE(grassPatchDetailScale, 1.0f, 20.0f, 0)
        REFLECT_FIELD_RANGE(grassPatchThresholdLo, 0.0f, 1.0f, 2, false, 0.005f)
        REFLECT_FIELD_RANGE(grassPatchThresholdHi, 0.0f, 1.0f, 2, false, 0.005f)
        REFLECT_FIELD_RANGE(grassPresenceLo, 0.0f, 1.0f, 2, false, 0.005f)
        REFLECT_FIELD_RANGE(grassPresenceHi, 0.0f, 1.0f, 2, false, 0.005f)
        REFLECT_FIELD_RANGE(grassMaterialCutoff, 0.0f, 1.0f, 2)
        REFLECT_FIELD(grassCoarseTint)
        REFLECT_FIELD(mistEnabled)
        REFLECT_FIELD_RANGE(fogHorizonTail, 0.05f, 1.0f, 2)
        REFLECT_FIELD_RANGE(mistReach, 200.0f, 4000.0f, 0)
        REFLECT_FIELD_RANGE(mistLift, 0.0f, 60.0f, 1)
        REFLECT_FIELD_RANGE(mistCoverageSoftness, 0.02f, 1.0f, 2)
        REFLECT_FIELD_RANGE(mistCoverageScale, 0.0005f, 0.04f, 4, true)
        REFLECT_FIELD_RANGE(mistErosionScale, 0.01f, 1.6f, 3, true)
        REFLECT_FIELD_RANGE(mistErosionStrength, 0.0f, 0.95f, 2)
        REFLECT_FIELD_RANGE(mistSunBoost, 0.0f, 16.0f, 1)
        REFLECT_FIELD_RANGE(mistSunLobe, 0.0f, 0.95f, 2)
        REFLECT_FIELD_RANGE(mistBackscatter, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(mistAmbientGain, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(mistShadowFloor, 0.0f, 1.0f, 2)
        REFLECT_FIELD(mistNoiseTexture)
        REFLECT_FIELD_RANGE(mistDetailDropout, 100.0f, 1200.0f, 0)
        REFLECT_FIELD_RANGE(mistSteps, 4.0f, 64.0f)
        REFLECT_FIELD_RANGE(mistTemporalBlend, 0.05f, 1.0f, 2)
        REFLECT_FIELD_RANGE(mistPuffiness, 0.0f, 1.0f, 2)
        REFLECT_FIELD(skyCloudsVolumetric)
        REFLECT_FIELD_RANGE(skyCloudThickness, 80.0f, 800.0f, 0)
        REFLECT_FIELD_RANGE(skyCloudDensity, 0.002f, 0.12f, 3, true)
        REFLECT_FIELD_RANGE(skyCloudErosion, 0.0f, 0.95f, 2)
        REFLECT_FIELD_RANGE(skyCloudSunGain, 0.0f, 40.0f, 1)
        REFLECT_FIELD_RANGE(skyCloudSunLobe, 0.0f, 0.95f, 2)
        REFLECT_FIELD_RANGE(skyCloudAmbientGain, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(skyCloudLiningGain, 0.0f, 60.0f, 1)
        REFLECT_FIELD_RANGE(skyCloudLiningLobe, 0.5f, 0.97f, 2)
        REFLECT_FIELD_RANGE(skyCloudPowder, 0.0f, 1.5f, 2)
        REFLECT_FIELD_RANGE(skyCloudThicknessSpread, 0.0f, 4.0f, 2)
        REFLECT_FIELD_RANGE(skyCloudPuffiness, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(skyCloudRimGain, 0.0f, 30.0f, 1)
        REFLECT_FIELD_RANGE(skyCloudRimLobe, 0.5f, 0.97f, 2)
        REFLECT_FIELD_RANGE(skyCloudBaseDark, 0.0f, 10.0f, 2)
        REFLECT_FIELD(skyCloudsWeather)
        REFLECT_FIELD_RANGE(skyCloudBanks, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(skyCloudHaze, 5000.0f, 60000.0f, 0)
        REFLECT_FIELD_RANGE(skyCloudDailyRise, 0.0f, 1500.0f, 0)
        REFLECT_FIELD_RANGE(skyCloudHighHeight, 3000.0f, 12000.0f, 0)
        REFLECT_FIELD_RANGE(skyCloudSheetThickness, 60.0f, 600.0f, 0)
        REFLECT_FIELD_RANGE(skyCloudSheetSwell, 0.0f, 0.8f, 2)
        REFLECT_FIELD_RANGE(skyCloudSheetSlope, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(skyCloudSheetTrough, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(skyCloudAmortize, 1.0f, 4.0f)
        REFLECT_FIELD(contactShadows)
        REFLECT_FIELD(ssao)
        REFLECT_FIELD_RANGE(ssaoIntensity, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(ssaoRadius, 0.2f, 2.0f, 2)
        REFLECT_FIELD_RANGE(ssdmMode, 0.0f, 2.0f)
        REFLECT_FIELD_RANGE(ssdmAmp, 0.02f, 0.3f, 2)
        REFLECT_FIELD_RANGE(heathTurfStart, 0.0f, 600.0f, 0)
        REFLECT_FIELD_RANGE(heathTurfFull, 0.0f, 600.0f, 0)
        REFLECT_FIELD_RANGE(heathMeadowStart, 0.0f, 600.0f, 0)
        REFLECT_FIELD_RANGE(heathMeadowFull, 0.0f, 600.0f, 0)
        REFLECT_FIELD_FLAGS(skyCloudRays, reflect::Deprecated)
        REFLECT_FIELD(terrainOctaves)
        REFLECT_FIELD(terrainLacunarity)
        REFLECT_FIELD(terrainGain)
        REFLECT_FIELD(mountainMaskLow)
        REFLECT_FIELD(mountainMaskHigh)
        REFLECT_FIELD(sandboxTerrain)
        REFLECT_FIELD(sandboxSnowLine)
        REFLECT_FIELD(startWorldspace)
        REFLECT_FIELD(broadleafTreeType)
        REFLECT_FIELD(coniferTreeType)
        REFLECT_FIELD(bushTreeType)
        REFLECT_FIELD(treeLineFactor)
        REFLECT_FIELD_RANGE(treeScaleMin, 1.0f, 10.0f, 1)
        REFLECT_FIELD_RANGE(treeScaleMax, 1.0f, 10.0f, 1)
        REFLECT_FIELD(outcrops)
        REFLECT_FIELD_RANGE(outcropDensity, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(outcropScaleMin, 0.3f, 4.0f, 2)
        REFLECT_FIELD_RANGE(outcropScaleMax, 0.3f, 4.0f, 2)
        REFLECT_FIELD(cliffMasonry)
        REFLECT_FIELD_RANGE(cliffReach, 100.0f, 1500.0f, 0)
        REFLECT_FIELD_RANGE(cliffBedThickness, 2.0f, 150.0f, 1)
        REFLECT_FIELD_RANGE(cliffBlockLength, 3.0f, 80.0f, 1)
        REFLECT_FIELD_RANGE(cliffLevels, 0, 4, 0)
        REFLECT_FIELD_RANGE(cliffSplitChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffDipDeg, 0.0f, 45.0f, 0)
        REFLECT_FIELD_RANGE(cliffReliefMin, 0.05f, 8.0f, 2)
        REFLECT_FIELD_RANGE(cliffReliefMax, 0.1f, 15.0f, 2)
        REFLECT_FIELD_RANGE(cliffUpright, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffBedSplitChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffEdgeCutChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffTopDrop, 0.0f, 20.0f, 1)
        REFLECT_FIELD_RANGE(cliffFrontFacets, 0.0f, 3.0f)
        REFLECT_FIELD_RANGE(cliffFacetBendDeg, 0.0f, 30.0f, 0)
        REFLECT_FIELD_RANGE(cliffBevel, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffCrownBevel, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(cliffWallSlope, 0.36f, 0.9f, 2)
        REFLECT_FIELD_RANGE(cliffWallUpright, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffBedStep, 0.0f, 0.9f, 2)
        REFLECT_FIELD_RANGE(cliffLedgePeriod, 4.0f, 40.0f, 1)
        REFLECT_FIELD_RANGE(cliffLedgeShare, 0.1f, 1.0f, 2)
        REFLECT_FIELD_RANGE(steepSideStrength, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(steepSideStart, 0.05f, 0.9f, 2)
        REFLECT_FIELD_RANGE(steepSideFull, 0.05f, 0.95f, 2)
        REFLECT_FIELD_RANGE(seasonAutumn, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(seasonLeafFall, 0.0f, 1.0f, 2)
        REFLECT_FIELD(terrainRecurveLow)
        REFLECT_FIELD(terrainRecurveMid)
        REFLECT_FIELD(terrainRecurveHigh)
        REFLECT_FIELD(waterSimEnabled)
        REFLECT_FIELD_RANGE(waterSimSpan, 256.0f, 1024.0f, 0)
        REFLECT_FIELD_RANGE(waterSimTexel, 1.0f, 4.0f, 1)
        REFLECT_FIELD_RANGE(waterSimMaxSubsteps, 1.0f, 8.0f)
        REFLECT_FIELD_RANGE(waterSimTimeScale, 0.25f, 8.0f, 2, true)
        REFLECT_FIELD_RANGE(waterSimRainRate, 0.0f, 60.0f / 3.6e6f)
        REFLECT_FIELD_RANGE(waterSimFadeBand, 8.0f, 64.0f, 0)
        REFLECT_FIELD(waterSimSettleGated)
        REFLECT_FIELD_RANGE(waterSimPinRiverHalfWidth, 0.0f, 40.0f, 0)
        REFLECT_FIELD_RANGE(waterSimReservoirOutflow, 0.2f, 20.0f, 1)
        REFLECT_FIELD_RANGE(waterSimBakedDischargeBoost, 1.0f, 16.0f, 1)
        REFLECT_FIELD(waterSimRainPuddles)
    REFLECT_END()
};

// Tree builder: the generation knobs of each procedural tree
// type, as ordinary records (§5 — a mod retunes a species in pure TOML).
// Mirrors render::LobeTreeParams field-for-field; the scene maps Form ->
// flat engine params (engine/* never includes data/*, §4).
// TerrainGenTuningForm — the generation PUPITRE (docs/PAYSAGE.md §7.7):
// every generation knob the dev turns without recompiling, one record,
// canonical guid, resolved by resolveTerrainGenTuning(). game::
// applyTerrainGenTuning maps it onto TileBakeParams (one function, used
// by the scene, the cooker and the tests) and the map cache key hashes
// it, so an edit = a different map, re-baked on demand. The record may
// be absent: the defaults below MUST equal the C++ defaults of the
// mapped structs (TerrainGenTuningTest checks them field by field).
// Reflection is scalar: arrays are flattened (…Etage0..3).
struct TerrainGenTuningForm : Form {
    // --- World layer (engine/terrain/generation/WorldLayer.hpp)
    f32 worldContinentWavelength { 45000.0f };
    u32 worldContinentCellSupers { 1 }; // 0 = legacy infinite carrier
    f32 worldContinentRadius { 19000.0f };
    f32 worldContinentJitter { 2200.0f };
    f32 worldContinentShapeWavelength { 15000.0f };
    f32 worldContinentShapeAmp { 0.45f };
    f32 worldContinentChance { 0.8f };
    bool worldBorderFromWorld { true }; // false = hashed legacy styles
    f32 worldBorderMassifMin { 0.45f };
    f32 worldSeaThreshold { 0.47f };
    f32 worldEtageWavelength { 28000.0f };
    f32 worldMassifWavelength { 26000.0f };
    f32 worldMassifLift { 350.0f };
    f32 worldBenchWavelength { 7000.0f };
    f32 worldBenchAmp { 0.2f };
    f32 worldClimateWavelength { 9000.0f };
    // The defaults mirror the engine's (the tests' contract); the game's
    // climate over its bounded maps is the base record in landscape.toml.
    f32 worldLapsePerKm { 0.25f };
    f32 worldSubalpineBase { 650.0f };
    f32 worldAlpineBase { 950.0f };
    f32 worldCoverWavelength { 600.0f };
    f32 worldCoverAmp { 0.16f };
    // --- Rhythm (TerrainGen.hpp RhythmParams)
    bool rhythmPlan { true };
    f32 rhythmCrestWavelength { 1800.0f };
    f32 rhythmCrestScaleEtage0 { 0.8f };
    f32 rhythmCrestScaleEtage1 { 1.0f };
    f32 rhythmCrestScaleEtage2 { 1.25f };
    f32 rhythmCrestScaleEtage3 { 1.6f };
    f32 rhythmBedWavelength { 3000.0f };
    f32 rhythmBedDepthEtage0 { 14.0f };
    f32 rhythmBedDepthEtage1 { 22.0f };
    f32 rhythmBedDepthEtage2 { 20.0f };
    f32 rhythmBedDepthEtage3 { 35.0f };
    f32 rhythmColSpacing { 2500.0f };
    f32 rhythmHardnessWavelength { 4000.0f };
    // --- POI plan (PoiPlan.hpp PoiPlanParams)
    f32 poiMoyenCell { 2048.0f };
    f32 poiPetitCell { 350.0f };
    f32 poiPetitChance { 0.6f };
    f32 poiGrandHeightMin { 500.0f };
    f32 poiGrandHeightMax { 700.0f };
    f32 poiMoyenHeightMin { 220.0f };
    f32 poiMoyenHeightMax { 340.0f };
    f32 poiPetitHeightMin { 10.0f };
    f32 poiPetitHeightMax { 40.0f };
    f32 poiEdgeReach { 2200.0f };
    u32 poiEdgeMax { 6 };
    f32 poiWaterReach { 450.0f };
    f32 poiGrandStartClearance { 1500.0f };
    f32 poiConeSlopeMinDeg { 18.0f };
    f32 poiConeSlopeMaxDeg { 28.0f };
    f32 poiVerticality { 1.0f };
    f32 poiConeSlopeSteepMinDeg { 30.0f };
    f32 poiConeSlopeSteepMaxDeg { 42.0f };
    f32 poiCorridorHalfWidthMin { 60.0f };
    f32 poiCorridorHalfWidthMax { 120.0f };
    f32 poiScreenHeightMin { 40.0f };
    f32 poiScreenHeightMax { 90.0f };
    f32 poiScreenNotch { 0.75f };
    // --- Macro synthesis (TerrainGen.hpp MacroParams)
    i32 macroReliefOctaves { 5 };
    f32 macroReliefAmplitudeEtage0 { 75.0f };
    f32 macroReliefAmplitudeEtage1 { 90.0f };
    f32 macroReliefAmplitudeEtage2 { 60.0f };
    f32 macroReliefAmplitudeEtage3 { 150.0f };
    f32 macroReliefWavelengthEtage0 { 500.0f };
    f32 macroReliefWavelengthEtage1 { 500.0f };
    f32 macroReliefWavelengthEtage2 { 500.0f };
    f32 macroReliefWavelengthEtage3 { 700.0f };
    f32 macroPlateauTerrace { 0.3f };
    f32 macroTerraceStep { 40.0f };
    f32 macroTerraceEdge { 0.16f };
    f32 macroCliffStep { 30.0f };
    f32 macroCliffEdge { 0.05f };
    f32 macroWarpWavelength { 3500.0f };
    f32 macroWarpStrength { 700.0f };
    // --- Zones (ZonePlan.hpp ZoneParams; the archetype table is ZoneArchetypeForm)
    f32 zoneCellSize { 512.0f };
    f32 zoneJitter { 0.6f };
    f32 zoneBorderWarp { 150.0f };
    f32 zoneBorderWarpWavelength { 600.0f };
    f32 zoneStepHeight { 60.0f };
    u32 zoneStoreys { 4 };
    f32 zoneTrendWavelength { 4000.0f };
    f32 zoneTrendContrast { 1.6f };
    f32 zoneWallWidthOne { 90.0f };
    f32 zoneWallWidthHigh { 60.0f };
    f32 zoneRampWidth { 400.0f };
    f32 zoneStartGap { 0.0f };
    u32 zoneRampartSteps { 0 }; // storeys ADDED to the map-line rampart row
    f32 zoneGateHalfWidth { 40.0f };
    f32 zoneGateExtra { 0.35f };
    f32 zoneRidgeHeight { 30.0f };
    // --- Bake (TileBake.hpp, FluvialErosion.hpp, ThermalErosion.hpp)
    f32 bakeMacroTexel { 16.0f };
    f32 bakeCalmCut { 0.5f };
    f32 bakeRoughCut { 250.0f };
    f32 bakeDimpleFillMax { 20.0f };
    f32 bakeKeepCrestFade { 0.35f };
    // Stage 0 bis (ContinentGround.hpp): one erosion per continent,
    // the maps cut from it. Off = every map erodes alone (A/B).
    bool bakeContinentGround { true };
    i32 bakeFluvialIterations { 48 };
    f32 bakeFluvialK { 0.08f };
    f32 bakeUpliftRate { 1.5f };
    i32 bakeThermalIterations { 60 };
    f32 bakeTalusTan { 0.65f };
    f32 bakeRoundingStrength { 0.6f };
    // --- Water (MasterNetwork.hpp, Hydrology.hpp, WaterSolve.hpp).
    // waterRainRate's reference default is TileBakeParams::waterSolve
    // (4e-6), not the WaterSolveParams struct default.
    f32 networkFleuveArea { 6.0e6f };
    f32 networkRiverExtractArea { 1.5e6f };
    f32 networkTexel { 128.0f };
    bool networkRouteOnShaped { true }; // route on the bordered ground
    f32 hydroFleuveRampLow { 4.0e6f };
    f32 hydroFleuveRampHigh { 1.0e7f };
    f32 hydroTier2MinHalfWidth { 12.0f };
    bool hydroRunoffWeights { true };   // qArea = climate-weighted area
    f32 hydroRunoffDryMin { 0.4f };
    f32 hydroRunoffWetMax { 1.6f };
    f32 hydroSnowBonus { 0.8f };
    f32 hydroSnowlineTemp { 0.25f };
    f32 hydroRiverArea { 150000.0f };
    f32 hydroRiviereArea { 2.0e6f };
    f32 hydroWidthCoef { 0.008f };
    f32 hydroWidthExponent { 0.5f };
    f32 hydroFleuveWidthScale { 1.6f };
    f32 hydroMinLakeDepth { 0.6f };
    f32 hydroMinLakeArea { 12.0f * 16.0f * 16.0f }; // m², texel-free
    bool hydroLakePiercing { true }; // drain the undeserving basins
    f32 hydroMouthFlare { 1.8f };
    f32 hydroMouthFlareLength { 300.0f };
    f32 hydroLakeKeepDepth { 12.0f };
    f32 hydroLakeDeepPierce { 60.0f };
    f32 hydroLakeKeepArea { 400.0f * 16.0f * 16.0f }; // m², ~10 ha
    f32 networkLakeDepth { 2.0f };
    f32 networkRouteDither { 1.2f }; // slopes meander, no D8 grid
    f32 hydroGlacierTemp { 0.12f };
    f32 hydroNeveTemp { 0.22f };
    f32 imprintBedDepth { 5.0f };
    f32 imprintPlainFactor { 3.0f };
    f32 imprintMinGradient { 0.0015f };
    f32 waterRainRate { 4.0e-6f };

    REFLECT_BEGIN(TerrainGenTuningForm, Form)
        REFLECT_FIELD(worldContinentWavelength)
        REFLECT_FIELD(worldContinentCellSupers)
        REFLECT_FIELD(worldContinentRadius)
        REFLECT_FIELD(worldContinentJitter)
        REFLECT_FIELD(worldContinentShapeWavelength)
        REFLECT_FIELD(worldContinentShapeAmp)
        REFLECT_FIELD(worldContinentChance)
        REFLECT_FIELD(worldBorderFromWorld)
        REFLECT_FIELD(worldBorderMassifMin)
        REFLECT_FIELD(worldSeaThreshold)
        REFLECT_FIELD(worldEtageWavelength)
        REFLECT_FIELD(worldMassifWavelength)
        REFLECT_FIELD(worldMassifLift)
        REFLECT_FIELD(worldBenchWavelength)
        REFLECT_FIELD(worldBenchAmp)
        REFLECT_FIELD(worldClimateWavelength)
        REFLECT_FIELD(worldLapsePerKm)
        REFLECT_FIELD(worldSubalpineBase)
        REFLECT_FIELD(worldAlpineBase)
        REFLECT_FIELD(worldCoverWavelength)
        REFLECT_FIELD(worldCoverAmp)
        REFLECT_FIELD(rhythmPlan)
        REFLECT_FIELD(rhythmCrestWavelength)
        REFLECT_FIELD(rhythmCrestScaleEtage0)
        REFLECT_FIELD(rhythmCrestScaleEtage1)
        REFLECT_FIELD(rhythmCrestScaleEtage2)
        REFLECT_FIELD(rhythmCrestScaleEtage3)
        REFLECT_FIELD(rhythmBedWavelength)
        REFLECT_FIELD(rhythmBedDepthEtage0)
        REFLECT_FIELD(rhythmBedDepthEtage1)
        REFLECT_FIELD(rhythmBedDepthEtage2)
        REFLECT_FIELD(rhythmBedDepthEtage3)
        REFLECT_FIELD(rhythmColSpacing)
        REFLECT_FIELD(rhythmHardnessWavelength)
        REFLECT_FIELD(poiMoyenCell)
        REFLECT_FIELD(poiPetitCell)
        REFLECT_FIELD(poiPetitChance)
        REFLECT_FIELD(poiGrandHeightMin)
        REFLECT_FIELD(poiGrandHeightMax)
        REFLECT_FIELD(poiMoyenHeightMin)
        REFLECT_FIELD(poiMoyenHeightMax)
        REFLECT_FIELD(poiPetitHeightMin)
        REFLECT_FIELD(poiPetitHeightMax)
        REFLECT_FIELD(poiEdgeReach)
        REFLECT_FIELD(poiEdgeMax)
        REFLECT_FIELD(poiWaterReach)
        REFLECT_FIELD(poiGrandStartClearance)
        REFLECT_FIELD(poiConeSlopeMinDeg)
        REFLECT_FIELD(poiConeSlopeMaxDeg)
        REFLECT_FIELD(poiVerticality)
        REFLECT_FIELD(poiConeSlopeSteepMinDeg)
        REFLECT_FIELD(poiConeSlopeSteepMaxDeg)
        REFLECT_FIELD(poiCorridorHalfWidthMin)
        REFLECT_FIELD(poiCorridorHalfWidthMax)
        REFLECT_FIELD(poiScreenHeightMin)
        REFLECT_FIELD(poiScreenHeightMax)
        REFLECT_FIELD(poiScreenNotch)
        REFLECT_FIELD(macroReliefOctaves)
        REFLECT_FIELD(macroReliefAmplitudeEtage0)
        REFLECT_FIELD(macroReliefAmplitudeEtage1)
        REFLECT_FIELD(macroReliefAmplitudeEtage2)
        REFLECT_FIELD(macroReliefAmplitudeEtage3)
        REFLECT_FIELD(macroReliefWavelengthEtage0)
        REFLECT_FIELD(macroReliefWavelengthEtage1)
        REFLECT_FIELD(macroReliefWavelengthEtage2)
        REFLECT_FIELD(macroReliefWavelengthEtage3)
        REFLECT_FIELD(macroPlateauTerrace)
        REFLECT_FIELD(macroTerraceStep)
        REFLECT_FIELD(macroTerraceEdge)
        REFLECT_FIELD(macroCliffStep)
        REFLECT_FIELD(macroCliffEdge)
        REFLECT_FIELD(macroWarpWavelength)
        REFLECT_FIELD(macroWarpStrength)
        REFLECT_FIELD(zoneCellSize)
        REFLECT_FIELD(zoneJitter)
        REFLECT_FIELD(zoneBorderWarp)
        REFLECT_FIELD(zoneBorderWarpWavelength)
        REFLECT_FIELD(zoneStepHeight)
        REFLECT_FIELD(zoneStoreys)
        REFLECT_FIELD(zoneTrendWavelength)
        REFLECT_FIELD(zoneTrendContrast)
        REFLECT_FIELD(zoneWallWidthOne)
        REFLECT_FIELD(zoneWallWidthHigh)
        REFLECT_FIELD(zoneRampWidth)
        REFLECT_FIELD(zoneStartGap)
        REFLECT_FIELD(zoneRampartSteps)
        REFLECT_FIELD(zoneGateHalfWidth)
        REFLECT_FIELD(zoneGateExtra)
        REFLECT_FIELD(zoneRidgeHeight)
        REFLECT_FIELD(bakeMacroTexel)
        REFLECT_FIELD(bakeCalmCut)
        REFLECT_FIELD(bakeRoughCut)
        REFLECT_FIELD(bakeDimpleFillMax)
        REFLECT_FIELD(bakeKeepCrestFade)
        REFLECT_FIELD(bakeContinentGround)
        REFLECT_FIELD(bakeFluvialIterations)
        REFLECT_FIELD(bakeFluvialK)
        REFLECT_FIELD(bakeUpliftRate)
        REFLECT_FIELD(bakeThermalIterations)
        REFLECT_FIELD(bakeTalusTan)
        REFLECT_FIELD(bakeRoundingStrength)
        REFLECT_FIELD(networkFleuveArea)
        REFLECT_FIELD(networkRiverExtractArea)
        REFLECT_FIELD(networkTexel)
        REFLECT_FIELD(networkRouteOnShaped)
        REFLECT_FIELD(hydroFleuveRampLow)
        REFLECT_FIELD(hydroFleuveRampHigh)
        REFLECT_FIELD(hydroTier2MinHalfWidth)
        REFLECT_FIELD(hydroRunoffWeights)
        REFLECT_FIELD(hydroRunoffDryMin)
        REFLECT_FIELD(hydroRunoffWetMax)
        REFLECT_FIELD(hydroSnowBonus)
        REFLECT_FIELD(hydroSnowlineTemp)
        REFLECT_FIELD(hydroRiverArea)
        REFLECT_FIELD(hydroRiviereArea)
        REFLECT_FIELD(hydroWidthCoef)
        REFLECT_FIELD(hydroWidthExponent)
        REFLECT_FIELD(hydroFleuveWidthScale)
        REFLECT_FIELD(hydroMinLakeDepth)
        REFLECT_FIELD(hydroMinLakeArea)
        REFLECT_FIELD(hydroLakePiercing)
        REFLECT_FIELD(hydroMouthFlare)
        REFLECT_FIELD(hydroMouthFlareLength)
        REFLECT_FIELD(hydroLakeKeepDepth)
        REFLECT_FIELD(hydroLakeDeepPierce)
        REFLECT_FIELD(hydroLakeKeepArea)
        REFLECT_FIELD(networkLakeDepth)
        REFLECT_FIELD(networkRouteDither)
        REFLECT_FIELD(hydroGlacierTemp)
        REFLECT_FIELD(hydroNeveTemp)
        REFLECT_FIELD(imprintBedDepth)
        REFLECT_FIELD(imprintPlainFactor)
        REFLECT_FIELD(imprintMinGradient)
        REFLECT_FIELD(waterRainRate)
    REFLECT_END()
};

// ZoneArchetypeForm — one row of the zones' archetype table (docs/
// POI-CATALOGUE.md §E, PAYSAGE.md §4 bis): where a 1 km zone may take
// this nature, and the grammar it draws with. Records are ordered by
// `rank`; absent records = the C++ default table (ZonePlan.cpp). The
// fields mirror render::terraingen::ZoneArchetype one to one.
struct ZoneArchetypeForm : Form {
    str name;
    u32 rank { 0 };
    f32 weight { 1.0f };
    f32 minEtage { 0.0f };
    f32 maxEtage { 1.0f };
    f32 minMassif { 0.0f };
    f32 maxMassif { 1.0f };
    f32 minCoast { 0.0f };
    f32 maxCoast { 1.0f };
    f32 minMoisture { 0.0f };
    f32 maxMoisture { 1.0f };
    i32 storeyBias { 0 };
    f32 reliefMul { 1.0f };
    f32 wavelengthMul { 1.0f };
    f32 terrace { 0.0f };
    f32 cliffStep { 30.0f };
    f32 hillCrests { 0.0f };
    f32 hardBias { 0.0f };
    f32 wetBias { 0.0f };
    f32 coverBias { 0.0f };
    u32 palette { 0 };
    u32 piece { 0 };
    f32 pieceHeight { 40.0f };
    f32 pieceRadius { 120.0f };
    f32 erosionCut { 0.0f };
    str poi; // the zone's moyen types, "type:weight" pairs (ZonePlan.hpp)

    REFLECT_BEGIN(ZoneArchetypeForm, Form)
        REFLECT_FIELD(name)
        REFLECT_FIELD(rank)
        REFLECT_FIELD(weight)
        REFLECT_FIELD(minEtage)
        REFLECT_FIELD(maxEtage)
        REFLECT_FIELD(minMassif)
        REFLECT_FIELD(maxMassif)
        REFLECT_FIELD(minCoast)
        REFLECT_FIELD(maxCoast)
        REFLECT_FIELD(minMoisture)
        REFLECT_FIELD(maxMoisture)
        REFLECT_FIELD(storeyBias)
        REFLECT_FIELD(reliefMul)
        REFLECT_FIELD(wavelengthMul)
        REFLECT_FIELD(terrace)
        REFLECT_FIELD(cliffStep)
        REFLECT_FIELD(hillCrests)
        REFLECT_FIELD(hardBias)
        REFLECT_FIELD(wetBias)
        REFLECT_FIELD(coverBias)
        REFLECT_FIELD(palette)
        REFLECT_FIELD(piece)
        REFLECT_FIELD(pieceHeight)
        REFLECT_FIELD(pieceRadius)
        REFLECT_FIELD(erosionCut)
        REFLECT_FIELD(poi)
    REFLECT_END()
};

struct LobeTreeTuningForm : Form {
    f32 trunkHeightMin { 4.2f };
    f32 trunkHeightMax { 6.1f };
    f32 trunkRadiusMin { 0.17f };
    f32 trunkRadiusMax { 0.24f };
    f32 trunkTaper { 0.42f };
    f32 lean { 0.16f };
    i32 branchCountMin { 3 };
    i32 branchCountMax { 5 };
    f32 branchLengthMin { 0.9f };
    f32 branchLengthMax { 1.7f };
    f32 crownLobeRadiusMin { 0.85f };
    f32 crownLobeRadiusMax { 1.25f };
    f32 branchLobeRadiusMin { 0.60f };
    f32 branchLobeRadiusMax { 0.98f };
    f32 lobeFlatten { 0.85f };
    f32 normalSpherize { 0.4f };

    REFLECT_BEGIN(LobeTreeTuningForm, Form)
        REFLECT_FIELD_RANGE(trunkHeightMin, 1.0f, 12.0f, 3)
        REFLECT_FIELD_RANGE(trunkHeightMax, 1.0f, 14.0f, 3)
        REFLECT_FIELD_RANGE(trunkRadiusMin, 0.05f, 0.6f, 3)
        REFLECT_FIELD_RANGE(trunkRadiusMax, 0.05f, 0.8f, 3)
        REFLECT_FIELD_RANGE(trunkTaper, 0.1f, 1.0f, 3)
        REFLECT_FIELD_RANGE(lean, 0.0f, 0.5f, 3)
        REFLECT_FIELD_RANGE(branchCountMin, 1.0f, 6.0f)
        REFLECT_FIELD_RANGE(branchCountMax, 1.0f, 6.0f)
        REFLECT_FIELD_RANGE(branchLengthMin, 0.3f, 3.0f, 3)
        REFLECT_FIELD_RANGE(branchLengthMax, 0.3f, 4.0f, 3)
        REFLECT_FIELD_RANGE(crownLobeRadiusMin, 0.3f, 2.5f, 3)
        REFLECT_FIELD_RANGE(crownLobeRadiusMax, 0.3f, 3.0f, 3)
        REFLECT_FIELD_RANGE(branchLobeRadiusMin, 0.2f, 2.0f, 3)
        REFLECT_FIELD_RANGE(branchLobeRadiusMax, 0.2f, 2.5f, 3)
        REFLECT_FIELD_RANGE(lobeFlatten, 0.5f, 1.0f, 3)
        REFLECT_FIELD_RANGE(normalSpherize, 0.0f, 1.0f, 3)
    REFLECT_END()
};

// Mirrors render::ColonizedTreeParams (the Runions/SDF-card tree).
struct ColonizedTreeTuningForm : Form {
    // Wood look: MAX ring vertices (trunk; LODs derive), how much of
    // the growth trajectory's bends survive decimation (0 = straight
    // runs), Catmull-Rom points per segment rounding the elbows, kink
    // noise on the kept trajectory points, angular irregularity of the
    // tube faces, and the ring-count HALVING floor for thin branches
    // (fraction of tubeSides; 1 = constant count; pick an even
    // tubeSides for clean halvings).
    i32 tubeSides { 12 };
    f32 curvePreserve { 0.0f };
    // Root flare (buttress base): ground widening amount (x trunk
    // radius), decay height (m), angular lobe count.
    f32 flareAmount { 0.6f };
    f32 flareHeight { 1.2f };
    i32 flareLobes { 4 };
    i32 curveSubdiv { 0 };
    f32 pathJitter { 0.0f };
    f32 ringIrregularity { 0.0f };
    f32 sideMinFraction { 0.5f };
    f32 segment { 0.28f };
    f32 killDistance { 0.70f };
    i32 attractorCount { 350 };
    f32 pipeExponent { 2.6f };
    f32 tropism { 0.14f };
    f32 trunkBaseMin { 1.6f };
    f32 trunkBaseMax { 2.5f };
    f32 crownHeightMin { 2.6f };
    f32 crownHeightMax { 3.8f };
    f32 crownRadiusMin { 1.9f };
    f32 crownRadiusMax { 3.0f };
    // Conifer habit (0 = broadleaf): cone profile, apical leader,
    // whorled shelves, branch-riding foliage sprays.
    f32 crownTaper { 0.0f };
    f32 leaderBias { 0.0f };
    f32 lateralFlatten { 0.0f };
    f32 sprayFoliage { 0.0f };
    f32 tipBallRadius { 0.95f };
    f32 tipOrderFalloff { 0.78f };
    f32 tipBallMin { 0.30f };
    i32 leafStyle { 0 };   // leaf-mask atlas slot (0..7)
    i32 leafShape { 0 };   // 0 ellipse, 1 needles, 2 rounded, 3 lobed,
                           // 4 serrated
    Vec3 autumnTint { 0.62f, 0.30f, 0.08f };
    f32 seasonality { 1.0f }; // 0 = evergreen (no autumn, no leaf fall)
    f32 smoothK { 0.7f };
    f32 cardHalfSizeMin { 0.084f };
    f32 cardHalfSizeMax { 0.144f };
    f32 densityGradient { 3.0f };
    f32 foliageDensity { 2.5f };
    i32 leafCount { 60 };
    f32 leafSizeMin { 0.10f };
    f32 leafSizeMax { 0.25f };
    f32 leafSolidStart { 4.0f };
    f32 leafSolidEnd { 7.0f };
    // Bark material (draw-time — no mesh rebuild): triplanar tile
    // density, hex-tiling lattice cell + seam sharpness, and a tint
    // multiplier over the bark texture (1,1,1 = the texture's own hue).
    f32 barkTileScale { 0.3f };
    f32 barkHexCell { 0.85f };
    f32 barkHexSharpness { 6.0f };
    Vec3 barkTint { 1.0f, 1.0f, 1.0f };

    REFLECT_BEGIN(ColonizedTreeTuningForm, Form)
        REFLECT_FIELD_RANGE(tubeSides, 3.0f, 12.0f)
        REFLECT_FIELD_RANGE(curvePreserve, 0.0f, 1.0f, 3)
        REFLECT_FIELD_RANGE(flareAmount, 0.0f, 2.0f, 3)
        REFLECT_FIELD_RANGE(flareHeight, 0.2f, 4.0f, 3)
        REFLECT_FIELD_RANGE(flareLobes, 1.0f, 8.0f)
        REFLECT_FIELD_RANGE(curveSubdiv, 0.0f, 3.0f)
        REFLECT_FIELD_RANGE(pathJitter, 0.0f, 1.0f, 3)
        REFLECT_FIELD_RANGE(ringIrregularity, 0.0f, 1.0f, 3)
        REFLECT_FIELD_RANGE(sideMinFraction, 0.25f, 1.0f, 3)
        REFLECT_FIELD_RANGE(segment, 0.04f, 0.8f, 3)
        REFLECT_FIELD_RANGE(killDistance, 0.08f, 2.0f, 3)
        REFLECT_FIELD_RANGE(attractorCount, 50.0f, 2000.0f)
        REFLECT_FIELD_RANGE(pipeExponent, 2.0f, 3.0f, 3)
        REFLECT_FIELD_RANGE(tropism, 0.0f, 0.6f, 3)
        REFLECT_FIELD_RANGE(trunkBaseMin, 0.5f, 5.0f, 3)
        REFLECT_FIELD_RANGE(trunkBaseMax, 0.5f, 6.0f, 3)
        REFLECT_FIELD_RANGE(crownHeightMin, 1.0f, 7.0f, 3)
        REFLECT_FIELD_RANGE(crownHeightMax, 1.0f, 8.0f, 3)
        REFLECT_FIELD_RANGE(crownRadiusMin, 0.8f, 5.0f, 3)
        REFLECT_FIELD_RANGE(crownRadiusMax, 0.8f, 6.0f, 3)
        REFLECT_FIELD_RANGE(crownTaper, 0.0f, 1.0f, 3)
        REFLECT_FIELD_RANGE(leaderBias, 0.0f, 0.8f, 3)
        REFLECT_FIELD_RANGE(lateralFlatten, 0.0f, 1.0f, 3)
        REFLECT_FIELD_RANGE(sprayFoliage, 0.0f, 1.0f, 3)
        REFLECT_FIELD_RANGE(tipBallRadius, 0.05f, 2.0f, 3)
        REFLECT_FIELD_RANGE(tipOrderFalloff, 0.5f, 1.0f, 3)
        REFLECT_FIELD_RANGE(tipBallMin, 0.03f, 0.5f, 3)
        REFLECT_FIELD_RANGE(leafStyle, 0.0f, 7.0f)
        REFLECT_FIELD_RANGE(leafShape, 0.0f, 4.0f)
        REFLECT_FIELD(autumnTint)
        REFLECT_FIELD_RANGE(seasonality, 0.0f, 1.0f, 3)
        REFLECT_FIELD_RANGE(smoothK, 0.1f, 2.0f, 3)
        REFLECT_FIELD_RANGE(cardHalfSizeMin, 0.01f, 0.25f, 3)
        REFLECT_FIELD_RANGE(cardHalfSizeMax, 0.01f, 0.35f, 3)
        REFLECT_FIELD_RANGE(densityGradient, 1.0f, 6.0f, 3)
        REFLECT_FIELD_RANGE(foliageDensity, 0.25f, 8.0f, 3)
        REFLECT_FIELD_RANGE(leafCount, 10.0f, 200.0f)
        REFLECT_FIELD_RANGE(leafSizeMin, 0.03f, 0.4f, 3)
        REFLECT_FIELD_RANGE(leafSizeMax, 0.03f, 0.5f, 3)
        REFLECT_FIELD_RANGE(leafSolidStart, 0.0f, 8.0f)
        REFLECT_FIELD_RANGE(leafSolidEnd, 0.0f, 8.0f)
        REFLECT_FIELD_RANGE(barkTileScale, 0.05f, 1.0f)
        REFLECT_FIELD_RANGE(barkHexCell, 0.2f, 3.0f)
        REFLECT_FIELD_RANGE(barkHexSharpness, 1.0f, 12.0f)
        REFLECT_FIELD(barkTint)
    REFLECT_END()
};

// Radiance-cascades GI tuning (mirrors render::RcTuning; §5 precedent:
// StatsTuningForm). One record, canonical guid, resolved by
// resolveRcTuning(); the scene maps it onto the renderer's live struct.
// `technique`: 0 = Classic, 1 = RadianceCascades.
struct RcTuningForm : Form {
    i32 resolution { 64 };
    f32 fineVoxel { 0.5f };
    f32 coarseVoxel { 2.0f };
    i32 cascadeCount { 5 };
    i32 updateInterval { 1 };
    f32 tileRebakeDrift { 0.25f };
    bool gridNormals { true };
    i32 technique { 1 };
    f32 intensity { 0.7f };
    f32 skyFactor { 0.6f };
    f32 emitterBoost { 1.0f };
    f32 lightSplatBounce { 0.35f };
    f32 bounceFeedback { 0.5f };
    bool pipelined { true };
    bool asyncCompute { true };
    bool rcOnlyLights { false };
    f32 interval0 { 1.0f };
    f32 edgeFade { 8.0f };
    f32 bandCount { 0.0f };
    f32 bandAa { 0.3f };
    f32 giFloor { 0.7f };
    bool intervalExtension { false };

    REFLECT_BEGIN(RcTuningForm, Form)
        REFLECT_FIELD_RANGE(resolution, 32.0f, 96.0f)
        REFLECT_FIELD_RANGE(fineVoxel, 0.25f, 1.0f, 2)
        REFLECT_FIELD_RANGE(coarseVoxel, 1.0f, 4.0f, 1)
        REFLECT_FIELD_RANGE(cascadeCount, 2.0f, 6.0f)
        REFLECT_FIELD_RANGE(updateInterval, 1.0f, 4.0f)
        REFLECT_FIELD_RANGE(tileRebakeDrift, 0.05f, 0.5f, 2)
        REFLECT_FIELD(gridNormals)
        REFLECT_FIELD(technique)
        REFLECT_FIELD_RANGE(intensity, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(skyFactor, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(emitterBoost, 0.0f, 4.0f, 2)
        REFLECT_FIELD_RANGE(lightSplatBounce, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(bounceFeedback, 0.0f, 0.9f, 2)
        REFLECT_FIELD(pipelined)
        REFLECT_FIELD(asyncCompute)
        REFLECT_FIELD(rcOnlyLights)
        REFLECT_FIELD_RANGE(interval0, 0.25f, 4.0f, 2)
        REFLECT_FIELD_RANGE(edgeFade, 1.0f, 16.0f, 0)
        REFLECT_FIELD_RANGE(bandCount, 0.0f, 8.0f, 0)
        REFLECT_FIELD_RANGE(bandAa, 0.02f, 0.45f, 2)
        REFLECT_FIELD_RANGE(giFloor, 0.0f, 1.0f, 2)
        REFLECT_FIELD(intervalExtension)
    REFLECT_END()
};

// One weather state: a full parameter set the scene
// crossfades to. Ordinary records — a mod adds a weather type or retunes
// one in pure TOML (§5).
// River-source dressing (F4): which ParticleForm/SoundForm dress each
// head typology at runtime (updateRiverSourceFx). Pure data — a mod
// swaps the mist or wires a sound per type; a null guid means none.
struct RiverSourceFxForm : Form {
    core::Guid mistSpring;
    core::Guid mistNeve;
    core::Guid mistGlacier;
    core::Guid soundSpring;
    core::Guid soundNeve;
    core::Guid soundGlacier;
    // Cascade dressing (impact spray at a fall's foot). Empty = the
    // runtime falls back to the spring mist/sound.
    core::Guid mistCascade;
    core::Guid soundCascade;

    REFLECT_BEGIN(RiverSourceFxForm, Form)
        REFLECT_FIELD(mistSpring)
        REFLECT_FIELD(mistNeve)
        REFLECT_FIELD(mistGlacier)
        REFLECT_FIELD(soundSpring)
        REFLECT_FIELD(soundNeve)
        REFLECT_FIELD(soundGlacier)
        REFLECT_FIELD(mistCascade)
        REFLECT_FIELD(soundCascade)
    REFLECT_END()
};

struct WeatherForm : Form {
    i32 sortOrder { 0 };  // dropdown position
    // Clouds.
    f32 cloudCoverage { 0.3f };
    f32 cloudScale { 0.0011f };   // pattern frequency (1/m)
    f32 cloudHeight { 950.0f };   // meters
    f32 cloudShadowStrength { 0.95f };
    f32 highCloudCover { 0.0f };  // thin high layer (cirrus), 0 = none
    f32 cloudStratus { 0.0f };    // 0 = cumulus, 1 = one flat sheet
    // Fog / atmosphere.
    f32 fogDensity { 0.0014f };
    f32 fogHeightFalloff { 0.02f };
    f32 fogLowBoost { 1.6f };
    f32 fogStart { 300.0f };
    // Sun single-scatter strength in the fog (docs/RENDERING.md V1):
    // morning mist pushes it, overcast kills it.
    f32 fogSunScatter { 0.5f };
    // Fog ceiling falloff (1/m): how fast the fog layer thins with
    // altitude — clear weathers free the sky, overcast keeps a dome.
    f32 fogCeiling { 0.0035f };
    // Light grading (SkySystem::Weather).
    f32 sunIntensity { 1.0f };
    f32 ambientIntensity { 1.0f };
    f32 saturation { 1.0f };
    f32 warmth { 0.0f };  // reddens dawn/dusk (haze)
    // Post.
    f32 volumetricIntensity { 1.0f };
    f32 godRayIntensity { 0.6f };
    f32 bloomIntensity { 0.35f };
    // Wind / water.
    f32 windStrength { 1.0f };  // sway amplitude + drift/wave speed
    // Compass degrees the wind blows TOWARD (0 = east, 90 = north,
    // counter-clockwise from above); the crossfade takes the short arc.
    f32 windDirectionDeg { 20.0f };
    f32 waveChop { 1.0f };      // water surface roughness
    // Horizon cumulonimbus towers, 0-1. No shader reads it.
    f32 stormFront { 0.0f };
    // Rain streaks + wetness, 0-1.
    f32 rainIntensity { 0.0f };
    // Ground mist (mist.frag): extinction (1/m, 0 = none) and how much
    // of the valley network holds mist (0-1). Non-zero defaults: the
    // erasing mist is the world's baseline — a record only sets these
    // to DEVIATE from it.
    f32 mistDensity { 0.6f };
    f32 mistCoverage { 0.4f };

    REFLECT_BEGIN(WeatherForm, Form)
        REFLECT_FIELD(sortOrder)
        REFLECT_FIELD(cloudCoverage)
        REFLECT_FIELD(cloudScale)
        REFLECT_FIELD(cloudHeight)
        REFLECT_FIELD(cloudShadowStrength)
        REFLECT_FIELD(highCloudCover)
        REFLECT_FIELD(cloudStratus)
        REFLECT_FIELD(fogDensity)
        REFLECT_FIELD(fogHeightFalloff)
        REFLECT_FIELD(fogLowBoost)
        REFLECT_FIELD(fogStart)
        REFLECT_FIELD(fogSunScatter)
        REFLECT_FIELD(fogCeiling)
        REFLECT_FIELD(sunIntensity)
        REFLECT_FIELD(ambientIntensity)
        REFLECT_FIELD(saturation)
        REFLECT_FIELD(warmth)
        REFLECT_FIELD(volumetricIntensity)
        REFLECT_FIELD(godRayIntensity)
        REFLECT_FIELD(bloomIntensity)
        REFLECT_FIELD(windStrength)
        REFLECT_FIELD(windDirectionDeg)
        REFLECT_FIELD(waveChop)
        REFLECT_FIELD(stormFront)
        REFLECT_FIELD(rainIntensity)
        REFLECT_FIELD(mistDensity)
        REFLECT_FIELD(mistCoverage)
    REFLECT_END()
};

// Registers the landscape Form types. Call before loading landscape.toml.
void registerLandscapeFormTypes(FormTypeRegistry& registry);

// Resolves the tuning from the database (canonical guid), or defaults.
LandscapeTuningForm resolveLandscapeTuning(const FormDatabase& forms);

// Tree builder: fixed-GUID singletons like the landscape tuning —
// defaults when the record is absent (older plugin stacks).
LobeTreeTuningForm resolveLobeTreeTuning(const FormDatabase& forms);
ColonizedTreeTuningForm resolveColonizedTreeTuning(const FormDatabase& forms);
RcTuningForm resolveRcTuning(const FormDatabase& forms);
// The generation pupitre: defaults (= the C++ defaults) when absent.
TerrainGenTuningForm resolveTerrainGenTuning(const FormDatabase& forms);

// Canonical guids of the singleton tuning records — the render panels'
// "Save" button patches THESE records (into the render-tuning overlay
// plugin), never a copy.
const core::Guid& landscapeTuningGuid();
const core::Guid& lobeTreeTuningGuid();
const core::Guid& colonizedTreeTuningGuid();
const core::Guid& rcTuningGuid();
const core::Guid& terrainGenTuningGuid();

// Every WeatherForm in the database, sorted by sortOrder — feeds the
// weather dropdown. Empty if the plugin ships none.
vector<WeatherForm> resolveWeatherForms(const FormDatabase& forms);

} // namespace data
