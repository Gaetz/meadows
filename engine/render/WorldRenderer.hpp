#pragma once

#include <functional>
#include <span>
#include <unordered_set>

#include "engine/core/FrameProbe.hpp"
#include "engine/core/SettleTimer.hpp"
#include "engine/render/Camera2D.hpp"
#include "engine/render/Camera3D.hpp"
#include "engine/render/FrameComposer.hpp"
#include "engine/render/Frustum.hpp"
#include "engine/render/GpuProbe.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/SpriteRenderer.hpp"
#include "engine/render/WatchedPipeline.hpp"
#include "engine/render/landscape/ChunkOcclusion.hpp"
#include "engine/render/landscape/GpuOcclusion.hpp"
#include "engine/render/landscape/GrassSystem.hpp"
#include "engine/render/landscape/LightClusters.hpp"
#include "engine/render/landscape/PostFx.hpp"
#include "engine/render/landscape/RadianceCascades.hpp"
#include "engine/render/landscape/ShadowMapper.hpp"
#include "engine/render/landscape/SkySystem.hpp"
#include "engine/render/landscape/FarTerrain.hpp"
#include "engine/render/landscape/TreeImpostorAtlas.hpp"
#include "engine/render/landscape/FrameDecisions.hpp"
#include "engine/render/landscape/HeightField.hpp"
#include "engine/render/landscape/MistMap.hpp"
#include "engine/render/landscape/FrameCapture.hpp"
#include "engine/render/landscape/NoiseVolume.hpp"
#include "engine/render/landscape/LocalExposure.hpp"
#include "engine/render/landscape/TemporalAa.hpp"
#include "engine/render/landscape/TerrainLightMap.hpp"
#include "engine/render/landscape/FireScorchMap.hpp"
#include "engine/render/landscape/BuildingMaterials.hpp"
#include "engine/render/landscape/TerrainPathMap.hpp"
#include "engine/render/landscape/TerrainShadeMap.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "engine/render/landscape/FxRenderer.hpp"
#include "engine/render/landscape/SsdmChain.hpp"
#include "engine/render/landscape/WaterSystem.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"
#include "engine/render/SceneView.hpp" // render::RenderSnapshot
#include "engine/render/AtmosphereParams.hpp"

namespace core {
class JobSystem;
}
namespace engine {
struct FrameContext;
}
namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

class MeshCache;
class TextureCache;

// Per-subsystem opt-in (docs/RENDERING.md §7): a tool scene mounts only
// what it needs — a system left off is never created, allocated or
// ticked (its GPU resources don't exist; render() skips its passes).
// Defaults = the full game renderer, so LandscapeScene passes nothing.
// The always-on core is meshes + skinned NPCs + CSM/key shadows +
// lights + tonemap composite. Terrain includes its ring streaming and
// the terrain light map; sky includes weather (cloud bake, rain/storm).
struct RendererConfig {
    bool terrain { true };
    bool water { true };      // sea plane, planar reflection, volumes
    bool sky { true };        // dome, cloud bake, rain occlusion/streaks
    bool vegetation { true };
    bool grass { true };
    bool gi { true };         // radiance cascades
    bool froxels { true };    // froxel fog (needs postFx)
    bool occlusion { true };  // CPU horizon + GPU Hi-Z
    bool postFx { true };     // bloom/rays/volumetric/contact/auto-expo
    // The instanced 2D sprite path (SpriteRenderer + its Camera2D), off
    // in the game renderer: a 2D scene mounts it alone and records the
    // sprite pass itself through sprites()/camera2D().
    bool sprites { false };
    // Cooked terrain material arrays (.mtex file paths, resolved by the
    // scene from the plugin VFS — the renderer never sees a Form). Empty =
    // procedural splat tiles; ignored without caps.textureCompressionBC.
    str terrainAlbedoPath;
    str terrainNormalPath;
    str terrainOrmPath;
    str terrainHeightPath;
    // Cooked building material arrays (empty = buildings draw plain).
    render::BuildingMaterials::Paths buildingMaterialPaths;
    // Cooked dungeon material arrays (empty = dungeon rock draws plain).
    render::BuildingMaterials::Paths dungeonMaterialPaths;
};

// A draw the scene records INSIDE the renderer's backbuffer pass — the
// game UI composed over the tonemapped scene, under the dev ImGui layer.
// The renderer knows the slot and the command buffer, never the UI
// system behind it (engine/ui stays above engine/render).
using InPassDraw = std::function<void(rhi::CommandBuffer& cmd,
                                      rhi::Device& device, u32 width,
                                      u32 height)>;

// Per-frame view: everything the SIM side decides, passed by value/pointer —
// the renderer never reads the scene (the Phase-5 seam's GPU
// half). Snapshot + view in, frames out. The sim decides, the renderer
// reads: nothing in here is written back.
struct RenderView {
    render::Camera3D camera {};   // the frame's viewpoint (POD copy)
    AtmosphereParams atmos {};    // weather/panel-driven render state
    bool interiorMode { false };
    f32 interiorReach { 0.0f }; // m lights carry indoors, 0 = the default
    f32 timeSeconds { 0.0f };
    f32 windTime { 0.0f };
    Vec2 windDrift { 0.0f }; // accumulated direction x strength (metres at strength 1)
    // Moddable tuning scalars the scene owns (LandscapeTuningForm):
    f32 snowLine { render::kSnowLine };
    f32 splatUvScale { 0.25f };
    f32 splatBlendDepth { 0.15f }; // height-blend band (0 = plain blend)
    f32 terrainTintStrength { 0.3f }; // macro tint (0 = off, <= ~0.4)
    f32 splatDetailFade { 24.0f }; // detail-normal fade end (m, 0 = off)
    f32 pomDistance { 12.0f }; // parallax occlusion reach (m, 0 = off)
    f32 splatVariety { 0.5f }; // anti-repetition second tap (0 = off)
    f32 pomShadowStrength { 0.6f }; // POM self-shadow (0 = off)
    f32 pomDepth { 0.03f }; // parallax relief depth (uv units)
    // Terrain surface response: per-material AO (cooked ORM) and the
    // wet/snow sheen — the stylized terrain's only specular, gated to
    // wet or snowy ground so dry land keeps its pure diffuse.
    f32 surfAoStrength { 0.7f };
    f32 wetDarken { 0.6f };
    f32 wetSheen { 0.5f };
    f32 snowSheen { 0.04f };
    Vec3 interiorAmbient { 0.16f, 0.15f, 0.14f };
    // H3: the active worldspace's buried threshold (-1e9 = rule off).
    f32 buriedBelowY { -1.0e9f };
    // The player's feet part the grass (Play mode only).
    bool grassBend { false };
    Vec3 playerFeet { 0.0f };
    // The world's ground truth (terrain shape, authored layers, content
    // stamps), scene-owned: collision, nav, spawns and the sculpt tool
    // read and write the scene's struct; the renderer copies it at the
    // top of render() and every system — ring streaming, bakes, far
    // rings, GI — reads that copy for the frame. Null = the renderer
    // keeps the params it was created with (a scene without terrain).
    const render::TerrainParams* terrain { nullptr };
    // Residency caches (scene-owned — the editor and streaming share them).
    render::MeshCache* meshCache { nullptr };
    render::TextureCache* materialTextures { nullptr };
    // Game UI, recorded inside the backbuffer pass (empty = no game UI).
    InPassDraw inPassUi;
    // Stutter-hunt probe (scene-owned; render blocks report into it).
    core::FrameProbe* probe { nullptr };
};

// The engine's world renderer (multi-instance, per-subsystem config —
// docs/RENDERING.md §7): owns the shader library, the render::* systems,
// every GPU handle and the frame graph (shadow cascades, reflection, main
// pass, water composite, post FX, tonemap). Consumes ONLY the
// RenderSnapshot (SceneView.hpp) and the RenderView — the world's ground
// truth (TerrainParams) is scene-owned and arrives through the view each
// frame. Every live knob is reachable through the public tuning
// accessors below: the dev tuning/perf panels (game/ui/RenderTuningPanels)
// and the Forms<->flat-params startup seam (game/scenes/RenderTuningIo)
// edit them in place through that API (the engine never sees a Form,
// CLAUDE.md §4).
class WorldRenderer {
public:
    // GPU resources + systems. `worldParams` seeds the renderer's copy of
    // the world params (the vegetation scatter seeds from it) — the same
    // struct the scene then passes by RenderView::terrain every frame.
    // `config` selects the mounted subsystems (default: everything).
    void create(rhi::Device& device, core::JobSystem& jobs,
                const RendererConfig& config = {},
                const render::TerrainParams& worldParams = {});
    void destroy(rhi::Device& device);

    const RendererConfig& config() const { return cfg; }

    // The shared height pyramid's live snapshot — null when the master
    // toggle is off (consumers then run their exact pointwise paths) or
    // before the first level lands.
    sptr<const render::HeightField::Snapshot> heightFieldSnapshot() const {
        return tuning.sharedHeightField ? heightField.snapshot()
                                        : nullptr;
    }

    // True once when a panel's Save button was pressed (the scene owns
    // the plugin stack and performs the write).
    bool consumeSaveTuningRequest() {
        const bool requested = saveTuningRequested;
        saveTuningRequested = false;
        return requested;
    }

    // The whole frame: pipeline refresh, ring streaming, cascades,
    // reflection, opaque+sky+effects, copy/Hi-Z/water, post FX, tonemap
    // composite (game UI included), all from the packet + the view.
    void render(engine::FrameContext& frame,
                const render::RenderSnapshot& snapshot,
                const RenderView& view);

    // --- Sim-side access -------------------------------------------------
    // The renderer's frame copy of the world params (RenderView::terrain)
    // — read-only: the scene owns the truth and writes it there.
    const render::TerrainParams& terrainParams() const {
        return terrain.params;
    }

    // Scanned-prop overrides (scene wiring, docs/PAYSAGE.md §1.7): replaces
    // one vegetation variant's mesh after create() — the scene resolves
    // the glTF through the VFS, decimates and normalizes it first.
    void overrideVegetationMesh(rhi::Device& device, u32 variant,
                                render::MeshData mesh,
                                render::MeshData low = {},
                                render::MeshData ultra = {}) {
        vegetation.overrideVariantMesh(device, variant, std::move(mesh),
                                       std::move(low), std::move(ultra));
    }
    void setVegetationBark(rhi::Device& device,
                           render::VegetationSystem::BarkImage oakAlbedo,
                           render::VegetationSystem::BarkImage oakNrm,
                           render::VegetationSystem::BarkImage pineAlbedo,
                           render::VegetationSystem::BarkImage pineNrm) {
        vegetation.setBarkTextures(device, std::move(oakAlbedo),
                                   std::move(oakNrm),
                                   std::move(pineAlbedo),
                                   std::move(pineNrm));
    }
    void setVegetationStone(
        rhi::Device& device,
        array<render::VegetationSystem::BarkImage,
              render::VegetationSystem::kStoneSets> albedo,
        array<render::VegetationSystem::BarkImage,
              render::VegetationSystem::kStoneSets> nrmHeight) {
        vegetation.setStoneTextures(device, std::move(albedo),
                                    std::move(nrmHeight));
    }
    void overrideVegetationAlbedo(rhi::Device& device, u32 variant,
                                  u32 width, u32 height, vector<u8> rgba,
                                  u32 normalWidth = 0,
                                  u32 normalHeight = 0,
                                  vector<u8> normalRgba = {}) {
        vegetation.setVariantAlbedo(device, variant, width, height,
                                    std::move(rgba), normalWidth,
                                    normalHeight, std::move(normalRgba));
    }
    render::ShaderLibrary& shaderLibrary() { return *shaders; }
    // The 2D sprite path (cfg.sprites only): the scene drives begin/draw/
    // upload/end around its own pass; the camera is the scene's to move.
    render::SpriteRenderer& sprites() { return *spriteRenderer; }
    render::Camera2D& camera2D() { return camera2d; }
    render::SkySystem& skySystem() { return sky; }
    render::TerrainSystem& terrainSystem() { return terrain; }
    const render::TerrainSystem& terrainSystem() const { return terrain; }
    // The active horizon distance: the farthest standing geometry (the
    // farthest enabled far ring that is ready — 24 192 m for the
    // horizon ring — else the streaming ring). The camera's farPlane
    // and the fog's horizon closure both derive from it — one source
    // of truth, so the closure always finishes before the clip.
    f32 horizonReach() const {
        for (u32 ring = kFarRingCount; ring-- > 0;) {
            if (farRingEnabled(ring) && farRings[ring].ready()) {
                return farRings[ring].reach();
            }
        }
        return static_cast<f32>(terrain.viewRadius) *
               render::TerrainSystem::kChunkSize;
    }
    render::VegetationSystem& vegetationSystem() { return vegetation; }
    const render::VegetationSystem& vegetationSystem() const {
        return vegetation;
    }
    render::GrassSystem& grassSystem() { return grass; }
    const render::GrassSystem& grassSystem() const { return grass; }
    render::WaterSystem& waterSystem() { return water; }
    const render::WaterSystem& waterSystem() const { return water; }
    // The fire field's render mask (fed by the scene's fire lane).
    render::FireScorchMap& fireScorchMap() { return fireScorch; }
    render::PathLook& pathLook() { return terrainPathMap.look; }
    render::BuildingLook& buildingLook() { return buildingMaterials.look; }
    render::FxRenderer& fxRenderer() { return fx; }
    // The scattered props near a point (the vegetation's CPU copy).
    void collectProps(const Vec3& center, f32 halfSpan,
                      vector<render::VegetationSystem::GiProp>& out,
                      size_t maxProps) const {
        vegetation.collectGiProps(center, halfSpan, out, maxProps);
    }
    // A prop variant's mesh: height, radius, crown start (per unit of scale;
    // zero until it lands).
    Vec3 propBounds(u32 variant) const { return vegetation.propBounds(variant); }
    void requestRegenerate() { regenerateRequested = true; }
    // Variant meshes only (scatter/instances stay) — the tree builder's
    // regen trigger, applied at render()'s safe point.
    void requestReseedVegetation() { reseedVegetation = true; }
    // Grass-only re-scatter at the safe point (a scatter knob moved).
    void requestGrassRescatter() { grassRescatterRequested = true; }
    void invalidateOcclusion() { occlusion.invalidate(); }
    // Targeted chunk rebuilds (terrain chunk keys, keyOf()), applied at
    // the safe point in render(): remesh the ground in place (live during
    // a sculpt stroke, no hole), re-scatter grass/vegetation (on commit
    // and tile/lake publishes only — re-seeding every preview frame would
    // flicker). Requests accumulate across a frame in call order.
    void requestRemesh(std::span<const u64> chunkKeys) {
        sculptDirtyChunks.insert(sculptDirtyChunks.end(), chunkKeys.begin(),
                                 chunkKeys.end());
    }
    void requestRescatter(std::span<const u64> chunkKeys) {
        sculptScatterChunks.insert(sculptScatterChunks.end(),
                                   chunkKeys.begin(), chunkKeys.end());
    }
    // Chunk rebuilds still queued (the loading veil's convergence count).
    u32 pendingChunkRebuilds() const {
        return static_cast<u32>(sculptDirtyChunks.size() +
                                sculptScatterChunks.size());
    }
    // The panels' Save button: the scene performs the plugin write
    // (consumeSaveTuningRequest).
    void requestSaveTuning() { saveTuningRequested = true; }

    // --- Sub-system knobs and stats -------------------------------------
    // The live tuning structs the panels and the Forms<->flat-params seam
    // edit in place (each stays stored on its system — the lane tables
    // hold member pointers into them).
    render::GrassRenderTuning& grassRenderTuning() {
        return grass.renderTuning;
    }
    const render::GrassRenderTuning& grassRenderTuning() const {
        return grass.renderTuning;
    }
    render::GrassScatterTuning& grassScatterTuning() {
        return grass.scatterTuning;
    }
    const render::GrassScatterTuning& grassScatterTuning() const {
        return grass.scatterTuning;
    }
    render::RcTuning& giTuning() { return radianceCascades.tuning; }
    const render::RcTuning& giTuning() const {
        return radianceCascades.tuning;
    }
    // PostFx carries its own knobs (froxel fog, temporal blends).
    render::PostFx& postFxSystem() { return postFx; }
    const render::PostFx& postFxSystem() const { return postFx; }
    render::SsdmChain& ssdmChain() { return ssdm; }
    render::TemporalAa& temporalAntiAliasing() { return temporalAa; }
    // CPU horizon culling: the rebake drift knob + the occluded count.
    render::ChunkOcclusion& chunkOcclusion() { return occlusion; }
    const render::ChunkOcclusion& chunkOcclusion() const {
        return occlusion;
    }
    // Per-pass GPU budget (the F6 table) and the worker JobSystem the
    // bakes run on (its JobProbe is the CPU-bake column).
    render::GpuProbe& gpuTimings() { return gpuProbe; }
    core::JobSystem* jobs() const { return jobSystem; }
    // Scene-driven streaming gates (sandbox boot): `hold` parks the
    // terrain/grass/vegetation rings while the base regions are not
    // published yet (meshing against the empty base would all be redone
    // on publish); `boost` widens the anti-stutter streaming budgets
    // while an opaque loading veil hides the frame.
    void setStreamingHold(bool hold) { streamingHold = hold; }
    void setStreamingBoost(bool boost) { streamingBoost = boost; }

    // The lights-UBO capacity (FrameDecisions.hpp holds the values; the
    // extract and the scene read them through here).
    static constexpr u32 kMaxLights = render::kMaxLights;
    static constexpr u32 kFallbackLights = render::kFallbackLights;

    // Every frame-level tuning knob in ONE public struct: the dev panels
    // (game/ui/RenderTuningPanels) and the Forms<->flat-params seam
    // (game/scenes/RenderTuningIo) edit it in place, render() reads it.
    // Sub-system knobs stay on their system, reached through the
    // accessors above; requests go through the request*() verbs.
    //
    // What a measure can leave out of the frame (`leaveout` in the console).
    // A tiled GPU runs a pass as one unit and cannot be timed inside it:
    // there, the cost of a part is the frame with it less the frame without.
    enum class FramePart : u32 {
        Vegetation, Grass, Ground, Meshes, Characters, Far, Sky,
        GroundCasters, VegetationCasters, MeshCasters, Count
    };
    static constexpr std::string_view kFramePartNames[] = {
        "veg", "grass", "ground", "meshes", "characters", "far", "sky",
        "groundcast", "vegcast", "meshcast" };
    static_assert(std::size(kFramePartNames) ==
                  static_cast<size_t>(FramePart::Count));
    struct RenderTuning {
        u32 leaveOut { 0 }; // bits of FramePart
        bool leftOut(FramePart part) const {
            return (leaveOut >> static_cast<u32>(part)) & 1u;
        }
        bool occlusion { true }; // height-horizon occlusion culling (A/B)
        // Seasons (until a season system drives them): autumn color blend
        // and deciduous leaf fall, per-slot weighting from the species.
        f32 seasonAutumn { 0.0f };
        f32 seasonLeafFall { 0.0f };
        // The scene's resolution against the window's (1 = the window's
        // own): the offscreen target and every pass that reads it take
        // the scaled size, the composite stretches the result to the
        // window, the UI stays at the window's. Recreate keyed on the
        // applied size.
        f32 renderScale { 1.0f };
        // Temporal anti-aliasing (TemporalAa): the scene drawn through a
        // view shifted by a new fraction of a pixel each frame, gathered
        // at the window's size. What makes a renderScale under 1 sharp.
        bool temporalAa { true };
        // Mip bias of the surface textures under it, added to the one the
        // render scale asks for.
        f32 temporalMipBias { 0.0f };
        f32 temporalSharpening { 0.8f };
        bool gpuOcclusion { true }; // Hi-Z compute culling (A/B)
        // GPU-driven terrain path (docs/RENDERING.md §6.0): the cull's
        // commands drive drawIndexedIndirect — no CPU verdict on this path.
        bool gpuIndirect { true };
        // CSM round-robin (docs/RENDERING.md): cascade 0 renders every
        // frame, the far cascades alternate. A SKIPPED cascade keeps its
        // previous matrix (receiver and caster UBOs alike) so the stale
        // depth still matches; a sun step re-renders everything that frame.
        bool shadowRoundRobin { true };
        // CSM sharpness: texels per cascade side — recreate keyed on the
        // applied value (the reflectionScale pattern).
        i32 shadowResolution { 2048 };
        // The planar reflection levers: auto-skip renders it only when a
        // RESIDENT below-sea chunk is in the frustum (edge case: sea at
        // the horizon beyond the ring — the A/B toggle exists for exactly
        // that check), and the resolution scale trades mirror sharpness
        // for fill rate.
        bool reflectionAutoSkip { true };
        f32 reflectionScale { 0.5f };
        // Clustered-forward light culling (docs/RENDERING.md §5); gates
        // both the dispatch and the shaders' clustered path.
        bool clusteredLights { true };
        // A/B: the ambient follows the surface normal, derived from the
        // sky (render::SkyAmbient), vs one colour for every direction.
        bool skyAmbient { true };
        // How much thicker than the real one the clear air is: the world is
        // smaller than ours, its far mountains nearer.
        f32 airDensity { 3.0f };
        // The clear sky as the air scatters it, against the painted gradient.
        bool scatteredSky { true };
        // Reflections on ordinary matter (sky_reflection.glsl): the sky's
        // strength, the sun's, and the light that comes through leaves.
        f32 reflectSky { 1.0f };
        f32 reflectSun { 0.7f };
        f32 leafTranslucency { 1.0f };
        // Local exposure (LocalExposure): how far dark areas are lifted and
        // bright ones held, and what is given back to the detail.
        bool localExposure { true };
        f32 localShadows { 0.15f };
        f32 localHighlights { 0.3f };
        f32 localDetail { 1.15f };
        f32 skyAmbientTint { 0.5f };  // 0 authored hue .. 1 the sky's colours
        f32 skyAmbientEnergy { 0.5f }; // 0 authored level .. 1 the sky's
        Vec3 skyAmbientGround { 0.13f, 0.12f, 0.08f }; // ground return
        // A/B: the sun bounce follows the terrain light map's baked
        // returns (lit ground around, lit slopes above the horizon) vs
        // the receiver's own sun visibility over a flat ground.
        bool skyBounceBaked { true };
        f32 skyBounceSlope { 1.0f }; // strength of the slopes' return
        // Screen-space occlusion + one bounce on the ambient
        // (screengi.frag), half-res, read back one frame later. A
        // quality option: its cost is the knobs below.
        bool screenGi { true };
        f32 screenGiOcclusion { 1.0f };
        f32 screenGiBounce { 1.0f };
        f32 screenGiRadius { 3.0f };     // gather radius (m)
        f32 screenGiDistance { 120.0f }; // faded out past this (m)
        // Screen directions per pixel (at least two without the temporal
        // anti-aliasing, which averages one a frame).
        i32 screenGiSlices { 1 };
        i32 screenGiSteps { 8 };         // steps per half direction
        f32 screenGiThickness { 0.4f };  // depth of what the screen shows (m)
        bool terrainLight { true }; // worker-baked terrain sun/sky map
        bool farTerrain { true };   // distant silhouettes (§3.6)
        // A/B: the far rings' baked horizons (far_horizon.glsl) — the
        // relief's long shadows and sky openness past the light map.
        bool farReliefLight { true };
        bool farHorizon { true };   // the 57.6 km horizon ring (§6.0c)
        // Master switch of the shared height pyramid (E3): off = the
        // pyramid stops filling and every converted consumer falls
        // back to its exact pointwise path (same code, null snapshot).
        bool sharedHeightField { true };
        // Real-tree / far-impostor handoff: the tree keeps its size and
        // dissolves by screen dither over treeHandoffBand metres at the
        // end of its reach, the impostor dissolving the complementary
        // pixels.
        f32 treeHandoffBand { 40.0f }; // m, capped at 14 % of the reach
        bool mist { true };         // ground-mist raymarch (§3.5)
        // Live mist tuning (panel "Ground mist"); density/coverage are
        // weather-owned and ride AtmosphereParams instead.
        f32 mistCoverageSoftness { 0.6f };
        f32 mistReach { 1200.0f };
        // Fog optical-tail factor past the 2.5 km knee (applyFog):
        // 1 = legacy exponential, lower opens the horizon.
        f32 fogHorizonTail { 0.30f };
        Vec4 mistShape { 0.0035f, 0.02f, 0.2f, 49.0f };
        // Volumetric sky clouds (§8): A/B vs the 2D dome layer + the
        // shape and light knobs (panel "Sky clouds"; thickness/sigma/
        // erosion — coverage/height/scale stay the weather cloudInfo
        // lanes).
        bool skyClouds { true };
        // A/B: the weather-map clouds (cells, banks, a 3D form, baked
        // self-shadowing) vs the FBM clouds. Drives the dome and the
        // ground shadows too.
        bool skyCloudWeather { true };
        f32 skyCloudBanks { 0.6f };     // banks and clear lanes
        f32 skyCloudHaze { 25000.0f };  // fade into the sky (m)
        f32 skyCloudDailyRise { 400.0f };      // base climb by mid-afternoon (m)
        f32 skyCloudHighHeight { 8000.0f };    // the dome's high layer (m)
        f32 skyCloudSheetThickness { 260.0f }; // the low layer as a sheet (m)
        // The sea of clouds' modelling (FrameUniforms::cloudSheetInfo).
        f32 skyCloudSheetSwell { 0.38f };  // troughs, share of the thickness
        f32 skyCloudSheetSlope { 0.45f };  // shading of slopes off the sun
        f32 skyCloudSheetTrough { 0.4f };  // shading of the troughs
        // Subalpine heath stages (FrameUniforms::heathInfo): metres
        // below the snow line where each deposit starts / is settled.
        f32 heathTurfStart { 260.0f };
        f32 heathTurfFull { 140.0f };
        f32 heathMeadowStart { 170.0f };
        f32 heathMeadowFull { 50.0f };
        // Steep ground read from the side (FrameUniforms::steepInfo):
        // strength (0 = off), the slopes it starts and is whole at.
        f32 steepSideStrength { 1.0f };
        f32 steepSideStart { 0.28f };
        f32 steepSideFull { 0.45f };
        // The sky clouds march one pixel in N per frame (1, 2 or 4); the
        // others keep their reprojected history. 1 = the A/B reference.
        i32 skyCloudAmortize { 4 };
        // x thickness (m), y sigma (1/m), z erosion, w thickness<->coverage.
        Vec4 skyCloudShape { 440.0f, 0.065f, 0.31f, 3.4f };
        // x body gain, y body g, z ambient gain, w lining gain.
        Vec4 skyCloudLight { 19.9f, 0.3f, 0.9f, 30.2f };
        f32 skyCloudLiningLobe { 0.8f }; // lining HG g (halo tightness)
        f32 skyCloudPowder { 1.0f };     // dark-edge strength
        f32 skyCloudPuffiness { 0.5f };  // fractal edge erosion
        f32 skyCloudRimGain { 25.0f };   // view-thin silhouette glow
        f32 skyCloudRimLobe { 0.75f };
        f32 skyCloudBaseDark { 7.4f };   // storm-base ambient occlusion
        bool mistNoiseTex { true }; // A/B: baked volume vs analytic fbm3
        f32 mistDetailDropout { 400.0f };
        i32 mistSteps { 16 }; // per-pixel march steps (EMA covers the rest)
        f32 mistPuffiness { 0.5f }; // fractal edge florets
        f32 mistSunBoost { 10.0f }; // sun-beam gain (silver lining)
        // Light shaping: x = forward HG lobe g, y = backscatter weight,
        // z = ambient gain, w = ambient floor in shadow.
        Vec4 mistLight { 0.95f, 0.8f, 1.25f, 0.6f };
        bool wireframe { false };
        bool tonemap { true };
        // BotW step lighting vs classic wrap (A/B). Off: the realistic
        // terrain-texturing look owns this branch; the panel checkbox
        // brings the cel ramp back.
        bool stylized { false };
        bool shadows { true };
        bool cascadeDebug { false };
        bool reflections { true };
        bool contactShadows { true };
        // Half-res SSAO (ssao.frag): contact-scale crevice darkening. Off:
        // the screen-space bounce darkens the same creases, and only the
        // ambient, where this one darkens the sun too.
        bool ssao { false };
        f32 ssaoStrength { 0.85f };
        f32 ssaoRadius { 0.7f };
        // SSDM (ssdm_*.frag — Lobel 2008): screen-space scatter of the
        // alpha-packed relief. Mode: 0 = off, 1 = half-res chain +
        // edge-aware upsample (~2.4 ms), 2 = full res (~17 ms on M1,
        // kept for its crispness).
        i32 ssdmMode { 2 };
        f32 ssdmAmp { 0.12f }; // world amplitude (m)
        bool keyShadow { true }; // interiors
        bool meshShadowCasters { true };
        // Analytical grade — OFF by default while the GI is tuned (the
        // grade masks what the light bounces are doing; revisit later);
        // the A/B checkbox remains.
        bool grading { false };
        f32 gradeVibrance { 0.3f };
        f32 gradeSplitTone { 0.35f };
        f32 gradeContrast { 1.06f };
        // Auto-exposure — ON by default; the A/B checkbox remains.
        bool autoExposure { true };
        f32 autoExposureMin { 0.4f };
        f32 autoExposureMax { 2.5f };
        // Stylized ramp (stylized.glsl lanes; defaults = shipped cel look).
        Vec4 stylizedDiffuse { 0.02f, 0.09f, 0.32f, 0.40f };
        Vec4 stylizedShadow { 0.45f, 0.55f, 0.0f, 0.6f };
        // Character/prop cel specular: strength, threshold, exponent.
        Vec4 stylizedSpec { 0.35f, 0.35f, 24.0f, 0.0f };
        f32 interiorDaylightWeight { 0.6f }; // interior<->outside coupling
        f32 interiorDustDensity { 0.025f };  // uniform dust indoors
        f32 exposure { 1.0f };
        i32 debugBuffer { 0 }; // 0 off, 1 bloom, 2 god rays, 3 volumetric
        // Water debug view (panel > Water): 0 off, 1 flow, 2 torrent,
        // 3 river UV, 4-6 water-info texture channels.
        i32 waterDebug { 0 };
    };
    RenderTuning tuning;

    // Development capture: writes the next rendered frame to a PNG file,
    // read back from the GPU targets. False while one is pending or
    // without compute support.
    bool requestCapture(const str& path) {
        return frameCapture.request(path);
    }

private:
    RendererConfig cfg {};

    // Config AND device capability, resolved once in create() — the
    // only mount test the frame code performs afterwards. A flag off
    // means the system was never created: no GPU resource, no tick,
    // no pass. The cfg flags alone stay in `cfg` for config().
    struct Mounted {
        bool terrain { false };      // + height pyramid, light/shade
                                     //   maps, fire scorch, far rings
        bool mist { false };         // mist map + noise volume
                                     //   (terrain && postFx)
        bool occlusion { false };    // CPU height-horizon culling
        bool gi { false };           // radiance cascades
        bool grass { false };
        bool vegetation { false };
        bool sky { false };          // dome + cloud bake + rain
        bool shadows { false };      // CSM (offscreen + texture arrays)
        bool fx { false };           // particle pass (copyTexture)
        bool water { false };        // sea, reflection, composite
                                     //   (cfg && copyTexture)
        bool postFx { false };       // bloom/rays/mist/SSAO/auto-expo
                                     //   (cfg && offscreen && HDR && copy)
        bool froxels { false };      // froxel fog inside postFx (cfg)
        bool gpuOcclusion { false }; // Hi-Z compute cull (cfg && compute
                                     //   && copy && offscreen)
        bool clusters { false };     // clustered light lists (compute)
        bool offscreen { false };    // HDR scene target, tonemap
                                     //   composite, SSDM (offscreen caps)
        bool sceneCopy { false };    // pre-water color/depth snapshots
                                     //   (copyTexture)
        bool sprites { false };      // instanced 2D sprites (cfg)
    };
    static Mounted resolveMounted(const RendererConfig& cfg,
                                  const rhi::DeviceCaps& caps);
    Mounted mounted {};

    // One mounted subsystem and its lifecycle verbs. The steps are
    // plain function pointers (captureless lambdas in the table
    // definition — no virtual dispatch, no std::function); a null step
    // is a system without that verb. kSystems (the .cpp) lists them in
    // creation order, the dependencies written on the table.
    struct SystemEntry {
        const char* name;
        bool Mounted::*mounted;
        void (*create)(WorldRenderer&, rhi::Device&, core::JobSystem&);
        void (*destroy)(WorldRenderer&, rhi::Device&);
        void (*refresh)(WorldRenderer&, rhi::Device&);
        void (*regenerate)(WorldRenderer&, rhi::Device&);
    };
    static const SystemEntry kSystems[];

    // Offscreen color+depth target at window size, recreated on resize.
    void ensureOffscreenTarget(rhi::Device& device, u32 width, u32 height,
                               u32 windowWidth, u32 windowHeight);
    void destroyOffscreenTarget(rhi::Device& device);
    // Pipeline recipes too long to read inline at their draw site; each
    // is a WatchedPipeline::ensure (first build + shader hot reload).
    void ensureSkinnedPipeline(rhi::Device& device);
    void ensureCasterPipelines(rhi::Device& device);
    void drawSceneMeshes(engine::FrameContext& frame,
                         const render::RenderSnapshot& snapshot,
                         const RenderView& view,
                         const render::Frustum* cull = nullptr);
    // The GI chain's per-frame recording — post-CSM slot, or end of
    // frame when pipelined (docs/RENDERING.md PG2).
    void recordGiUpdate(engine::FrameContext& frame,
                        const render::RenderSnapshot& snapshot,
                        const RenderView& view,
                        const render::FrameUniforms& uniforms,
                        bool clustered);
    void drawSkinned(engine::FrameContext& frame,
                     const render::RenderSnapshot& snapshot,
                     const RenderView& view);
    void drawWaterVolumes(engine::FrameContext& frame,
                          const render::RenderSnapshot& snapshot);
    // `cull` = the target volume's frustum (cascade ortho / key tile /
    // rain window); null draws everything.
    void drawShadowCasters(engine::FrameContext& frame,
                           const render::RenderSnapshot& snapshot,
                           const RenderView& view, u32 cascade,
                           const render::Frustum* cull = nullptr);
    void drawCastersInto(engine::FrameContext& frame,
                         const render::RenderSnapshot& snapshot,
                         const RenderView& view,
                         rhi::BindGroupHandle casterGroup,
                         const render::Frustum* cull = nullptr);
    // render()'s pass sequence, one method per pass: render() itself
    // reads as the frame's table of contents and owns only the
    // per-frame decisions (cascade fit, key-light picks, the uniform
    // composition) that the passes consume — the pure ones live in
    // landscape/FrameDecisions.hpp.
    void logBudgetOnce(const core::FrameProbe* cpuProbe);
    void pumpPipelinesAndRequests(engine::FrameContext& frame);
    void pumpStreaming(engine::FrameContext& frame, const RenderView& view);
    // The sun hysteresis + the CSM round-robin: which cascades
    // re-render this frame and with which matrices (updates the
    // cascade UBOs; `cascades`/`cascadeDue` come out ready to record).
    void fitShadowCascades(
        engine::FrameContext& frame, const render::Camera3D& camera,
        const Vec3& sunDirection, f32 shadowStrength,
        render::ShadowMapper::Cascades& cascades,
        array<bool, render::ShadowMapper::kCascadeCount>& cascadeDue);
    // Planar reflection this frame: above the surface, mirror target
    // present, and (auto-skip) some sea actually in view.
    bool reflectionWanted(const RenderView& view,
                          const render::Frustum& viewFrustum);
    // Everything the frame UBO is composed from (FrameComposer.hpp):
    // the view, the tuning knobs and the subsystems' per-frame lanes.
    // The pass-level bind groups of a pass that draws the world's
    // surfaces, as (slot, group), unbuilt ones left out. Main = the
    // camera's view; Mirror = the planar reflection, which has neither
    // the screen-space receivers (slot 5) nor the GI volume (slot 6).
    enum class PassGroups { Main, Mirror };
    vector<std::pair<u32, rhi::BindGroupHandle>>
    passGroups(PassGroups which) const;
    render::FrameComposerInputs composerInputs(
        engine::FrameContext& frame, const render::RenderSnapshot& snapshot,
        const RenderView& view, const Mat4& viewProj,
        const render::SkySystem::SkyState& skyState,
        const render::ShadowMapper::Cascades& cascades, f32 shadowStrength,
        bool reflectionsActive);
    void recordKeyShadowTiles(engine::FrameContext& frame,
                              const render::RenderSnapshot& snapshot,
                              const RenderView& view,
                              const vector<KeyShadowPick>& keyShadowPicks);
    void recordRainOcclusion(engine::FrameContext& frame,
                             const render::RenderSnapshot& snapshot,
                             const RenderView& view,
                             const render::FrameUniforms& frameData);
    void recordShadowCascades(
        engine::FrameContext& frame,
        const render::RenderSnapshot& snapshot, const RenderView& view,
        const render::ShadowMapper::Cascades& cascades,
        const array<bool, render::ShadowMapper::kCascadeCount>& cascadeDue,
        f32 shadowStrength);
    void recordReflection(engine::FrameContext& frame,
                          const RenderView& view,
                          const render::FrameUniforms& uniforms,
                          bool reflectionsActive);
    void recordMainPass(engine::FrameContext& frame,
                        const render::RenderSnapshot& snapshot,
                        const RenderView& view,
                        const render::Frustum& viewFrustum,
                        const render::FrameUniforms& frameData,
                        bool useOffscreen);
    void recordCopyHizWater(engine::FrameContext& frame,
                            const RenderView& view, const Mat4& viewProj,
                            bool useOffscreen);
    void recordPostFx(engine::FrameContext& frame, const RenderView& view,
                      const render::FrameUniforms& frameData,
                      bool useOffscreen);
    // Tonemap composite into the backbuffer (game UI included), or the
    // UI alone when no offscreen target exists.
    void recordComposite(engine::FrameContext& frame, const RenderView& view,
                         bool useOffscreen);
    // The water surface the camera sits under (submersion input).
    f32 effectiveWaterSurfaceY(const render::RenderSnapshot& snapshot,
                               const RenderView& view) const;

    uptr<render::ShaderLibrary> shaders;
    // The 2D path (cfg.sprites): its own shader and buffers, no FrameUbo.
    uptr<render::SpriteRenderer> spriteRenderer;
    render::Camera2D camera2d;
    render::TerrainSystem terrain;
    render::GrassSystem grass;
    render::VegetationSystem vegetation;
    render::SkySystem sky;
    render::ChunkOcclusion occlusion;
    render::GpuOcclusion gpuOcclusion;
    std::unordered_set<u64> combinedOccluded; // CPU horizon (legacy path)
    vector<render::TerrainSystem::ChunkAabb> occlusionAabbs;
    vector<render::GpuOcclusion::Candidate> occlusionCandidates;
    // The nearest-first sort of the candidates (scratch, reused).
    vector<std::pair<u32, u32>> occlusionOrder; // distance bits, index
    vector<std::pair<u32, u32>> occlusionOrderScratch;
    vector<render::GpuOcclusion::Candidate> occlusionSorted;
    // Set by the cull's run() each frame, consumed by the NEXT frame's
    // main pass: the indirect commands are at most one frame stale
    // (returning from an interior invalidates them).
    bool occlusionCommandsFresh { false };
    render::ShadowMapper shadows;
    f32 appliedReflectionScale { 0.5f };
    render::ShadowMapper::Cascades lastCascades {};
    bool lastCascadesValid { false };
    u64 shadowFrame { 0 };
    render::WaterSystem water;
    render::FxRenderer fx; // the CPU-particle pass
    render::PostFx postFx;
    render::LightClusters lightClusters;
    render::GpuProbe gpuProbe; // per-pass GPU budget (docs/RENDERING.md)
    u64 perfFrames { 0 }; // the one-shot "gpu budget" log's frame count
    // The JobSystem the subsystems bake on; kept for the worker-job
    // cost table (JobProbe drain + the one-shot "cpu bakes" log line).
    core::JobSystem* jobSystem { nullptr };
    // Knob-drag debouncers: expensive rebakes fire once per drag.
    core::SettleTimer<f32> giTintSettle;
    // What the grass bakes in, from the ground: splat scale and tint, the four
    // green variants, the climate's five deposits, the heath's four heights.
    static constexpr size_t kGrassKnobs = 2 + 4 * 3 + 5 * 3 + 4;
    core::SettleTimer<array<f32, kGrassKnobs>> grassKnobSettle;
    array<f32, kGrassKnobs> appliedGrassKnobs {};
    // The shared height pyramid the coarse maps sample (E3 axis).
    render::HeightField heightField;
    // Worker-baked terrain sun-shadow + sky-openness map.
    render::TerrainLightMap terrainLightMap;
    render::TerrainShadeMap terrainShadeMap;
    render::TerrainPathMap terrainPathMap;
    render::FireScorchMap fireScorch;
    // Distant landscape silhouettes beyond the streaming ring (§3.6):
    // two camera-centered rings of the same machinery, the 18 km inner
    // ring (with tree impostors) and the 57.6 km horizon ring (§6.0c)
    // ridden 16 m under it. Index order = distance order; the configs
    // are kFarRingConfigs in the .cpp.
    static constexpr u32 kInnerRing = 0;
    static constexpr u32 kHorizonRing = 1;
    static constexpr u32 kFarRingCount = 2;
    array<render::FarTerrain, kFarRingCount> farRings;
    // The far-tree impostor atlas (baked from the tree variants when
    // they land) and the push block the far rings draw with.
    render::TreeImpostorAtlas treeImpostors;
    render::FarTerrain::ImpostorPush farImpostorPush {};
    // The far rings' cut under the resident chunks (FarResidencyUbo,
    // far_terrain.frag): one bit per chunk of the terrain ring,
    // refilled every frame before the far draws.
    rhi::UniqueBuffer farResidencyUbo;
    rhi::UniqueBindGroup farResidencyGroup;
    vector<u32> farResidencyBits;
    void updateFarResidency(rhi::Device& device, const Vec3& cameraPos);
    // The inner ring follows the far-terrain toggle alone; the horizon
    // ring needs its own toggle on top.
    bool farRingEnabled(u32 ring) const {
        return tuning.farTerrain &&
               (ring == kInnerRing || tuning.farHorizon);
    }
    // Worker-baked valley data for the ground-mist raymarch (§3.5).
    render::MistMap mistMap;
    // Shared tileable Perlin-Worley volume (mist + sky-cloud erosion).
    render::NoiseVolume noiseVolume;
    // Development capture of the frame to a file (console `capture`).
    render::FrameCapture frameCapture;
    // The GI voxel clipmap (docs/RENDERING.md) +
    // cascades; its tuning is the render panel's "Global illumination".
    render::RadianceCascades radianceCascades;
    vector<render::RcBox> rcBoxes;     // per-frame injection lists,
    vector<render::RcLight> rcLights;  // reused to avoid re-allocations
    vector<render::VegetationSystem::GiProp> vegGiProps; // forests -> GI
    bool regenerateRequested { false };
    // A/B checkbox flips this; render() swaps the variant meshes at its
    // safe point (mesh-only — instance buffers and scatter stay resident).
    bool reseedVegetation { false };
    // Grass panel: a scatter knob moved — grass-only re-scatter next frame.
    bool grassRescatterRequested { false };
    // The hysteresis-quantized sun the shadow cascades follow (a
    // continuously rotating light re-bases the texel snap every frame —
    // crawling edges); lighting keeps the smooth skyState sun.
    Vec3 shadowSunDirection { 0.0f, 1.0f, 0.0f };
    bool saveTuningRequested { false }; // panels' Save button -> the scene
    // Stamp of the mesh array the caster pass indexed meshDraws with;
    // the lit pass asserts it saw the same one, then clears it.
    const void* casterMeshesData { nullptr };

    rhi::UniqueBuffer frameUbo;
    rhi::UniqueBindGroup frameBindGroup;
    // Local lights UBO (binding 5, same group as FrameUbo).
    rhi::UniqueBuffer lightsUbo;

    // Chunks awaiting the safe-point rebuild in render() (requestRemesh /
    // requestRescatter).
    vector<u64> sculptDirtyChunks;
    vector<u64> sculptScatterChunks;
    // Scene-driven streaming gates — see setStreamingHold/Boost.
    bool streamingHold { false };
    bool streamingBoost { false };

    rhi::UniqueTexture whiteTexture; // albedoTexture = 0 -> plain tint
    rhi::UniqueSampler meshSampler;
    // Per-snapshot-entry GPU state (tiny N; instancing per model+material
    // is the planned next step of the contract — docs/ARCHITECTURE.md).
    // Unique members — vector erase/clear frees the GPU state.
    // std140 ModelUbo mirror, shared by the mesh and skinned draws.
    struct ModelUniforms {
        Mat4 model { 1.0f };
        Vec4 tint { 1.0f };
        Vec4 info { 0.0f }; // x = emissive, y = tint masked by albedo alpha
        // x = character material (skinned.frag), or 1 = metal (mesh_surface);
        // y = held before the eye: the projection's depth constant (eye_clip).
        Vec4 info2 { 0.0f };
        Mat4 eyeModel { 1.0f };
        bool operator==(const ModelUniforms&) const = default;
    };
    void uploadInstances(engine::FrameContext& frame,
                         const render::RenderSnapshot& snapshot,
                         const render::Camera3D& camera);
    // Where a drawn thing stood last frame, for the temporal anti-aliasing.
    // `moves` = its own motion must be written this frame.
    struct Motion {
        core::Guid model {};
        bool fromEye { false };
        bool known { false };
        bool moves { false };
        Mat4 placed { 1.0f };
        Mat4 before { 1.0f };
        void follow(const core::Guid& what, bool heldByEye, const Mat4& now);
    };
    struct MeshDraw {
        rhi::UniqueBuffer ubo;
        ModelUniforms written; // what `ubo` holds
        rhi::UniqueBindGroup group;
        rhi::TextureHandle boundTexture {}; // NON-owning (residency cache)
        core::Guid material {};
        rhi::UniqueBindGroup casterGroup; // ubo at binding 4
        rhi::UniqueBindGroup plainGroup;  // the ubo alone (buildings)
        Motion motion;
    };
    vector<MeshDraw> meshDraws;
    WatchedPipeline meshPipeline;
    // Generated buildings: their own shader over the material arrays.
    WatchedPipeline buildingPipeline;
    render::BuildingMaterials buildingMaterials;
    // Generated dungeon rock: the same shader on its own arrays.
    render::BuildingMaterials dungeonMaterials;

    // Per-NPC draw state, keyed by entity id, mark/swept against
    // snapshot.skinned (mark/sweep by entity id).
    struct SkinnedDraw {
        u64 entityId { 0 };
        bool seen { false };
        rhi::UniqueBuffer paletteSsbo {};
        rhi::UniqueBuffer modelUbo {};
        rhi::UniqueBindGroup group {};
        rhi::UniqueBindGroup casterGroup {}; // ubo b4 + palette b2
        Motion motion;
        vector<Mat4> palette; // what paletteSsbo holds
        rhi::UniqueBuffer previousPaletteSsbo {};
        rhi::UniqueBindGroup velocityGroup {}; // ubo b1, palettes b2 and b3
        // One per SkinnedPart: its tint and its albedo.
        struct Part {
            rhi::UniqueBuffer ubo {};
            ModelUniforms written {};
            rhi::UniqueBindGroup group {};
            rhi::TextureHandle boundTexture {};
        };
        vector<Part> parts;
    };
    vector<SkinnedDraw> skinnedDraws;
    WatchedPipeline skinnedPipeline;
    WatchedPipeline skinnedTwoSidedPipeline; // hair cards, lashes

    // Placed water volumes — one alpha-blended
    // surface quad per volume.
    struct WaterQuad {
        u64 entityId { 0 };
        bool seen { false };
        rhi::UniqueBuffer vertices {};
        rhi::UniqueBuffer ubo {};
        rhi::UniqueBindGroup group {};
    };
    vector<WaterQuad> waterQuads;
    // Transient water meshes (snapshot.waterMeshes): the same pipeline
    // and look, a dynamic vertex buffer rewritten every frame.
    struct WaterMeshSlot {
        u64 id { 0 };
        bool seen { false };
        rhi::UniqueBuffer vertices {};
        u64 capacityBytes { 0 };
        u32 vertexCount { 0 };
        rhi::UniqueBuffer ubo {};
        rhi::UniqueBindGroup group {};
    };
    vector<WaterMeshSlot> waterMeshSlots;
    WatchedPipeline waterVolumePipeline;
    // Procedural rain streaks + the top-down
    // occlusion depth (no rain under roofs) + global wetness.
    WatchedPipeline rainPipeline;
    rhi::UniqueTexture rainOcclusionTex;
    rhi::UniqueFramebuffer rainOcclusionFb;
    rhi::UniqueSampler rainSampler;
    rhi::UniqueBuffer rainOcclusionUbo;
    rhi::UniqueBindGroup rainCasterGroup;
    rhi::UniqueBindGroup rainReceiverGroup;

    // Meshes + skinned NPCs cast into the sun cascades
    // (depth-only pipelines; the model UBOs are re-used, one frame behind
    // for NPCs — invisible at shadow resolution).
    WatchedPipeline meshCasterPipeline;
    WatchedPipeline skinnedCasterPipeline;
    // The interior key-light shadow — ONE perspective
    // depth layer from the castsShadow light nearest the camera.
    // Key-shadow ATLAS (docs/RENDERING.md §5 B6): one 2048^2 depth target,
    // 2x2 tiles of 1024^2 — the up-to-4 best-scored castsShadow lights
    // render one tile each (one caster UBO/group per tile: the same
    // buffer updated 4x mid-recording would clobber itself).
    static constexpr u32 kKeyShadowSlots = 4;
    rhi::UniqueTexture keyShadowTex;
    rhi::UniqueFramebuffer keyShadowFb;
    rhi::UniqueSampler keyShadowSampler;
    array<rhi::UniqueBuffer, kKeyShadowSlots> keyShadowUbos;
    array<rhi::UniqueBindGroup, kKeyShadowSlots> keyShadowCasterGroups;
    // Slot 5 of the main pass: the key-shadow atlas (unit 6) and, once
    // the post targets exist, last frame's screen-space GI (unit 14).
    rhi::UniqueBindGroup keyShadowReceiverGroup;
    void rebuildReceiverGroup(rhi::Device& device);
    // The view the screen-space GI was last rendered through, and
    // whether that result is usable by this frame's surfaces.
    Mat4 screenGiViewProj { 1.0f };
    bool screenGiValid { false };
    // The inner far ring's horizon bake the receiver group holds.
    u32 receiverHorizonStamp { 0 };
    u32 frameCounter { 0 }; // FrameUniforms::time.y
    // Where the cloud map baked last frame sits (weather-map clouds
    // only; w = 0 when there is none).
    Vec4 cloudMapPrevious { 0.0f };

    rhi::UniqueTexture offscreenColor;
    rhi::UniqueTexture offscreenDepth;
    rhi::UniqueFramebuffer offscreenFb;
    // Pre-water snapshots of the opaque scene (copyTexture targets).
    rhi::UniqueTexture sceneColorCopy;
    rhi::UniqueTexture sceneDepthCopy;
    rhi::UniqueBindGroup waterSceneBindGroup;
    render::TemporalAa temporalAa;
    render::LocalExposure localExposure;
    // Whether THIS frame goes through it (decided once, in render()).
    bool temporalActive { false };
    WatchedPipeline velocityMeshPipeline;
    WatchedPipeline velocitySkinnedPipeline;
    void recordVelocity(engine::FrameContext& frame,
                        const render::RenderSnapshot& snapshot,
                        const RenderView& view,
                        const render::Frustum& viewFrustum);
    // SSDM scatter chain (landscape/SsdmChain.hpp) over the scene
    // copies; its targets follow the offscreen target, so a mode change
    // is one of the target's recreation keys (the reflectionScale
    // pattern).
    render::SsdmChain ssdm;
    i32 appliedSsdmMode { -1 };
    // Half-res mirrored scene for the water's planar reflection.
    rhi::UniqueTexture reflectionColor;
    rhi::UniqueTexture reflectionDepth;
    rhi::UniqueFramebuffer reflectionFb;
    rhi::UniqueBuffer reflectionUbo;
    rhi::UniqueBindGroup reflectionBindGroup;
    rhi::UniqueSampler depthSampler; // nearest — depth must not filter
    rhi::UniqueSampler blitSampler;
    // One blit group per adaptation ping-pong side (binding 5 = the
    // exposure texture the tonemap taps); [0] doubles as the only group
    // on the no-postFx fallback path.
    array<rhi::UniqueBindGroup, 2> blitBindGroups;
    WatchedPipeline blitPipeline;
    // The size the scene is rendered at this frame (tuning.renderScale).
    u32 sceneWidth(const engine::FrameContext& frame) const;
    u32 sceneHeight(const engine::FrameContext& frame) const;
    u32 offscreenWidth { 0 };
    u32 offscreenHeight { 0 };
    u32 offscreenWindowWidth { 0 };
    u32 offscreenWindowHeight { 0 };
};

} // namespace render
