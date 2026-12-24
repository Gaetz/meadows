#include "engine/building/BuildingLayers.hpp"
#include "engine/dungeon/DungeonLayers.hpp"
#include "engine/render/WorldRenderer.hpp"

#include "engine/core/Clock.hpp"
#include "engine/core/Assert.hpp"

#include <cmath>

#include <algorithm>
#include <cstdio>
#include <iterator>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "engine/rhi/FrameContext.hpp"
#include "engine/assets/MeshData.hpp" // render::MeshVertex / SkinnedVertex
#include "engine/core/Jobs.hpp"
#include "engine/core/Log.hpp"
#include "engine/render/MeshVertexLayout.hpp"
#include "engine/terrain/WaterQuery.hpp"
#include "engine/render/Projection.hpp"
#include "engine/render/landscape/FrameUniforms.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/MeshCache.hpp"
#include "engine/render/TextureCache.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/render/FrameComposer.hpp"
#include "engine/render/PipelinePresets.hpp"

namespace render {

namespace {

constexpr const char* kTonemapShader = "tonemap";

// World-space AABB of a mesh instance: the local bounds through the
// model matrix, corner-expanded. Shared by the caster/main-pass cull
// and the GI box inject.
void instanceWorldBounds(const Mat4& transform,
                         const MeshCache::CpuMesh& cpu, Vec3& lo,
                         Vec3& hi) {
    lo = Vec3 { 1e9f };
    hi = Vec3 { -1e9f };
    for (u32 corner = 0; corner < 8; ++corner) {
        const Vec3 local {
            (corner & 1) ? cpu.boundsMax.x : cpu.boundsMin.x,
            (corner & 2) ? cpu.boundsMax.y : cpu.boundsMin.y,
            (corner & 4) ? cpu.boundsMax.z : cpu.boundsMin.z
        };
        const Vec3 world = Vec3(transform * Vec4 { local, 1.0f });
        lo = glm::min(lo, world);
        hi = glm::max(hi, world);
    }
}

// Frustum test for one snapshot mesh. Conservative: a mesh whose CPU
// bounds are not resident yet (placeholder box while decoding) always
// passes — resolve() must keep being called so it loads at all.
bool instanceVisible(const Frustum* frustum, const Mat4& transform,
                     const MeshCache::CpuMesh* cpu) {
    if (!frustum || !cpu) {
        return true;
    }
    Vec3 lo;
    Vec3 hi;
    instanceWorldBounds(transform, *cpu, lo, hi);
    return frustum->intersectsAabb(lo, hi);
}

// Conservative bounding sphere of a skinned NPC (translate x rotation
// transform, no scale): torso anchor + reach for limbs and weapon.
constexpr f32 kSkinnedCasterRadius = 3.0f;

// The two far rings (docs/RENDERING.md §3.6, §6.0c), indexed by
// WorldRenderer::kInnerRing / kHorizonRing. The inner ring is
// FarTerrain's default (18 km, tree impostors); the horizon ring is the
// same machinery at world scale — no impostors (the canopy raise is the
// trees out there), sampled off the L3 pyramid level, ridden 16 m under
// the inner ring so the two never z-fight. The sea quad spans the
// farthest enabled ring: its half span derives from these.
constexpr FarTerrain::Config kFarRingConfigs[] = {
    {},
    { .span = 57600.0f,
      .gridN = 256,
      .treeFar = 0.0f,
      .extraSink = 16.0f,
      .minTexel = 256.0f,
      .probeName = "farHorizon" },
};
static_assert(std::size(kFarRingConfigs) == 2);

// What both far rings bake from, gathered once per frame: the real-tree
// silhouette is a measurement over the whole scatter (not free), the
// layer albedos the painted ground means, the pyramid the half-cell
// grid samples.
struct FarRingInputs {
    VegetationSystem::TreeSilhouette trees {};
    array<Vec3, 5> layerAlbedos {};
    sptr<const HeightField::Snapshot> field;
};

// How far the cloud base has climbed at `hour` (0-24), in [0,1]: the
// condensation level rises as the morning air warms and dries, peaks in
// mid-afternoon and sinks back through the evening.
f32 cloudBaseDailyRise(f32 hour) {
    return glm::smoothstep(7.0f, 15.0f, hour) *
           (1.0f - glm::smoothstep(18.0f, 23.0f, hour));
}

} // namespace

WorldRenderer::Mounted WorldRenderer::resolveMounted(
    const RendererConfig& cfg, const rhi::DeviceCaps& caps) {
    Mounted m;
    m.terrain = cfg.terrain;
    m.mist = cfg.terrain && cfg.postFx;
    m.occlusion = cfg.occlusion;
    m.gi = cfg.gi;
    m.grass = cfg.grass;
    m.vegetation = cfg.vegetation;
    m.sky = cfg.sky;
    m.shadows = caps.offscreenTargets && caps.textureArrays;
    m.fx = caps.copyTexture;
    m.water = cfg.water && caps.copyTexture;
    m.postFx = cfg.postFx && caps.offscreenTargets && caps.hdrFormats &&
               caps.copyTexture;
    m.froxels = cfg.froxels;
    m.gpuOcclusion = cfg.occlusion && caps.computeShaders &&
                     caps.copyTexture && caps.offscreenTargets;
    m.clusters = caps.computeShaders;
    m.offscreen = caps.offscreenTargets;
    m.sceneCopy = caps.copyTexture;
    m.sprites = cfg.sprites;
    return m;
}

// The mounted subsystems in creation order; create() and
// refresh/regenerate walk it forwards, destroy() backwards. The order
// carries the dependencies:
//  - the cluster SSBO is created BEFORE the frame bind group (it rides
//    binding 4 of that group) by create() itself; the table entry only
//    builds its pipeline, last, once every shader is loaded;
//  - `terrain` before `vegetation` (the scatter seeds from
//    terrain.params.seed) and before the far rings and the mist map
//    (they bake the same TerrainParams and the shared height pyramid);
//  - `ssdm` before `postFx`: both load fullscreen programs into the
//    shared library, in this order.
// Everything the always-on core owns (frame UBOs, mesh/skinned/rain/key-
// shadow resources, the tonemap) stays hand-written in create().
// far_terrain.frag's FarResidencyUbo: std140, uvec4[96] = 384 words
// = 12 288 chunk bits, enough for the ring at kMaxViewRadius (+2).
struct FarResidencyUbo {
    Vec4 info; // xy = origin chunk, z = side, w = chunk size (m)
    array<u32, 384> bits;
};

const WorldRenderer::SystemEntry WorldRenderer::kSystems[] = {
    { "terrain", &Mounted::terrain,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem& j) {
          r.terrain.create(d, *r.shaders, j,
                           { .albedo = r.cfg.terrainAlbedoPath,
                             .normal = r.cfg.terrainNormalPath,
                             .orm = r.cfg.terrainOrmPath,
                             .height = r.cfg.terrainHeightPath });
          r.heightField.create(j);
          r.terrainLightMap.create(d, j);
          r.terrainShadeMap.create(d, j);
          r.terrainPathMap.create(d, j);
          r.buildingMaterials.create(d, r.cfg.buildingMaterialPaths,
                                     building::Layer_Count);
          r.dungeonMaterials.create(d, r.cfg.dungeonMaterialPaths,
                                    dungeon::Layer_Count);
          r.fireScorch.create(d);
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.terrainLightMap.destroy(d);
          r.terrainShadeMap.destroy(d);
          r.terrainPathMap.destroy(d);
          r.buildingMaterials.destroy();
          r.dungeonMaterials.destroy();
          r.fireScorch.destroy(d);
          r.terrain.destroy(d);
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.terrain.refreshPipeline(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.terrain.regenerate(d); } },
    { "farRings", &Mounted::terrain,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem& j) {
          for (u32 ring = 0; ring < WorldRenderer::kFarRingCount; ++ring) {
              r.farRings[ring].create(d, *r.shaders, j,
                                      kFarRingConfigs[ring]);
          }
          r.farResidencyUbo = { d, d.createBuffer(
              { .usage = rhi::BufferUsage::Uniform,
                .size = sizeof(FarResidencyUbo),
                .dynamic = true },
              nullptr) };
          r.farResidencyGroup = { d, d.createBindGroup(
              { .entries = { { .binding = 1,
                               .buffer = r.farResidencyUbo } } }) };
          r.treeImpostors.create(d, d.caps().hdrFormats);
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.treeImpostors.destroy(d);
          r.farResidencyGroup.reset();
          r.farResidencyUbo.reset();
          for (FarTerrain& ring : r.farRings) {
              ring.destroy(d);
          }
      },
      [](WorldRenderer& r, rhi::Device& d) {
          for (FarTerrain& ring : r.farRings) {
              ring.refreshPipeline(d, *r.shaders);
          }
      },
      nullptr },
    { "mist", &Mounted::mist,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem& j) {
          r.mistMap.create(d, j);
          r.noiseVolume.create(d, *r.shaders); // no-op without caps
          r.frameCapture.create(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.mistMap.destroy(d);
          r.noiseVolume.destroy(d);
          r.frameCapture.destroy(d);
      },
      nullptr, nullptr },
    { "occlusion", &Mounted::occlusion,
      [](WorldRenderer& r, rhi::Device&, core::JobSystem& j) {
          r.occlusion.create(j);
      },
      nullptr, nullptr, nullptr },
    { "gi", &Mounted::gi,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem& j) {
          r.radianceCascades.create(d, *r.shaders, j);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.radianceCascades.destroy(d); },
      [](WorldRenderer& r, rhi::Device& d) {
          r.radianceCascades.refreshPipelines(d, *r.shaders);
      },
      nullptr },
    { "grass", &Mounted::grass,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem& j) {
          r.grass.create(d, *r.shaders, j);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.grass.destroy(d); },
      [](WorldRenderer& r, rhi::Device& d) {
          r.grass.refreshPipeline(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.grass.regenerate(d); } },
    // Rock variants: the scene overrides every rock slot with its
    // scanned meshes (LandscapeScene); the procedural placeholder only
    // shows in tool scenes that scatter no rocks.
    { "vegetation", &Mounted::vegetation,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem& j) {
          r.vegetation.create(d, *r.shaders, j, r.terrain.params.seed);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.vegetation.destroy(d); },
      [](WorldRenderer& r, rhi::Device& d) {
          r.vegetation.refreshPipeline(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.vegetation.regenerate(d, r.terrain.params.seed);
      } },
    { "sky", &Mounted::sky,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.sky.create(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.sky.destroy(d); },
      [](WorldRenderer& r, rhi::Device& d) {
          r.sky.refreshPipeline(d, *r.shaders);
      },
      nullptr },
    { "shadows", &Mounted::shadows,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.shadows.create(d);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.shadows.destroy(d); },
      nullptr, nullptr },
    { "fx", &Mounted::fx,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.fx.create(d, *r.shaders); // the particle pass
      },
      [](WorldRenderer& r, rhi::Device& d) { r.fx.destroy(d); },
      nullptr, nullptr },
    { "water", &Mounted::water,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem& j) {
          r.water.create(d, *r.shaders, j);
          r.reflectionUbo = { d, d.createBuffer(
              { .usage = rhi::BufferUsage::Uniform,
                .size = sizeof(render::FrameUniforms),
                .dynamic = true },
              nullptr) };
          r.reflectionBindGroup = { d, d.createBindGroup(
              { .entries = { { .binding = 0,
                               .buffer = r.reflectionUbo } } }) };
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.water.destroy(d);
          r.reflectionBindGroup.reset();
          r.reflectionUbo.reset();
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.water.refreshPipeline(d, *r.shaders);
      },
      nullptr },
    { "ssdm", &Mounted::offscreen,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.ssdm.create(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.ssdm.destroy(d); },
      nullptr, nullptr },
    { "postFx", &Mounted::postFx,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.postFx.create(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.postFx.destroy(d); },
      [](WorldRenderer& r, rhi::Device& d) {
          r.postFx.refreshPipelines(d, *r.shaders);
      },
      nullptr },
    { "temporalAa", &Mounted::postFx,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.localExposure.create(d, *r.shaders);
          r.temporalAa.create(d, *r.shaders);
          for (const char* name : { "velocity_mesh", "velocity_skinned" }) {
              r.shaders->load(name, { render::kFrameUbo, { "ModelUbo", 1 } });
          }
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.temporalAa.destroy(d);
          r.localExposure.destroy(d);
      },
      [](WorldRenderer& r, rhi::Device& d) {
          r.temporalAa.refreshPipelines(d, *r.shaders);
          r.localExposure.refreshPipelines(d, *r.shaders);
      },
      nullptr },
    { "gpuOcclusion", &Mounted::gpuOcclusion,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.gpuOcclusion.create(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.gpuOcclusion.destroy(d); },
      [](WorldRenderer& r, rhi::Device& d) {
          r.gpuOcclusion.refreshPipelines(d, *r.shaders);
      },
      nullptr },
    { "clusters", &Mounted::clusters,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.lightClusters.createPipeline(d, *r.shaders);
      },
      [](WorldRenderer& r, rhi::Device& d) { r.lightClusters.destroy(d); },
      [](WorldRenderer& r, rhi::Device& d) {
          r.lightClusters.refreshPipeline(d, *r.shaders);
      },
      nullptr },
    // Self-contained (own shader, own camera UBO): no dependency on the
    // rows above, so it sits last.
    { "sprites", &Mounted::sprites,
      [](WorldRenderer& r, rhi::Device& d, core::JobSystem&) {
          r.spriteRenderer = render::SpriteRenderer::create(d);
      },
      [](WorldRenderer& r, rhi::Device&) { r.spriteRenderer.reset(); },
      nullptr, nullptr },
};

void WorldRenderer::create(rhi::Device& device, core::JobSystem& jobs,
                               const RendererConfig& config,
                               const render::TerrainParams& worldParams) {
    cfg = config;
    jobSystem = &jobs;
    // The frame copy the systems table reads (vegetation seeds from it);
    // render() refreshes it from the view every frame.
    terrain.params = worldParams;
    if (!cfg.postFx) {
        cfg.froxels = false; // froxel fog lives in the postFx chain
    }
    mounted = resolveMounted(cfg, device.caps());
    // The fog knob follows the mount on every create (PostFx::destroy keeps
    // the other tuning knobs across a re-create; this one is a mount fact).
    postFx.froxelFog = mounted.froxels;
    frameUbo = { device, device.createBuffer({ .usage = rhi::BufferUsage::Uniform,
                                     .size = sizeof(render::FrameUniforms),
                                     .dynamic = true },
                                   nullptr) };
    // Local lights ride binding 5 of the SAME group — shaders that
    // don't declare the block simply ignore it.
    lightsUbo = { device, device.createBuffer(
        { .usage = rhi::BufferUsage::Uniform,
          // Sized from the STRUCT, not a hand-counted formula — the
          // formula missed the appended windowInfo array and the update
          // silently failed (range > size), freezing every light.
          .size = sizeof(LightsUniforms),
          .dynamic = true },
        nullptr) };
    // The cluster SSBO (docs/RENDERING.md §5) rides binding 4 of the frame
    // group so every pass sees the lists — created BEFORE the group.
    if (mounted.clusters) {
        lightClusters.createBuffer(device);
    }
    rhi::BindGroupDesc frameGroupDesc {
        .entries = { { .binding = 0, .buffer = frameUbo },
                     { .binding = 5, .buffer = lightsUbo } }
    };
    if (lightClusters.clusterBuffer().id != 0) {
        frameGroupDesc.entries.push_back(
            { .binding = 4,
              .buffer = lightClusters.clusterBuffer(),
              .storage = true });
    }
    frameBindGroup = { device, device.createBindGroup(frameGroupDesc) };

    // Per-instance ShaderLibrary (multi-instance audit, §7 R3): each
    // renderer owns its programs and hot-reload generations. Sharing one
    // library would save recompiles but couple instance lifetimes; the
    // persisted pipeline cache already amortizes the compile cost.
    shaders = std::make_unique<render::ShaderLibrary>(device);

    // The always-on core: meshes + skinned NPCs + key shadows + the
    // tonemap composite. (The mesh/texture residency caches stay
    // SCENE-owned — the editor and streaming share them; the view hands
    // them in per frame.)
    const u32 white = 0xFFFFFFFF;
    whiteTexture = { device, device.createTexture(
        { .width = 1, .height = 1, .format = rhi::TextureFormat::SRGBA8 },
        &white) };
    meshSampler = { device, device.createSampler({}) };
    shaders->load("mesh",
                  { render::kFrameUbo, { "ModelUbo", 1 },
                    render::kLightsUbo },
                  { { "uAlbedo", 0 }, { "uShadowMap", 1 } });
    // Generated buildings over their material arrays (building.frag).
    shaders->load("building",
                  { render::kFrameUbo, { "ModelUbo", 1 },
                    render::kLightsUbo },
                  { { "uMaterial", 0 },
                    { "uShadowMap", 1 },
                    { "uMaterialHeight", 3 },
                    { "uMaterialNormal", 8 },
                    { "uMaterialOrm", 9 } });
    // The depth-only caster variants (sun cascades).
    shaders->load("shadow_mesh",
                  { render::kShadowUbo, { "CasterModelUbo", 4 } });
    shaders->load("shadow_skinned",
                  { render::kShadowUbo, { "CasterModelUbo", 4 } });
    // Placed water surfaces.
    shaders->load("watervolume",
                  { render::kFrameUbo, { "WaterVolumeUbo", 1 } });
    // (No volumetric cumulonimbus pass — cost over look. The cloud MAP
    // keeps the sky alive.)

    // Rain — procedural streaks (no buffers) + the top-down
    // occlusion depth so roofs keep the drops out.
    if (mounted.sky) {
        shaders->load("rain", { render::kFrameUbo },
                      { { "uRainOcclusion", 9 } });
        rainOcclusionTex = { device, device.createTexture(
            { .width = 512,
              .height = 512,
              .format = rhi::TextureFormat::Depth32F,
              .usage = rhi::TextureUsage_Sampled |
                       rhi::TextureUsage_RenderAttachment },
            nullptr) };
        rainSampler = { device, device.createSampler({}) };
        rainOcclusionFb = { device, device.createFramebuffer(
            { .depthAttachment = { .texture = rainOcclusionTex } }) };
        rainOcclusionUbo = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Uniform,
              .size = sizeof(Mat4),
              .dynamic = true },
            nullptr) };
        rainCasterGroup = { device, device.createBindGroup(
            { .entries = { { .binding = 1,
                             .buffer = rainOcclusionUbo } } }) };
        rainReceiverGroup = { device, device.createBindGroup(
            { .entries = { { .binding = 9,
                             .texture = rainOcclusionTex,
                             .sampler = rainSampler } } }) };
    }

    // The key-shadow atlas (2048² = 2x2 perspective tiles, §5 B6).
    keyShadowTex = { device, device.createTexture(
        { .width = 2048,
          .height = 2048,
          .format = rhi::TextureFormat::Depth32F,
          .usage = rhi::TextureUsage_Sampled |
                   rhi::TextureUsage_RenderAttachment },
        nullptr) };
    keyShadowSampler = { device, device.createSampler(
        { .minFilter = rhi::FilterMode::Linear,
          .magFilter = rhi::FilterMode::Linear,
          .compare = rhi::CompareFunc::LessEqual }) };
    keyShadowFb = { device, device.createFramebuffer(
        { .depthAttachment = { .texture = keyShadowTex } }) };
    for (u32 slot = 0; slot < kKeyShadowSlots; ++slot) {
        keyShadowUbos[slot] =
            { device, device.createBuffer({ .usage = rhi::BufferUsage::Uniform,
                                  .size = sizeof(Mat4),
                                  .dynamic = true },
                                nullptr) };
        keyShadowCasterGroups[slot] = { device, device.createBindGroup(
            { .entries = { { .binding = 1,
                             .buffer = keyShadowUbos[slot] } } }) };
    }
    rebuildReceiverGroup(device);

    shaders->load("skinned",
                  { render::kFrameUbo, { "ModelUbo", 1 },
                    render::kLightsUbo },
                  { { "uAlbedo", 0 }, { "uShadowMap", 1 } });
    if (mounted.offscreen) {
        blitSampler = { device, device.createSampler({}) }; // linear, clamp — identity
        shaders->load(kTonemapShader, { render::kFrameUbo },
                      { { "uSceneColor", 0 },
                        { "uBloom", 1 },
                        { "uGodRays", 2 },
                        { "uVolumetric", 3 },
                        { "uMist", 4 },       // ground mist
                        { "uExposure", 5 },   // adaptation tap
                        { "uContact", 6 },    // contact shadows
                        { "uSkyClouds", 7 },  // volumetric clouds
                        { "uSceneDepth", 8 },   // bilateral weights
                        { "uSsao", 9 },
                        { "uScreenGi", 10 } }); // debug viewer only
    }
    if (mounted.sceneCopy) {
        // The depth copy's sampler — Hi-Z, water and postFx read it, so
        // it lives outside the water gate.
        depthSampler = { device, device.createSampler(
            { .minFilter = rhi::FilterMode::Nearest,
              .magFilter = rhi::FilterMode::Nearest }) };
    }

    // The mounted subsystems, in the table's dependency order.
    for (const SystemEntry& system : kSystems) {
        if (system.create && mounted.*(system.mounted)) {
            const core::TimePoint start = core::clockNow();
            system.create(*this, device, jobs);
            // Where a slow load goes (docs/archive/chantiers/CPU-PERF.md).
            const f64 ms = core::secondsSince(start) * 1000.0;
            if (ms >= 20.0) {
                LOG_INFO("Load: renderer {} {:.1f} ms", system.name, ms);
            }
        }
    }
}

void WorldRenderer::destroy(rhi::Device& device) {
    // Every GPU handle here is an rhi::Unique (WatchedPipeline included),
    // so reset() frees it through its device and nothing is destroyed by
    // hand. The resets below are still required: they force the frees to
    // happen NOW, while the device is alive (the Unique lifetime
    // contract), not at the WorldRenderer destructor. Every Unique member
    // must be reset here, in destroyOffscreenTarget() or by its system's
    // destroy step.
    gpuProbe.shutdown(device); // abandon in-flight timestamps
    destroyOffscreenTarget(device);
    blitPipeline.reset();
    blitSampler.reset();
    // Mesh path: per-entry draw state (the residency caches are
    // scene-owned; their dtors free what they own).
    meshDraws.clear();
    meshPipeline.reset();
    meshCasterPipeline.reset();
    skinnedCasterPipeline.reset();
    waterQuads.clear();
    waterMeshSlots.clear();
    waterVolumePipeline.reset();
    rainPipeline.reset();
    rainReceiverGroup.reset();
    rainCasterGroup.reset();
    rainOcclusionUbo.reset();
    rainOcclusionFb.reset();
    rainSampler.reset();
    rainOcclusionTex.reset();
    keyShadowReceiverGroup.reset();
    for (u32 slot = 0; slot < kKeyShadowSlots; ++slot) {
        keyShadowCasterGroups[slot].reset();
        keyShadowUbos[slot].reset();
    }
    keyShadowFb.reset();
    keyShadowSampler.reset();
    keyShadowTex.reset();
    skinnedDraws.clear();
    skinnedPipeline.reset();
    meshSampler.reset();
    whiteTexture.reset();
    // The subsystems in reverse creation order — unconditionally: a
    // system never created frees nothing, and destroy() must not
    // depend on `mounted` (destroy before create is legal).
    for (size_t i = std::size(kSystems); i-- > 0;) {
        if (kSystems[i].destroy) {
            kSystems[i].destroy(*this, device);
        }
    }
    depthSampler.reset();
    shaders.reset(); // destroys the library's shader programs
    frameBindGroup.reset();
    lightsUbo.reset();
    frameUbo.reset();
    sculptDirtyChunks.clear();
    sculptScatterChunks.clear();
}

void WorldRenderer::rebuildReceiverGroup(rhi::Device& device) {
    rhi::BindGroupDesc desc { .entries = { { .binding = 6,
                                             .texture = keyShadowTex,
                                             .sampler = keyShadowSampler } } };
    if (postFx.screenGiTexture().id != 0) {
        desc.entries.push_back({ .binding = 14,
                                 .texture = postFx.screenGiTexture(),
                                 .sampler = blitSampler });
    }
    if (postFx.screenGiTexture().id != 0) {
        // The same texture where unit 14 is taken (tree.frag).
        desc.entries.push_back({ .binding = 3,
                                 .texture = postFx.screenGiTexture(),
                                 .sampler = blitSampler });
    }
    // The inner far ring's horizons for the near terrain (unit 15).
    const render::FarTerrain& inner = farRings[kInnerRing];
    if (inner.horizonTexture().id != 0) {
        desc.entries.push_back({ .binding = 15,
                                 .texture = inner.horizonTexture(),
                                 .sampler = inner.horizonSamplerHandle() });
    }
    receiverHorizonStamp = inner.horizonStamp();
    keyShadowReceiverGroup = { device, device.createBindGroup(desc) };
    screenGiValid = false; // fresh targets hold nothing yet
}

namespace {
u32 scaledExtent(u32 window, f32 scale, bool offscreen) {
    if (!offscreen) {
        return window; // drawn straight into the window
    }
    return glm::max(
        static_cast<u32>(std::lround(static_cast<f32>(window) *
                                     glm::clamp(scale, 0.25f, 1.0f))),
        1u);
}
} // namespace

u32 WorldRenderer::sceneWidth(const engine::FrameContext& frame) const {
    return scaledExtent(frame.width, tuning.renderScale, mounted.offscreen);
}

u32 WorldRenderer::sceneHeight(const engine::FrameContext& frame) const {
    return scaledExtent(frame.height, tuning.renderScale, mounted.offscreen);
}

void WorldRenderer::ensureOffscreenTarget(rhi::Device& device, u32 width,
                                           u32 height, u32 windowWidth,
                                           u32 windowHeight) {
    if (offscreenFb.id() != 0 && offscreenWidth == width &&
        offscreenHeight == height && offscreenWindowWidth == windowWidth &&
        offscreenWindowHeight == windowHeight &&
        appliedReflectionScale == tuning.reflectionScale &&
        appliedSsdmMode == tuning.ssdmMode) {
        return;
    }
    appliedSsdmMode = tuning.ssdmMode;
    destroyOffscreenTarget(device);
    // HDR scene target: the sky/sun palette is linear HDR (sun > 1); the
    // tonemap pass compresses to display range.
    offscreenColor = { device, device.createTexture(
        { .width = width,
          .height = height,
          .format = device.caps().hdrFormats ? rhi::TextureFormat::RGBA16F
                                             : rhi::TextureFormat::RGBA8,
          .filter = rhi::FilterMode::Linear,
          .usage = rhi::TextureUsage_Sampled |
                   rhi::TextureUsage_RenderAttachment },
        nullptr) };
    offscreenDepth = { device, device.createTexture(
        { .width = width,
          .height = height,
          .format = rhi::TextureFormat::Depth32F,
          .usage = rhi::TextureUsage_RenderAttachment },
        nullptr) };
    offscreenFb = { device, device.createFramebuffer(
        { .colorAttachments = { { .texture = offscreenColor } },
          .depthAttachment = { .texture = offscreenDepth } }) };
    if (mounted.sceneCopy) {
        sceneColorCopy = { device, device.createTexture(
            { .width = width,
              .height = height,
              .format = device.caps().hdrFormats ? rhi::TextureFormat::RGBA16F
                                                 : rhi::TextureFormat::RGBA8,
              .filter = rhi::FilterMode::Linear,
              .usage = rhi::TextureUsage_Sampled },
            nullptr) };
        sceneDepthCopy = { device, device.createTexture(
            { .width = width,
              .height = height,
              .format = rhi::TextureFormat::Depth32F,
              .usage = rhi::TextureUsage_Sampled },
            nullptr) };
        if (mounted.water) {
            // The reflection resolution is a knob (docs/RENDERING.md) —
            // 0.5 = half res, 0.25 = quarter res (blurrier mirror).
            const u32 reflectionWidth = glm::max(
                static_cast<u32>(static_cast<f32>(width) *
                                 tuning.reflectionScale),
                1u);
            const u32 reflectionHeight = glm::max(
                static_cast<u32>(static_cast<f32>(height) *
                                 tuning.reflectionScale),
                1u);
            appliedReflectionScale = tuning.reflectionScale;
            reflectionColor = { device, device.createTexture(
                { .width = reflectionWidth,
                  .height = reflectionHeight,
                  .format = device.caps().hdrFormats
                                ? rhi::TextureFormat::RGBA16F
                                : rhi::TextureFormat::RGBA8,
                  .filter = rhi::FilterMode::Linear,
                  .usage = rhi::TextureUsage_Sampled |
                           rhi::TextureUsage_RenderAttachment },
                nullptr) };
            reflectionDepth = { device, device.createTexture(
                { .width = reflectionWidth,
                  .height = reflectionHeight,
                  .format = rhi::TextureFormat::Depth32F,
                  .usage = rhi::TextureUsage_RenderAttachment },
                nullptr) };
            reflectionFb = { device, device.createFramebuffer(
                { .colorAttachments = { { .texture = reflectionColor } },
                  .depthAttachment = { .texture = reflectionDepth } }) };
        }
    }

    if (mounted.postFx) {
        temporalAa.resize(device, width, height, windowWidth, windowHeight,
                          offscreenDepth, sceneDepthCopy,
                          localExposure.grid());
        localExposure.bindScene(device, temporalAa.composedTexture());
        postFx.resize(device, width, height, offscreenColor, sceneColorCopy,
                      sceneDepthCopy);
        rebuildReceiverGroup(device);
    }

    // After postFx.resize: the water shader reprojects the sky-cloud
    // display buffer into the mirror, so the group must reference the
    // freshly (re)created texture.
    if (mounted.water && reflectionColor.id() != 0) {
        rhi::BindGroupDesc desc { .entries = {
            { .binding = 0,
              .texture = sceneColorCopy,
              .sampler = blitSampler },
            { .binding = 1,
              .texture = sceneDepthCopy,
              .sampler = depthSampler },
            { .binding = 2,
              .texture = reflectionColor,
              .sampler = blitSampler } } };
        if (postFx.skyCloudsTexture().id != 0) {
            desc.entries.push_back({ .binding = 4,
                                     .texture = postFx.skyCloudsTexture(),
                                     .sampler = blitSampler });
        }
        waterSceneBindGroup = { device, device.createBindGroup(desc) };
    }
    // The SSDM chain follows the scene target (its targets at the mode's
    // resolution, its groups over the fresh scene copies).
    ssdm.resize(device, tuning.ssdmMode, width, height, sceneColorCopy,
                sceneDepthCopy, blitSampler);
    // Tonemap inputs: scene + bloom + god rays (black 1x1 fallbacks are not
    // needed on the 4.6 path — postFx is always ready when we get here).
    // One group per adaptation ping-pong side (binding 5).
    for (u32 side = 0; side < 2; ++side) {
        blitBindGroups[side] = { device, device.createBindGroup(
            { .entries =
                  postFx.ready()
                      ? vector<rhi::BindGroupEntry> {
                            { .binding = 0,
                              .texture = offscreenColor,
                              .sampler = blitSampler },
                            { .binding = 1,
                              .texture = postFx.bloomTexture(),
                              .sampler = blitSampler },
                            { .binding = 2,
                              .texture = postFx.godRayTexture(),
                              .sampler = blitSampler },
                            { .binding = 3,
                              .texture = postFx.volumetricTexture(),
                              .sampler = blitSampler },
                            { .binding = 4,
                              .texture = postFx.mistTexture(),
                              .sampler = blitSampler },
                            { .binding = 5,
                              .texture = postFx.exposureTexture(side),
                              .sampler = blitSampler },
                            { .binding = 6,
                              .texture = postFx.contactTexture(),
                              .sampler = blitSampler },
                            { .binding = 7,
                              .texture = postFx.skyCloudsTexture(),
                              .sampler = blitSampler },
                            { .binding = 8,
                              .texture = sceneDepthCopy,
                              .sampler = blitSampler },
                            { .binding = 9,
                              .texture = postFx.ssaoTexture(),
                              .sampler = blitSampler },
                            { .binding = 10,
                              .texture = postFx.screenGiTexture(),
                              .sampler = blitSampler } }
                      : vector<rhi::BindGroupEntry> {
                            { .binding = 0,
                              .texture = offscreenColor,
                              .sampler = blitSampler } } }) };
    }
    frameCapture.bindTargets(device, offscreenColor,
                             postFx.skyCloudsTexture(),
                             { temporalAa.result(0), temporalAa.result(1) },
                             localExposure.grid(),
                             blitSampler);
    offscreenWidth = width;
    offscreenHeight = height;
    offscreenWindowWidth = windowWidth;
    offscreenWindowHeight = windowHeight;
    LOG_INFO("Offscreen scene target: {}x{}", width, height);
}

void WorldRenderer::destroyOffscreenTarget(rhi::Device& device) {
    (void)device; // the Unique wrappers free through their device
    if (offscreenFb.id() == 0) {
        return;
    }
    waterSceneBindGroup.reset();
    temporalAa.releaseTargets();
    reflectionFb.reset();
    reflectionDepth.reset();
    reflectionColor.reset();
    ssdm.destroyTargets(device);
    sceneDepthCopy.reset();
    sceneColorCopy.reset();
    blitBindGroups[0].reset();
    blitBindGroups[1].reset();
    offscreenFb.reset();
    offscreenDepth.reset();
    offscreenColor.reset();
    offscreenWidth = 0;
    offscreenHeight = 0;
}

// --- Per-object uniforms --------------------------------------------------------

// Every moving matrix of the frame, before any pass that reads it. Written
// inside a pass, an update goes straight to memory the frame in flight may
// still be reading (rhi::Device::updateBuffer): characters and held weapons
// were then drawn where the NEXT frame has them, under this frame's camera.
// Here the copies are ordered with the frame, and the shadow passes see the
// same poses as the lit one.
void WorldRenderer::uploadInstances(engine::FrameContext& frame,
                                    const render::RenderSnapshot& snapshot,
                                    const render::Camera3D& camera) {
    const auto place = [depth = camera.proj(1.0f)[3][2]](
                           ModelUniforms& uniforms, const auto& instance) {
        uniforms.model = instance.transform;
        if (instance.fromEye) {
            uniforms.eyeModel = instance.eyeTransform;
            uniforms.info2.y = depth;
        }
    };
    const auto uniformBuffer = [&](const ModelUniforms& initial) {
        return rhi::UniqueBuffer { frame.device, frame.device.createBuffer(
            { .usage = rhi::BufferUsage::Uniform,
              .size = sizeof(ModelUniforms),
              .dynamic = true },
            &initial) };
    };
    if (meshDraws.size() < snapshot.meshes.size()) {
        meshDraws.resize(snapshot.meshes.size());
    }
    const bool buildingPath = buildingMaterials.ready();
    const bool dungeonPath = dungeonMaterials.ready();
    for (size_t i = 0; i < snapshot.meshes.size(); ++i) {
        const render::RenderSnapshot::MeshInstance& instance =
            snapshot.meshes[i];
        ModelUniforms uniforms;
        place(uniforms, instance);
        uniforms.tint = instance.tint;
        uniforms.info.x = instance.emissive;
        if ((instance.dungeon && dungeonPath) ||
            (instance.building && buildingPath)) {
            // y: project the materials from world space (a surface cut
            // into one mesh per cell runs unbroken across them); z:
            // meters per tile, 0 = the library's own.
            uniforms.info.y = instance.worldProjected ? 1.0f : 0.0f;
            uniforms.info.z = instance.surfaceTile;
        } else {
            uniforms.info2.x = instance.metal ? 1.0f : 0.0f;
        }
        MeshDraw& draw = meshDraws[i];
        draw.motion.follow(instance.model, instance.fromEye,
                           instance.fromEye ? instance.eyeTransform
                                            : instance.transform);
        if (draw.ubo.id() == 0) {
            draw.ubo = uniformBuffer(uniforms);
        } else if (draw.written != uniforms) {
            frame.device.updateBuffer(draw.ubo, &uniforms, sizeof(uniforms),
                                      0);
        } else {
            continue; // most of the world stands still
        }
        draw.written = uniforms;
    }

    for (SkinnedDraw& draw : skinnedDraws) {
        draw.seen = false;
    }
    for (const render::RenderSnapshot::SkinnedInstance& instance :
         snapshot.skinned) {
        SkinnedDraw* slot = nullptr;
        for (SkinnedDraw& draw : skinnedDraws) {
            if (draw.entityId == instance.entityId) {
                slot = &draw;
                break;
            }
        }
        if (!slot) {
            skinnedDraws.push_back({ instance.entityId });
            slot = &skinnedDraws.back();
        }
        slot->seen = true;
        ModelUniforms uniforms;
        place(uniforms, instance);
        uniforms.tint = instance.tint;
        slot->motion.follow({}, instance.fromEye,
                            instance.fromEye ? instance.eyeTransform
                                             : instance.transform);
        slot->motion.moves = true; // a body is never quite still
        const u64 paletteBytes = instance.palette.size() * sizeof(Mat4);
        if (slot->previousPaletteSsbo.id() == 0) {
            slot->previousPaletteSsbo = { frame.device,
                                          frame.device.createBuffer(
                { .usage = rhi::BufferUsage::Storage,
                  .size = paletteBytes,
                  .dynamic = true },
                instance.palette.data()) };
        } else {
            frame.device.updateBuffer(slot->previousPaletteSsbo,
                                      slot->palette.data(), paletteBytes, 0);
        }
        slot->palette = instance.palette;
        if (slot->paletteSsbo.id() == 0) {
            slot->paletteSsbo = { frame.device, frame.device.createBuffer(
                { .usage = rhi::BufferUsage::Storage,
                  .size = paletteBytes,
                  .dynamic = true },
                instance.palette.data()) };
            slot->modelUbo = uniformBuffer(uniforms);
        } else {
            frame.device.updateBuffer(slot->modelUbo, &uniforms,
                                      sizeof(uniforms), 0);
            frame.device.updateBuffer(slot->paletteSsbo,
                                      instance.palette.data(), paletteBytes,
                                      0);
        }
        if (slot->parts.size() < instance.parts.size()) {
            slot->parts.resize(instance.parts.size());
        }
        for (size_t p = 0; p < instance.parts.size(); ++p) {
            const render::RenderSnapshot::SkinnedPart& part =
                instance.parts[p];
            ModelUniforms partUniforms;
            place(partUniforms, instance);
            partUniforms.tint = part.tint;
            partUniforms.info.y = part.tintByAlpha ? 1.0f : 0.0f;
            partUniforms.info.z = part.alphaCutout;
            partUniforms.info.w = part.twoSided ? 1.0f : 0.0f;
            partUniforms.info2.x = static_cast<f32>(part.material);
            SkinnedDraw::Part& state = slot->parts[p];
            if (state.ubo.id() == 0) {
                state.ubo = uniformBuffer(partUniforms);
            } else if (state.written != partUniforms) {
                frame.device.updateBuffer(state.ubo, &partUniforms,
                                          sizeof(partUniforms), 0);
            }
            state.written = partUniforms;
        }
    }
    // Sweep draws whose NPC was pruned (cell unload / death cleanup).
    std::erase_if(skinnedDraws,
                  [](const SkinnedDraw& draw) { return !draw.seen; });
}

void WorldRenderer::drawSceneMeshes(engine::FrameContext& frame,
                                        const render::RenderSnapshot& snapshot,
                                        const RenderView& view,
                                        const render::Frustum* cull) {
    if (snapshot.meshes.empty()) {
        return;
    }
    meshPipeline.ensure(frame.device, *shaders, [&] {
        return frame.device.createPipeline(
            { .shader = shaders->get("mesh"),
              .vertexBuffers = { render::meshVertexLayout() },
              .depth = render::kDepthOpaque,
              .cull = rhi::CullMode::Back });
    });
    // meshDraws is indexed by SNAPSHOT POSITION, by the upload and the
    // caster passes earlier this frame too: any reorder/filter of
    // snapshot.meshes in between would silently draw one mesh with
    // another's matrix.
    ENGINE_ASSERT(casterMeshesData == nullptr ||
                  casterMeshesData == snapshot.meshes.data());
    casterMeshesData = nullptr;
    // Generated buildings take their own shader when its material
    // arrays are resident; the plain mesh path otherwise.
    const bool buildingPath = buildingMaterials.ready();
    const bool dungeonPath = dungeonMaterials.ready();
    bool anyBuilding = false;
    bool anyDungeon = false;
    frame.cmd.setPipeline(meshPipeline);
    frame.cmd.setBindGroup(0, frameBindGroup);
    frame.cmd.setBindGroup(2, shadows.receiverBindGroup());
    for (u32 i = 0; i < snapshot.meshes.size(); ++i) {
        const render::RenderSnapshot::MeshInstance& instance =
            snapshot.meshes[i];
        if (instance.dungeon && dungeonPath) {
            anyDungeon = true;
            continue; // the layered passes below
        }
        if (instance.building && buildingPath) {
            anyBuilding = true;
            continue;
        }
        const render::MeshCache::Gpu& mesh =
            view.meshCache->resolve(instance.model);
        if (!instanceVisible(cull, instance.transform,
                             view.meshCache->cpuMesh(instance.model))) {
            continue;
        }

        // Material fields resolved at extract, uploaded by uploadInstances;
        // only the TEXTURE residency lookup stays draw-side (it is a GPU
        // cache).
        rhi::TextureHandle albedo = whiteTexture;
        if (instance.albedoTexture.isValid()) {
            const rhi::TextureHandle resolved =
                view.materialTextures->resolve(instance.albedoTexture);
            if (resolved.id != 0) {
                albedo = resolved;
            }
        }

        MeshDraw& draw = meshDraws[i];
        if (draw.group.id() == 0 || draw.boundTexture.id != albedo.id ||
            draw.material != instance.material) {
            // The assignment frees the previous group.
            draw.group = { frame.device, frame.device.createBindGroup(
                { .entries = { { .binding = 1, .buffer = draw.ubo },
                               { .binding = 0,
                                 .texture = albedo,
                                 .sampler = meshSampler } } }) };
            draw.boundTexture = albedo;
            draw.material = instance.material;
        }
        frame.cmd.setBindGroup(1, draw.group);
        frame.cmd.setVertexBuffer(0, mesh.vertices);
        frame.cmd.setIndexBuffer(mesh.indices, rhi::IndexFormat::U32);
        frame.cmd.drawIndexed(mesh.indexCount);
    }
    if (!anyBuilding && !anyDungeon) {
        return;
    }
    buildingPipeline.ensure(frame.device, *shaders, [&] {
        return frame.device.createPipeline(
            { .shader = shaders->get("building"),
              .vertexBuffers = { render::meshVertexLayout() },
              .depth = render::kDepthOpaque,
              .cull = rhi::CullMode::Back });
    });
    frame.cmd.setPipeline(buildingPipeline);
    frame.cmd.setBindGroup(0, frameBindGroup);
    frame.cmd.setBindGroup(2, shadows.receiverBindGroup());
    // One pass per material library: buildings, then dungeon rock.
    const auto drawLayered = [&](const render::BuildingMaterials& library,
                                 bool dungeon) {
        frame.cmd.setBindGroup(11, library.bindGroup());
        for (u32 i = 0; i < snapshot.meshes.size(); ++i) {
            const render::RenderSnapshot::MeshInstance& instance =
                snapshot.meshes[i];
            if (dungeon ? !instance.dungeon
                        : (!instance.building || instance.dungeon)) {
                continue;
            }
            const render::MeshCache::Gpu& mesh =
                view.meshCache->resolve(instance.model);
            if (!instanceVisible(cull, instance.transform,
                                 view.meshCache->cpuMesh(instance.model))) {
                continue;
            }
            MeshDraw& draw = meshDraws[i];
            if (draw.plainGroup.id() == 0) {
                draw.plainGroup = { frame.device,
                                    frame.device.createBindGroup(
                    { .entries = { { .binding = 1, .buffer = draw.ubo } } }) };
            }
            frame.cmd.setBindGroup(1, draw.plainGroup);
            frame.cmd.setVertexBuffer(0, mesh.vertices);
            frame.cmd.setIndexBuffer(mesh.indices, rhi::IndexFormat::U32);
            frame.cmd.drawIndexed(mesh.indexCount);
        }
    };
    if (anyBuilding) {
        drawLayered(buildingMaterials, false);
    }
    if (anyDungeon) {
        drawLayered(dungeonMaterials, true);
    }
}

// --- First-person player -----------------------------------------------------

void WorldRenderer::drawSkinned(engine::FrameContext& frame,
                                    const render::RenderSnapshot& snapshot,
                                    const RenderView& view) {
    if (snapshot.skinned.empty()) {
        return;
    }
    ensureSkinnedPipeline(frame.device);
    bool any = false;
    bool twoSidedBound = false; // which of the two pipelines is set
    for (const render::RenderSnapshot::SkinnedInstance& instance :
         snapshot.skinned) {
        SkinnedDraw* slot = nullptr;
        for (SkinnedDraw& draw : skinnedDraws) {
            if (draw.entityId == instance.entityId) {
                slot = &draw;
                break;
            }
        }
        if (!slot) {
            continue; // uploadInstances makes one of each
        }
        if (slot->group.id() == 0) {
            slot->group = { frame.device, frame.device.createBindGroup(
                { .entries = { { .binding = 1, .buffer = slot->modelUbo },
                               { .binding = 0,
                                 .texture = whiteTexture,
                                 .sampler = meshSampler },
                               { .binding = 2,
                                 .buffer = slot->paletteSsbo,
                                 .storage = true } } }) };
        }
        if (!any || twoSidedBound) {
            frame.cmd.setPipeline(skinnedPipeline);
            frame.cmd.setBindGroup(0, frameBindGroup);
            frame.cmd.setBindGroup(2, shadows.receiverBindGroup());
            any = true;
            twoSidedBound = false;
        }
        frame.cmd.setVertexBuffer(0, instance.vertices);
        frame.cmd.setIndexBuffer(instance.indices, rhi::IndexFormat::U32);
        if (instance.parts.empty()) {
            frame.cmd.setBindGroup(1, slot->group);
            frame.cmd.drawIndexed(instance.indexCount);
            continue;
        }
        for (size_t p = 0; p < instance.parts.size(); ++p) {
            const render::RenderSnapshot::SkinnedPart& part =
                instance.parts[p];
            SkinnedDraw::Part& state = slot->parts[p];
            rhi::TextureHandle albedo = whiteTexture;
            if (part.albedoTexture.isValid() && view.materialTextures) {
                const rhi::TextureHandle resolved =
                    view.materialTextures->resolve(part.albedoTexture);
                if (resolved.id != 0) {
                    albedo = resolved;
                }
            }
            // The albedo arrives late (async residency): rebind when the
            // placeholder gives way to the texture.
            if (state.group.id() == 0 || state.boundTexture.id != albedo.id) {
                state.group = { frame.device, frame.device.createBindGroup(
                    { .entries = { { .binding = 1, .buffer = state.ubo },
                                   { .binding = 0,
                                     .texture = albedo,
                                     .sampler = meshSampler },
                                   { .binding = 2,
                                     .buffer = slot->paletteSsbo,
                                     .storage = true } } }) };
                state.boundTexture = albedo;
            }
            if (part.twoSided != twoSidedBound) {
                frame.cmd.setPipeline(part.twoSided ? skinnedTwoSidedPipeline
                                                    : skinnedPipeline);
                frame.cmd.setBindGroup(0, frameBindGroup);
                frame.cmd.setBindGroup(2, shadows.receiverBindGroup());
                frame.cmd.setVertexBuffer(0, instance.vertices);
                frame.cmd.setIndexBuffer(instance.indices,
                                         rhi::IndexFormat::U32);
                twoSidedBound = part.twoSided;
            }
            frame.cmd.setBindGroup(1, state.group);
            frame.cmd.drawIndexed(part.indexCount, 1, part.firstIndex);
        }
    }
}

namespace {
rhi::VertexBufferLayout skinnedVertexLayout() {
    using Vertex = render::SkinnedVertex;
    using rhi::VertexFormat;
    return { .stride = sizeof(Vertex),
             .attributes = {
                 { 0, VertexFormat::F32x3, offsetof(Vertex, position) },
                 { 1, VertexFormat::F32x3, offsetof(Vertex, normal) },
                 { 2, VertexFormat::F32x2, offsetof(Vertex, uv) },
                 { 3, VertexFormat::F32x3, offsetof(Vertex, color) },
                 { 4, VertexFormat::F32x4, offsetof(Vertex, joints) },
                 { 5, VertexFormat::F32x4, offsetof(Vertex, weights) } } };
}
} // namespace

void WorldRenderer::ensureSkinnedPipeline(rhi::Device& device) {
    const auto make = [&](rhi::CullMode cull) {
        return device.createPipeline(
            { .shader = shaders->get("skinned"),
              .vertexBuffers = { skinnedVertexLayout() },
              .depth = render::kDepthOpaque,
              .cull = cull });
    };
    skinnedPipeline.ensure(device, *shaders,
                           [&] { return make(rhi::CullMode::Back); });
    skinnedTwoSidedPipeline.ensure(device, *shaders,
                                   [&] { return make(rhi::CullMode::None); });
}

f32 WorldRenderer::effectiveWaterSurfaceY(
    const render::RenderSnapshot& snapshot, const RenderView& view) const {
    // The water surface the CAMERA sits under, if any — sea
    // level outdoors, a volume's top when inside one (any worldspace),
    // "dry" otherwise. Feeds the tonemap submersion.
    f32 surface = view.interiorMode ? -1.0e6f : terrain.params.seaLevel;
    const Vec3 eye = view.camera.position;
    // Local lakes/rivers count too: without this, diving under an
    // altitude lake showed no submersion tint at all. R3: the unified
    // query — the sim's dryness is authoritative inside its rect, so a
    // gallery under a baked water claim no longer tints the screen.
    if (!view.interiorMode) {
        const bool simLive = water.simIsValid() && !water.simIsSettling();
        const render::terrain::WaterQuery query {
            simLive ? water.simSnapshot().get() : nullptr,
            water.currentBodies(),
            terrain.params.seaLevel,
        };
        const auto local = render::terrain::waterSurfaceQuery(
            query, eye.x, eye.z, eye.y);
        if (local) {
            surface = glm::max(surface, *local);
        }
    }
    for (const render::WaterVolumeInstance& volume : snapshot.waterVolumes) {
        const Vec3 d = eye - volume.position;
        if (std::abs(d.x) <= volume.halfExtents.x &&
            std::abs(d.z) <= volume.halfExtents.z && d.y >= 0.0f &&
            d.y <= volume.halfExtents.y * 2.0f) {
            surface = glm::max(surface,
                               volume.position.y + volume.halfExtents.y * 2.0f);
        }
    }
    return surface;
}

void WorldRenderer::drawWaterVolumes(
    engine::FrameContext& frame, const render::RenderSnapshot& snapshot) {
    waterVolumePipeline.ensure(frame.device, *shaders, [&] {
        return frame.device.createPipeline(
            { .shader = shaders->get("watervolume"),
              .vertexBuffers =
                  { { .stride = 3 * sizeof(f32),
                      .attributes = { { .location = 0,
                                        .format = rhi::VertexFormat::F32x3,
                                        .offset = 0 } } } },
              .blend = rhi::BlendMode::Alpha,
              .depth = render::kDepthReadOnly,
              .cull = rhi::CullMode::None });
    });
    for (WaterQuad& quad : waterQuads) {
        quad.seen = false;
    }
    for (WaterMeshSlot& slot : waterMeshSlots) {
        slot.seen = false;
    }
    bool any = false;
    const auto bindPipeline = [&] {
        if (!any) {
            frame.cmd.setPipeline(waterVolumePipeline);
            frame.cmd.setBindGroup(0, frameBindGroup);
            any = true;
        }
    };
    // The per-draw UBO: tint + chop, then the mesh flag (a transient
    // body shades with its geometric normal, a quad with the flat one).
    struct VolumeUbo {
        Vec4 tint;
        Vec4 meshInfo;
    };
    for (const render::WaterVolumeInstance& volume : snapshot.waterVolumes) {
        WaterQuad* slot = nullptr;
        for (WaterQuad& quad : waterQuads) {
            if (quad.entityId == volume.entityId) {
                slot = &quad;
                break;
            }
        }
        if (!slot) {
            waterQuads.push_back({ volume.entityId });
            slot = &waterQuads.back();
        }
        slot->seen = true;
        if (slot->vertices.id() == 0) {
            // The box TOP face, two triangles in world space.
            const Vec3 c = volume.position +
                           Vec3 { 0.0f, volume.halfExtents.y * 2.0f, 0.0f };
            const f32 hx = volume.halfExtents.x;
            const f32 hz = volume.halfExtents.z;
            const f32 verts[18] = {
                c.x - hx, c.y, c.z - hz, c.x + hx, c.y, c.z - hz,
                c.x + hx, c.y, c.z + hz, c.x - hx, c.y, c.z - hz,
                c.x + hx, c.y, c.z + hz, c.x - hx, c.y, c.z + hz,
            };
            slot->vertices = { frame.device, frame.device.createBuffer(
                { .usage = rhi::BufferUsage::Vertex, .size = sizeof(verts) },
                verts) };
            slot->ubo = { frame.device, frame.device.createBuffer(
                { .usage = rhi::BufferUsage::Uniform,
                  .size = sizeof(VolumeUbo),
                  .dynamic = true },
                nullptr) };
            slot->group = { frame.device, frame.device.createBindGroup(
                { .entries = { { .binding = 1, .buffer = slot->ubo } } }) };
            const VolumeUbo ubo { Vec4 { volume.tint, volume.chop },
                                  Vec4 { 0.0f } };
            frame.device.updateBuffer(slot->ubo, &ubo, sizeof(ubo), 0);
        }
        bindPipeline();
        frame.cmd.setBindGroup(1, slot->group);
        frame.cmd.setVertexBuffer(0, slot->vertices);
        frame.cmd.draw(6);
    }
    for (auto it = waterQuads.begin(); it != waterQuads.end();) {
        if (!it->seen) {
            it = waterQuads.erase(it); // Unique members self-free
        } else {
            ++it;
        }
    }
    for (const render::RenderSnapshot::WaterMeshInstance& mesh :
         snapshot.waterMeshes) {
        if (mesh.triangles.size() < 3) {
            continue;
        }
        WaterMeshSlot* slot = nullptr;
        for (WaterMeshSlot& candidate : waterMeshSlots) {
            if (candidate.id == mesh.id) {
                slot = &candidate;
                break;
            }
        }
        if (!slot) {
            waterMeshSlots.push_back({ mesh.id });
            slot = &waterMeshSlots.back();
        }
        slot->seen = true;
        const u64 bytes = mesh.triangles.size() * sizeof(Vec3);
        if (slot->vertices.id() == 0 || slot->capacityBytes < bytes) {
            // Grow geometrically: a jet's segment count is stable, a
            // blob's too — this fires once or twice per gesture.
            slot->capacityBytes = glm::max(bytes * 2, u64 { 4096 });
            slot->vertices = { frame.device, frame.device.createBuffer(
                { .usage = rhi::BufferUsage::Vertex,
                  .size = slot->capacityBytes,
                  .dynamic = true },
                nullptr) };
        }
        frame.device.updateBuffer(slot->vertices, mesh.triangles.data(),
                                  bytes, 0);
        slot->vertexCount = static_cast<u32>(mesh.triangles.size());
        if (slot->ubo.id() == 0) {
            slot->ubo = { frame.device, frame.device.createBuffer(
                { .usage = rhi::BufferUsage::Uniform,
                  .size = sizeof(VolumeUbo),
                  .dynamic = true },
                nullptr) };
            slot->group = { frame.device, frame.device.createBindGroup(
                { .entries = { { .binding = 1, .buffer = slot->ubo } } }) };
        }
        const VolumeUbo ubo { Vec4 { mesh.tint, mesh.chop },
                              Vec4 { 1.0f, 0.0f, 0.0f, 0.0f } };
        frame.device.updateBuffer(slot->ubo, &ubo, sizeof(ubo), 0);
        bindPipeline();
        frame.cmd.setBindGroup(1, slot->group);
        frame.cmd.setVertexBuffer(0, slot->vertices);
        frame.cmd.draw(slot->vertexCount);
    }
    for (auto it = waterMeshSlots.begin(); it != waterMeshSlots.end();) {
        if (!it->seen) {
            it = waterMeshSlots.erase(it);
        } else {
            ++it;
        }
    }
}

void WorldRenderer::ensureCasterPipelines(rhi::Device& device) {
    // Position-only attributes over the FULL vertex strides (same buffers
    // as the lit pass); depth state mirrors terrain/vegetation casters.
    meshCasterPipeline.ensure(device, *shaders, [&] {
        return device.createPipeline(
            { .shader = shaders->get("shadow_mesh"),
              .vertexBuffers = { render::meshVertexPositionLayout() },
              .depth = render::kDepthCaster,
              .cull = rhi::CullMode::Back });
    });
    skinnedCasterPipeline.ensure(device, *shaders, [&] {
        return device.createPipeline(
            { .shader = shaders->get("shadow_skinned"),
              .vertexBuffers =
                  { { .stride = sizeof(render::SkinnedVertex),
                      .attributes =
                          { { .location = 0,
                              .format = rhi::VertexFormat::F32x3,
                              .offset =
                                  offsetof(render::SkinnedVertex, position) },
                            { .location = 4,
                              .format = rhi::VertexFormat::F32x4,
                              .offset = offsetof(render::SkinnedVertex, joints) },
                            { .location = 5,
                              .format = rhi::VertexFormat::F32x4,
                              .offset =
                                  offsetof(render::SkinnedVertex, weights) } } } },
              .depth = render::kDepthCaster,
              .cull = rhi::CullMode::Back });
    });
}

void WorldRenderer::drawShadowCasters(
    engine::FrameContext& frame, const render::RenderSnapshot& snapshot,
    const RenderView& view, u32 cascade, const render::Frustum* cull) {
    drawCastersInto(frame, snapshot, view, shadows.casterBindGroup(cascade),
                    cull);
}

void WorldRenderer::drawCastersInto(engine::FrameContext& frame,
                                        const render::RenderSnapshot& snapshot,
                                        const RenderView& view,
                                        rhi::BindGroupHandle casterGroup,
                                        const render::Frustum* cull) {
    ensureCasterPipelines(frame.device);

    // Scene meshes: the per-draw UBO is the lit pass's, filled for the whole
    // frame by uploadInstances (casters read only its matrix). It is found
    // by SNAPSHOT POSITION: both passes must see the same meshes at the same
    // indices — stamped here, asserted by the lit pass.
    if (!snapshot.meshes.empty()) {
        casterMeshesData = snapshot.meshes.data();
        frame.cmd.setPipeline(meshCasterPipeline);
        frame.cmd.setBindGroup(1, casterGroup);
        for (u32 i = 0; i < snapshot.meshes.size(); ++i) {
            const render::RenderSnapshot::MeshInstance& instance =
                snapshot.meshes[i];
            const render::MeshCache::Gpu& mesh =
                view.meshCache->resolve(instance.model);
            MeshDraw& draw = meshDraws[i];
            if (!instanceVisible(cull, instance.transform,
                                 view.meshCache->cpuMesh(instance.model))) {
                continue;
            }
            if (draw.casterGroup.id() == 0) {
                draw.casterGroup = { frame.device, frame.device.createBindGroup(
                    { .entries = { { .binding = 4, .buffer = draw.ubo } } }) };
            }
            frame.cmd.setBindGroup(2, draw.casterGroup);
            frame.cmd.setVertexBuffer(0, mesh.vertices);
            frame.cmd.setIndexBuffer(mesh.indices, rhi::IndexFormat::U32);
            frame.cmd.drawIndexed(mesh.indexCount);
        }
    }

    // Skinned characters, from the snapshot and this frame's pose.
    if (!snapshot.skinned.empty()) {
        frame.cmd.setPipeline(skinnedCasterPipeline);
        frame.cmd.setBindGroup(1, casterGroup);
        for (const render::RenderSnapshot::SkinnedInstance& instance :
             snapshot.skinned) {
            if (cull &&
                !cull->intersectsSphere(
                    Vec3 { instance.transform[3] } +
                        Vec3 { 0.0f, 1.0f, 0.0f },
                    kSkinnedCasterRadius)) {
                continue;
            }
            SkinnedDraw* slot = nullptr;
            for (SkinnedDraw& draw : skinnedDraws) {
                if (draw.entityId == instance.entityId) {
                    slot = &draw;
                    break;
                }
            }
            if (!slot || slot->modelUbo.id() == 0) {
                continue;
            }
            if (slot->casterGroup.id() == 0) {
                slot->casterGroup = { frame.device, frame.device.createBindGroup(
                    { .entries = { { .binding = 4,
                                     .buffer = slot->modelUbo },
                                   { .binding = 2,
                                     .buffer = slot->paletteSsbo,
                                     .storage = true } } }) };
            }
            frame.cmd.setBindGroup(2, slot->casterGroup);
            frame.cmd.setVertexBuffer(0, instance.vertices);
            frame.cmd.setIndexBuffer(instance.indices, rhi::IndexFormat::U32);
            frame.cmd.drawIndexed(instance.indexCount);
        }
    }
}

void WorldRenderer::recordPostFx(engine::FrameContext& frame, const RenderView& view,
                               const render::FrameUniforms& frameData,
                               bool useOffscreen) {
    // Bloom pyramid + god rays + volumetric shafts, composed by the tonemap.
    if (mounted.postFx && useOffscreen) {
        core::FrameProbe::Scope probe { *view.probe, "postfx" };
        // Volumetric sky clouds FIRST: the god-ray march inside
        // postFx.render composites them (transmittance carves the rays).
        {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "skyclouds" };
            // One-shot noise bake on the FIRST frame (not the first
            // cloudy one): a weather change must never pay it mid-play.
            noiseVolume.bakeIfNeeded(frame.cmd);
            if (frameData.cloudVolInfo.x > 0.5f) {
                postFx.renderSkyClouds(frame.device, frame.cmd, frameData,
                                       frameBindGroup,
                                       noiseVolume.bindGroup(),
                                       sky.cloudMapBindGroup());
            } else {
                postFx.clearSkyClouds(frame.cmd);
            }
        }
        postFx.render(frame.device, frame.cmd, frameData, frameBindGroup,
                      shadows.receiverBindGroup(),
                      radianceCascades.applyGroup(),
                      view.atmos.godRayIntensity > 0.003f, &gpuProbe,
                      sky.cloudMapBindGroup());
        // SSDM scatter: fresh color copy (the pre-water one was
        // consumed), then the chain resolves back into the offscreen
        // target.
        if (tuning.ssdmMode != render::SsdmChain::kOff && useOffscreen &&
            mounted.sceneCopy && ssdm.ready() &&
            sceneColorCopy.id() != 0) {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "ssdm" };
            frame.cmd.copyTexture(offscreenColor, sceneColorCopy);
            ssdm.record(frame.device, frame.cmd, *shaders, tuning.ssdmMode,
                        offscreenFb, frameBindGroup, &gpuProbe);
        }
        // Contact shadows (the texture is the toggle — white = off).
        {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "contact" };
            if (tuning.contactShadows && !view.interiorMode) {
                postFx.renderContactShadows(frame.cmd, frameBindGroup,
                                            shadows.receiverBindGroup());
            } else {
                postFx.clearContactShadows(frame.cmd);
            }
        }
        // SSAO (same texture-is-the-toggle contract; sun-independent,
        // so interiors keep it).
        {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "ssao" };
            if (tuning.ssao) {
                postFx.renderSsao(frame.cmd, frameBindGroup);
            } else {
                postFx.clearSsao(frame.cmd);
            }
        }
        // Screen-space occlusion + bounce, for NEXT frame's surfaces
        // (they find it through this frame's view-projection).
        {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "screenGi" };
            if (tuning.screenGi) {
                postFx.renderScreenGi(frame.cmd, frameBindGroup);
                screenGiViewProj = frameData.viewProj;
                screenGiValid = true;
            } else {
                if (screenGiValid) {
                    postFx.clearScreenGi(frame.cmd);
                }
                screenGiValid = false;
            }
        }
        // Ground mist (the texture is the toggle — neutral = off;
        // frameData.mistInfo.x already folds the composer's gates).
        {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device, "mist" };
            if (frameData.mistInfo.x > 0.0f && mistMap.ready()) {
                postFx.renderMist(frame.device, frame.cmd, frameData,
                                  frameBindGroup,
                                  shadows.receiverBindGroup(),
                                  radianceCascades.applyGroup(),
                                  sky.cloudMapBindGroup(),
                                  mistMap.bindGroup(),
                                  noiseVolume.bindGroup());
            } else {
                postFx.clearMist(frame.cmd);
            }
        }
        // Auto exposure: measure + adapt, before the tonemap taps it.
        if (tuning.autoExposure) {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "autoExpo" };
            postFx.renderAutoExposure(frame.device, frame.cmd,
                                      frameBindGroup);
        }
    }
}

void WorldRenderer::recordCopyHizWater(engine::FrameContext& frame,
                                     const RenderView& view,
                                     const Mat4& viewProj, bool useOffscreen) {
    const render::Camera3D& camera = view.camera;
    // Snapshot the opaque scene (sampling a bound attachment is UB): the
    // SSAO pass reads the depth copy EVERY frame — interiors included
    // (skipping it left the previous exterior's AO ghosting over the
    // room). Water composition and Hi-Z occlusion stay exterior-only.
    if (useOffscreen && mounted.sceneCopy && sceneColorCopy.id() != 0) {
        core::FrameProbe::Scope probe { *view.probe, "copyHizWater" };
        render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                      "copyHizWater" };
        frame.cmd.copyTexture(offscreenColor, sceneColorCopy);
        frame.cmd.copyTexture(offscreenDepth, sceneDepthCopy);

        // GPU Hi-Z occlusion: pyramid from this frame's depth
        // snapshot + cull dispatch; the NEXT frame consumes the verdict as
        // indirect commands.
        occlusionCommandsFresh = false;
        if (mounted.gpuOcclusion && !view.interiorMode) {
            gpuOcclusion.resize(frame.device, sceneWidth(frame),
                                sceneHeight(frame));
            terrain.collectChunkAabbs(occlusionAabbs);
            occlusionCandidates.clear();
            occlusionCandidates.reserve(occlusionAabbs.size());
            for (const auto& aabb : occlusionAabbs) {
                occlusionCandidates.push_back(
                    { aabb.lo,
                      { aabb.hi.x,
                        aabb.hi.y + render::ChunkOcclusion::kPropHeadroom,
                        aabb.hi.z },
                      aabb.group, aabb.indexCount, aabb.vertexOffset });
            }
            // Vegetation entries (groups 4+): one per chunk×variant, with
            // the level picked now and consumed next frame (I5). Their
            // bigger padded AABBs only ever ADD readback-verdict keys the
            // terrain entries already imply.
            if (mounted.vegetation) {
                vegetation.collectDrawCandidates(occlusionCandidates,
                                                 camera.position);
            }
            // A candidate without an indirect command never draws, so
            // the list must NEVER be truncated (horizon holes) — the cap
            // is sized for the worst case and a clip falls back to the
            // full CPU path (everything draws, just uncull-ed). Loudly:
            // this is a sizing bug, not a mode.
            if (occlusionCandidates.size() > GpuOcclusion::kMaxCandidates) {
                LOG_WARN("GpuOcclusion: {} candidates clip the {} cap — "
                         "CPU fallback this frame",
                         occlusionCandidates.size(),
                         GpuOcclusion::kMaxCandidates);
            }
            // Nearest first: the dispatch keeps this order inside each
            // group, so next frame's indirect draws run front to back and
            // the depth test rejects what a nearer chunk already covers.
            // A radix sort over the bits of each squared distance (a
            // non-negative float orders as its bits): linear, and stable,
            // so ties keep the collection order.
            const size_t candidateCount = occlusionCandidates.size();
            occlusionOrder.resize(candidateCount);
            occlusionOrderScratch.resize(candidateCount);
            for (u32 i = 0; i < candidateCount; ++i) {
                const GpuOcclusion::Candidate& c = occlusionCandidates[i];
                const Vec3 d = (c.lo + c.hi) * 0.5f - camera.position;
                occlusionOrder[i] = { glm::floatBitsToUint(glm::dot(d, d)),
                                      i };
            }
            constexpr u32 kRadixBits = 11;
            constexpr u32 kRadixBuckets = 1u << kRadixBits;
            for (u32 shift = 0; shift < 32; shift += kRadixBits) {
                array<u32, kRadixBuckets + 1> first {};
                for (const auto& [key, index] : occlusionOrder) {
                    ++first[((key >> shift) & (kRadixBuckets - 1)) + 1];
                }
                for (u32 bucket = 0; bucket < kRadixBuckets; ++bucket) {
                    first[bucket + 1] += first[bucket];
                }
                for (const auto& entry : occlusionOrder) {
                    occlusionOrderScratch[first[(entry.first >> shift) &
                                                (kRadixBuckets - 1)]++] =
                        entry;
                }
                occlusionOrder.swap(occlusionOrderScratch);
            }
            occlusionSorted.resize(candidateCount);
            for (size_t i = 0; i < candidateCount; ++i) {
                occlusionSorted[i] =
                    occlusionCandidates[occlusionOrder[i].second];
            }
            occlusionCandidates.swap(occlusionSorted);
            occlusionCommandsFresh =
                gpuOcclusion.run(frame.cmd, frame.device, sceneDepthCopy,
                                 viewProj, occlusionCandidates);
        }

        if (mounted.water && !view.interiorMode &&
            waterSceneBindGroup.id() != 0) {
            frame.cmd.beginRenderPass({ .framebuffer = offscreenFb,
                                        .loadOp = rhi::LoadOp::Load,
                                        .depthLoadOp = rhi::LoadOp::Load });
            water.draw(frame.cmd, frameBindGroup, waterSceneBindGroup);
            frame.cmd.endRenderPass();
        }
    }
}

void WorldRenderer::recordMainPass(engine::FrameContext& frame,
                                 const render::RenderSnapshot& snapshot,
                                 const RenderView& view,
                                 const render::Frustum& viewFrustum,
                                 const render::FrameUniforms& frameData,
                                 bool useOffscreen) {
    const render::Camera3D& camera = view.camera;
    // Exterior: the sky covers every background pixel — no color clear.
    // Interior: clear to a near-black room tone instead.
    {
        core::FrameProbe::Scope probe { *view.probe, "mainPass" };
        render::GpuProbe::Scope gpu { gpuProbe, frame.device, "mainPass" };
        frame.cmd.beginRenderPass(
            { .framebuffer =
                  useOffscreen ? offscreenFb : rhi::FramebufferHandle {},
              .loadOp =
                  view.interiorMode ? rhi::LoadOp::Clear : rhi::LoadOp::DontCare,
              .clearColor = { 0.015f, 0.014f, 0.013f, 1.0f },
              .depthLoadOp = rhi::LoadOp::Clear,
              .clearDepth = 0.0f }); // reversed-Z far
        for (const auto& [slot, group] : passGroups(PassGroups::Main)) {
            frame.cmd.setBindGroup(slot, group);
        }
        // Occlusion applies to the main view only: the set is built for
        // the real camera, not the mirrored one (the grass ring is too
        // close to ever be ridge-occluded — frustum only). CPU horizon
        // only — the GPU verdict drives the indirect commands directly.
        combinedOccluded.clear();
        if (tuning.occlusion && occlusion.occludedSet()) {
            combinedOccluded = *occlusion.occludedSet();
        }
        const std::unordered_set<u64>* occludedSet =
            combinedOccluded.empty() ? nullptr : &combinedOccluded;
        // Sub-probes only where they MEASURE: a tiled GPU executes the
        // whole pass as one unit and mid-pass timestamps collapse
        // (~0.01 ms) — the midPassTimestamps cap gates them, and the
        // geometry counters (perf panel) carry the dissection there.
        render::GpuProbe* subProbe =
            frame.device.caps().midPassTimestamps ? &gpuProbe : nullptr;
        rhi::Device* subDevice = subProbe != nullptr ? &frame.device : nullptr;
        if (!view.interiorMode) {
            // GPU-driven path (docs/RENDERING.md §6.0): consume the
            // indirect commands the cull dispatch wrote LAST frame — the
            // verdict never crossed the CPU. Falls back to the per-chunk
            // loops whenever the commands aren't fresh (interiors, first
            // frames, toggle off, candidate overflow).
            const bool indirectDraw =
                tuning.gpuIndirect && tuning.gpuOcclusion &&
                frame.device.caps().multiDrawIndirect &&
                occlusionCommandsFresh && gpuOcclusion.commandsValid();
            if (mounted.vegetation && !tuning.leftOut(FramePart::Vegetation)) {
                render::GpuProbe::Scope sub { subProbe, subDevice,
                                              "mainVeg" };
                vegetation.groundTextures = terrain.groundTexturesGroup();
                if (indirectDraw && !vegetation.showcaseActive()) {
                    vegetation.drawIndirect(
                        frame.cmd, frameBindGroup,
                        shadows.receiverBindGroup(),
                        gpuOcclusion.commandBuffer(),
                        gpuOcclusion.groupFirst().data(),
                        gpuOcclusion.groupCount().data(), &viewFrustum,
                        occludedSet);
                } else {
                    vegetation.draw(frame.cmd, frameBindGroup,
                                    shadows.receiverBindGroup(),
                                    render::VegetationSystem::kVariantCount,
                                    camera.position,
                                    /*forceLowDetail=*/false, &viewFrustum,
                                    occludedSet);
                }
            }
            if (mounted.grass && !tuning.leftOut(FramePart::Grass)) {
                render::GpuProbe::Scope sub { subProbe, subDevice,
                                              "mainGrass" };
                grass.draw(frame.cmd, frameBindGroup,
                           shadows.receiverBindGroup(), camera.position,
                           &viewFrustum);
            }
            // The ground LAST among the streamed opaques: its fragment
            // shader is the costliest of the frame, and the depth test
            // then rejects every pixel a tree, a cliff or a blade of
            // grass already covers.
            if (mounted.terrain && !tuning.leftOut(FramePart::Ground)) {
                render::GpuProbe::Scope sub { subProbe, subDevice,
                                              "mainTerrain" };
                if (indirectDraw) {
                    terrain.drawIndirect(frame.cmd, frameBindGroup,
                                         shadows.receiverBindGroup(),
                                         gpuOcclusion.commandBuffer(),
                                         gpuOcclusion.groupFirst().data(),
                                         gpuOcclusion.groupCount().data());
                } else {
                    terrain.draw(frame.cmd, frameBindGroup,
                                 shadows.receiverBindGroup(), &viewFrustum,
                                 occludedSet);
                }
            }
        }
        {
            render::GpuProbe::Scope sub { subProbe, subDevice, "mainMeshes" };
            if (!tuning.leftOut(FramePart::Meshes)) {
                drawSceneMeshes(frame, snapshot, view,
                                &viewFrustum); // RenderSnapshot.meshes
            }
            if (!tuning.leftOut(FramePart::Characters)) {
                drawSkinned(frame, snapshot, view); // the skinned characters
            }
        }
        if (!view.interiorMode && mounted.terrain && tuning.farTerrain &&
            !tuning.leftOut(FramePart::Far)) {
            render::GpuProbe::Scope sub { subProbe, subDevice, "mainFar" };
            // Far silhouettes AFTER every nearer opaque, the inner ring
            // first: what the near world hides is never shaded. They
            // extend the world past the ring.
            for (u32 ring = 0; ring < kFarRingCount; ++ring) {
                if (farRingEnabled(ring)) {
                    farRings[ring].draw(frame.cmd, frameBindGroup,
                                        sky.cloudMapBindGroup(),
                                        farResidencyGroup,
                                        treeImpostors.bindGroup(),
                                        farImpostorPush, tuning.farReliefLight);
                }
            }
        }
        if (mounted.sky && !view.interiorMode &&
            !tuning.leftOut(FramePart::Sky)) {
            sky.draw(frame.cmd, frameBindGroup); // background only
        }
        // Placed water surfaces (alpha) after every opaque.
        if (mounted.water) {
            drawWaterVolumes(frame, snapshot);
        }
        // The frame's particles (camera-facing quads; the
        // extract sorted the alpha batch, additive is order-free).
        rhi::TextureHandle flameSheet {};
        if (snapshot.flameSheet.texture != core::Guid {} &&
            view.materialTextures) {
            flameSheet = view.materialTextures->resolve(snapshot.flameSheet.texture);
        }
        fx.draw(frame, *shaders, frameBindGroup, snapshot.fxAlpha,
                snapshot.fxAdditive, snapshot.fxFlames, snapshot.fxHaze,
                snapshot.fxTrails,
                flameSheet, waterSceneBindGroup);
        // Rain streaks (procedural, camera cylinder).
        if (mounted.sky && frameData.stormInfo.y > 0.003f) {
            rainPipeline.ensure(frame.device, *shaders, [&] {
                return frame.device.createPipeline(
                    { .shader = shaders->get("rain"),
                      .blend = rhi::BlendMode::Alpha,
                      .depth = render::kDepthReadOnly,
                      .cull = rhi::CullMode::None });
            });
            frame.cmd.setPipeline(rainPipeline);
            frame.cmd.setBindGroup(0, frameBindGroup);
            frame.cmd.setBindGroup(1, rainReceiverGroup);
            frame.cmd.draw(3000 * 6);
        }
        frame.cmd.endRenderPass();
    }
}

void WorldRenderer::recordReflection(engine::FrameContext& frame, const RenderView& view,
                                   const render::FrameUniforms& uniforms,
                                   bool reflectionsActive) {
    const render::Camera3D& camera = view.camera;
    // Planar reflection: the scene mirrored about the water plane, at half
    // resolution. The mirrored view flips triangle winding (front face CW),
    // and an oblique near plane clips everything below the surface.
    if (reflectionsActive) {
        const f32 waterY = terrain.params.seaLevel;
        Mat4 mirror { 1.0f };
        mirror[1][1] = -1.0f;
        mirror[3][1] = 2.0f * waterY;
        const Mat4 reflectedView = camera.view() * mirror;
        // Keep the above-water side; tiny epsilon avoids a clipped seam
        // right at the waterline.
        const Vec4 planeWorld { 0.0f, 1.0f, 0.0f, -(waterY - 0.08f) };
        const Vec4 planeView =
            glm::transpose(glm::inverse(reflectedView)) * planeWorld;
        const Mat4 reflectedProj =
            render::obliqueProjection(camera.proj(frame.aspect), planeView);
        const Mat4 reflectedViewProj = reflectedProj * reflectedView;
        // Cull with the NON-oblique projection: Lengyel's trick corrupts
        // the far plane, and the regular frustum is a superset (safe).
        const render::Frustum reflectionFrustum = render::Frustum::fromViewProj(
            camera.proj(frame.aspect) * reflectedView);

        core::FrameProbe::Scope reflectionProbe { *view.probe, "reflection" };
        render::GpuProbe::Scope gpu { gpuProbe, frame.device, "reflection" };
    render::FrameUniforms reflectionUniforms = uniforms;
        reflectionUniforms.viewProj = reflectedViewProj;
        reflectionUniforms.invViewProj = glm::inverse(reflectedViewProj);
        reflectionUniforms.cameraPos = { camera.position.x,
                                         2.0f * waterY - camera.position.y,
                                         camera.position.z, 1.0f };
        frame.device.updateBuffer(reflectionUbo, &reflectionUniforms,
                                  sizeof(reflectionUniforms), 0);

        // The mirror's depth is pure scaffolding for this pass's own depth
        // test — nothing ever samples it, so it never leaves the tile.
        frame.cmd.beginRenderPass(
            { .framebuffer = reflectionFb,
              .loadOp = rhi::LoadOp::DontCare,
              .depthLoadOp = rhi::LoadOp::Clear,
              .clearDepth = 0.0f, // reversed-Z far
              .depthStoreOp = rhi::StoreOp::DontCare });
        frame.cmd.setFrontFace(rhi::FrontFace::Clockwise);
        for (const auto& [slot, group] : passGroups(PassGroups::Mirror)) {
            frame.cmd.setBindGroup(slot, group);
        }
        if (mounted.terrain) {
            terrain.draw(frame.cmd, reflectionBindGroup,
                         shadows.receiverBindGroup(), &reflectionFrustum);
            // Far silhouettes in the mirror (inner ring only — the
            // horizon ring at 24 km adds nothing to a wobbly half-res
            // reflection): without them a lake at dusk mirrored SKY
            // where the eye sees mountains.
            if (farRingEnabled(kInnerRing)) {
                farRings[kInnerRing].draw(frame.cmd, reflectionBindGroup,
                                          sky.cloudMapBindGroup(),
                                          farResidencyGroup,
                                          treeImpostors.bindGroup(),
                                          farImpostorPush, tuning.farReliefLight);
            }
        }
        // Trees only: rocks and bushes are invisible in a wobbly half-res
        // reflection — low-detail canopies for the same reason.
        if (mounted.vegetation) {
            vegetation.groundTextures = terrain.groundTexturesGroup();
            vegetation.draw(frame.cmd, reflectionBindGroup,
                            shadows.receiverBindGroup(),
                            render::VegetationSystem::kTreeVariants,
                            camera.position, /*forceLowDetail=*/true,
                            &reflectionFrustum);
        }
        if (mounted.sky) {
            sky.draw(frame.cmd, reflectionBindGroup);
        }
        frame.cmd.endRenderPass();
    }
}

void WorldRenderer::recordShadowCascades(engine::FrameContext& frame,
                                       const render::RenderSnapshot& snapshot,
                                       const RenderView& view,
                                       const render::ShadowMapper::Cascades& cascades,
                                       const array<bool, render::ShadowMapper::kCascadeCount>& cascadeDue,
                                       f32 shadowStrength) {
    const render::Camera3D& camera = view.camera;
    // Cascade passes: depth-only casters from the sun's point of view.
    if (shadowStrength > 0.0f) {
        core::FrameProbe::Scope probe { *view.probe, "shadows" };
        render::GpuProbe::Scope gpu { gpuProbe, frame.device, "shadows" };
        for (u32 i = 0; i < render::ShadowMapper::kCascadeCount; ++i) {
            if (!cascadeDue[i]) {
                continue; // kept last frame's depth AND matrix
            }
            // Cull casters against THIS cascade's ortho volume — the
            // near cascades cover a fraction of the 9-chunk ring, and the
            // CSM cost is vertex-bound.
            const render::Frustum cascadeFrustum =
                render::Frustum::fromViewProj(cascades.viewProj[i]);
            frame.cmd.beginRenderPass(
                { .framebuffer = shadows.framebuffer(i),
                  .loadOp = rhi::LoadOp::DontCare,
                  .depthLoadOp = rhi::LoadOp::Clear });
            // Far cascades render into a quarter viewport (the 1024
            // that pays for the doubled reach); the last one also
            // extends its caster ring to its 1600 m split.
            const u32 effRes = shadows.effectiveResolution(i);
            frame.cmd.setViewport(0, 0, effRes, effRes);
            frame.cmd.setScissor(0, 0, effRes, effRes);
            const i32 casterChunks =
                i + 1 == render::ShadowMapper::kCascadeCount ? 26 : 13;
            if (mounted.terrain && !tuning.leftOut(FramePart::GroundCasters)) {
                terrain.drawDepth(frame.cmd, shadows.casterBindGroup(i),
                                  camera.position, casterChunks,
                                  &cascadeFrustum);
            }
            // The same caster ring as the ground. Far cascades cast with
            // the solid proxies (metaball blobs), cascade 0 with
            // the leafy cards.
            if (mounted.vegetation &&
                !tuning.leftOut(FramePart::VegetationCasters)) {
                if (fireScorch.bindGroup().id != 0) {
                    // The caster drops the burnt canopies too (slot 8,
                    // bound per pass: the frame's replay starts empty).
                    frame.cmd.setBindGroup(8, fireScorch.bindGroup());
                }
                vegetation.drawDepth(frame.cmd, frameBindGroup,
                                     shadows.casterBindGroup(i),
                                     camera.position, casterChunks,
                                     &cascadeFrustum,
                                     /*ultraDetail=*/i > 0,
                                     cascades.texelWorld[i]);
            }
            // Scene meshes + NPCs join the casters (A/B toggle).
            if (tuning.meshShadowCasters &&
                !tuning.leftOut(FramePart::MeshCasters)) {
                drawShadowCasters(frame, snapshot, view, i,
                                  &cascadeFrustum);
            }
            frame.cmd.endRenderPass();
        }
    }
}

void WorldRenderer::recordRainOcclusion(engine::FrameContext& frame,
                                      const render::RenderSnapshot& snapshot,
                                      const RenderView& view,
                                      const render::FrameUniforms& frameData) {
    const render::Camera3D& camera = view.camera;
    // The top-down rain occlusion depth (roof + canopy cover).
    if (mounted.sky && frameData.stormInfo.y > 0.003f &&
        tuning.meshShadowCasters) {
        render::GpuProbe::Scope gpu { gpuProbe, frame.device, "rainOcc" };
        frame.cmd.beginRenderPass({ .framebuffer = rainOcclusionFb,
                                    .loadOp = rhi::LoadOp::DontCare,
                                    .depthLoadOp = rhi::LoadOp::Clear });
        const render::Frustum rainFrustum = render::Frustum::fromViewProj(
            frameData.rainOcclusionViewProj);
        drawCastersInto(frame, snapshot, view, rainCasterGroup,
                        &rainFrustum);
        // Trees shelter too: the vegetation caster path through the
        // top-down matrix. Billboards orient to THEIR pass's matrix
        // (shadow_prop.vert reads the bound ShadowUbo), so cards face up
        // here; solid shadow proxies / ultra lobes keep it cutout-free.
        // The window is 40 m around the camera — one chunk of reach.
        if (mounted.vegetation) {
            if (fireScorch.bindGroup().id != 0) {
                frame.cmd.setBindGroup(8, fireScorch.bindGroup());
            }
            vegetation.drawDepth(frame.cmd, frameBindGroup,
                                 rainCasterGroup, camera.position,
                                 /*maxChunkDistance=*/1, nullptr,
                                 /*ultraDetail=*/true);
        }
        frame.cmd.endRenderPass();
    }
}

void WorldRenderer::recordKeyShadowTiles(engine::FrameContext& frame,
                                       const render::RenderSnapshot& snapshot,
                                       const RenderView& view,
                                       const vector<KeyShadowPick>& keyShadowPicks) {
    // Key-shadow atlas tiles (§5 B6): one clear, one 1024² viewport per
    // shadowed light, each tile through its own caster UBO/group.
    if (!keyShadowPicks.empty()) {
        render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                      "keyShadow" };
        for (size_t slot = 0; slot < keyShadowPicks.size(); ++slot) {
            frame.device.updateBuffer(keyShadowUbos[slot],
                                      &keyShadowPicks[slot].viewProj,
                                      sizeof(Mat4), 0);
        }
        frame.cmd.beginRenderPass({ .framebuffer = keyShadowFb,
                                    .loadOp = rhi::LoadOp::DontCare,
                                    .depthLoadOp = rhi::LoadOp::Clear });
        for (size_t slot = 0; slot < keyShadowPicks.size(); ++slot) {
            frame.cmd.setViewport(static_cast<u32>(slot & 1) * 1024,
                                  static_cast<u32>(slot >> 1) * 1024,
                                  1024, 1024);
            const render::Frustum keyFrustum = render::Frustum::fromViewProj(
                keyShadowPicks[slot].viewProj);
            drawCastersInto(frame, snapshot, view,
                            keyShadowCasterGroups[slot],
                            &keyFrustum);
        }
        frame.cmd.endRenderPass();
    }
}

void WorldRenderer::pumpStreaming(engine::FrameContext& frame, const RenderView& view) {
    if (view.interiorMode) {
        // Their update() is what resets the per-frame draw counters, and
        // it does not run indoors: without this the perf readouts keep
        // showing the last exterior frame.
        terrain.clearFrameCounters();
        vegetation.clearFrameCounters();
        grass.clearFrameCounters();
    }
    if (!view.interiorMode) { // interiors: no terrain/scatter/water to stream
        if (mounted.terrain && tuning.sharedHeightField) {
            // The shared height pyramid publishes FIRST so this frame's
            // consumer bakes capture the freshest snapshot.
            heightField.update(terrain.params, view.camera.position);
        }
        if (mounted.terrain) {
            core::FrameProbe::Scope probe { *view.probe, "terrain" };
            terrain.update(frame.device, view.camera.position,
                           streamingHold, streamingBoost);
        }
        if (mounted.terrain) {
            // Probed apart from the chunk streaming — a landing bake
            // recreates the 256² map (upload) and must be attributable.
            core::FrameProbe::Scope probe { *view.probe, "lightmap" };
            // Pump/kick the light-map bake (worker; re-bakes on
            // the quantized sun step or when the focus strays).
            // With the pyramid enabled, hold the FIRST kick until a
            // snapshot exists (~2 s of boot): a bake racing ahead of it
            // runs the exact path — the very 2-minute bake the grid
            // exists to remove.
            const auto hf = heightFieldSnapshot();
            if (!tuning.sharedHeightField || hf) {
                terrainLightMap.update(frame.device, terrain.params,
                                       view.camera.position,
                                       shadowSunDirection, hf);
            }
            // Region shading maps (biome/wetness fields for the splat
            // rules; sun-independent, re-bakes on stray or terrain
            // republish).
            terrainShadeMap.update(frame.device, terrain.params,
                                   view.camera.position);
            terrainPathMap.update(
                frame.device, terrain.params, view.camera.position,
                mounted.vegetation && vegetation.cliffs.enabled
                    ? &vegetation.cliffs.blocks
                    : nullptr);
        }
        if (mounted.mist) {
            // Valley data for the ground mist (sun-independent; re-bakes
            // only when the camera strays half a kilometer).
            core::FrameProbe::Scope probe { *view.probe, "mistmap" };
            mistMap.update(frame.device, terrain.params,
                           view.camera.position, heightFieldSnapshot());
        }
        if (mounted.terrain && tuning.farTerrain) {
            // Distant silhouettes: the two worker-baked rings
            // (18 km + 57.6 km horizon), fed the same inputs. Only the
            // inner ring scatters impostors.
            core::FrameProbe::Scope probe { *view.probe, "farterrain" };
            const FarRingInputs in {
                .trees = mounted.vegetation
                             ? vegetation.treeSilhouette(
                                   0.5f * (terrain.params.treeScaleMin +
                                           terrain.params.treeScaleMax))
                             : render::VegetationSystem::TreeSilhouette {},
                .layerAlbedos = { terrain.layerAlbedoBase(0),
                                  terrain.layerAlbedoBase(1),
                                  terrain.layerAlbedoBase(2),
                                  terrain.layerAlbedoBase(3),
                                  terrain.layerAlbedoBase(4) },
                .field = heightFieldSnapshot(),
            };
            farImpostorPush.info = {
                treeImpostors.ready() ? 1.0f : 0.0f,
                static_cast<f32>(render::TreeImpostorAtlas::kAzimuths),
                static_cast<f32>(render::TreeImpostorAtlas::kElevations),
                render::TreeImpostorAtlas::kElevationStep
            };
            for (u32 v = 0; v < in.trees.variants.size(); ++v) {
                Vec4& pair = farImpostorPush.variants[v / 2];
                (v % 2 == 0 ? pair.x : pair.z) = in.trees.variants[v].x;
                (v % 2 == 0 ? pair.y : pair.w) = in.trees.variants[v].y;
            }
            for (u32 ring = 0; ring < kFarRingCount; ++ring) {
                if (farRingEnabled(ring)) {
                    // The mean of what a block stands proud of its
                    // face (rock::CliffParams relief).
                    const auto& cliffLook = vegetation.cliffs;
                    const bool raised = mounted.vegetation &&
                                        cliffLook.enabled &&
                                        vegetation.farCliffs.enabled &&
                                        vegetation.farCliffs.raiseFarGround;
                    farRings[ring].cliffRaise = {
                        raised ? 0.5f * (cliffLook.blocks.reliefMin +
                                         cliffLook.blocks.reliefMax)
                               : 0.0f,
                        cliffLook.blocks.slopeMin
                    };
                    farRings[ring].update(frame.device, terrain.params,
                                          view.camera.position, in.trees,
                                          in.layerAlbedos, in.field);
                }
            }
            if (farRings[kInnerRing].horizonStamp() != receiverHorizonStamp) {
                // A new bake landed: the near terrain reads its horizons.
                const bool history = screenGiValid;
                rebuildReceiverGroup(frame.device);
                screenGiValid = history; // the screen targets did not change
            }
        }
        // Height-horizon occlusion: rebuilt on a worker
        // whenever the camera strays; stays valid (conservative) meanwhile.
        if (mounted.occlusion) {
            core::FrameProbe::Scope probe { *view.probe, "occlusion" };
            occlusion.pump();
            occlusion.configure(static_cast<f32>(terrain.viewRadius) *
                                render::TerrainSystem::kChunkSize);
            if (occlusion.wantsRebuild(view.camera.position)) {
                occlusion.rebuild(terrain.params, view.camera.position,
                                  terrain.chunkTops(),
                                  tuning.sharedHeightField
                                      ? heightField.snapshot()
                                      : nullptr);
            }
        }
        if (mounted.gi) {
            // The GI's albedo tile bounces the same tinted ground. The
            // strength settles first: a panel drag used to re-kick the
            // 65k-texel tile bake on every tick past 0.001 of delta.
            radianceCascades.terrainTintStrength =
                giTintSettle.settled(view.terrainTintStrength, frame.dt);
        }
        if (mounted.grass) {
            core::FrameProbe::Scope probe { *view.probe, "grass" };
            // Root-albedo bake follows the terrain's splat scale,
            // macro-tint strength and the ACTIVE material set's variant
            // means (one ground-color source, cooked A/B included). The
            // knobs settle first: a slider drag re-scattered the whole
            // 49-chunk grass ring on every tick — now once, at its end.
            std::array<f32, kGrassKnobs> live {};
            live[0] = view.splatUvScale;
            live[1] = view.terrainTintStrength;
            size_t at = 2;
            const auto put = [&](const Vec3& colour) {
                live[at++] = colour.x;
                live[at++] = colour.y;
                live[at++] = colour.z;
            };
            render::GrassScatterTuning& scatter = grass.scatterTuning;
            for (u32 v = 0; v < scatter.rootAlbedoBase.size(); ++v) {
                put(terrain.grassAlbedoBase(v));
            }
            for (const u32 layer :
                 { render::kSteppeGrassLayer, render::kHeathTurfLayer,
                   render::kHeathMeadowLayer, render::kFrostGrassLayer,
                   static_cast<u32>(render::SplatLayer_Snow) }) {
                put(terrain.arrayLayerAlbedo(layer));
            }
            for (const f32 metres :
                 { tuning.heathTurfStart, tuning.heathTurfFull,
                   tuning.heathMeadowStart, tuning.heathMeadowFull }) {
                live[at++] = metres;
            }
            const std::array<f32, kGrassKnobs>& s =
                grassKnobSettle.settled(live, frame.dt);
            if (s != appliedGrassKnobs) {
                appliedGrassKnobs = s;
                scatter.splatUvScale = s[0];
                scatter.tintStrength = s[1];
                size_t from = 2;
                const auto take = [&] {
                    from += 3;
                    return Vec3 { s[from - 3], s[from - 2], s[from - 1] };
                };
                for (Vec3& base : scatter.rootAlbedoBase) {
                    base = take();
                }
                for (Vec3& stage : scatter.stageAlbedo) {
                    stage = take();
                }
                scatter.heath = { s[from], s[from + 1], s[from + 2],
                                  s[from + 3] };
                grass.regenerate(frame.device);
            }
            std::optional<rock::CliffParams> ledges;
            if (mounted.vegetation && vegetation.cliffs.enabled) {
                ledges = vegetation.cliffs.blocks;
            }
            if (scatter.cliffs != ledges) {
                scatter.cliffs = ledges;
                grass.regenerate(frame.device);
            }
            grass.update(frame.device, terrain.params,
                         view.camera.position, streamingHold);
        }
        if (mounted.vegetation) {
            core::FrameProbe::Scope probe { *view.probe, "veg" };
            vegetation.update(frame.device, terrain.params,
                              view.camera.position, streamingHold);
            const bool live = mounted.water && water.simIsValid() &&
                              !water.simIsSettling();
            const auto sim = live ? water.simSnapshot() : nullptr;
            vegetation.hideDrowned(frame.device, sim.get());
        }
        if (mounted.water) {
            core::FrameProbe::Scope probe { *view.probe, "water" };
            water.setRainIntensity(
                view.interiorMode ? 0.0f : view.atmos.rainIntensity);
            if (mounted.vegetation) {
                Vec4 changed { 0.0f };
                if (auto relief = vegetation.takeCliffRelief(changed)) {
                    water.setSimRelief(std::move(relief), changed);
                }
            }
            water.update(frame.device, terrain.params,
                         view.camera.position, heightFieldSnapshot());
            water.updateSim(frame.device, terrain.params,
                            view.camera.position, frame.dt);
        }
    }
}

void WorldRenderer::Motion::follow(const core::Guid& what, bool heldByEye,
                                   const Mat4& now) {
    // Slots are positions in the snapshot: another model, or a leap no thing
    // makes in a frame, is another thing in the same slot.
    constexpr f32 kLeap = 3.0f; // m
    const bool same = known && what == model && heldByEye == fromEye &&
                      glm::distance(Vec3 { placed[3] }, Vec3 { now[3] }) <
                          kLeap;
    before = same ? placed : now;
    // What the eye holds follows the camera: its depth says nothing of its
    // motion on the screen.
    moves = heldByEye || (same && before != now);
    placed = now;
    model = what;
    fromEye = heldByEye;
    known = true;
}

// The screen motion of what moves by itself, over the finished depth. The
// rest of the scene is found through its depth by the resolve.
void WorldRenderer::recordVelocity(engine::FrameContext& frame,
                                   const render::RenderSnapshot& snapshot,
                                   const RenderView& view,
                                   const render::Frustum& viewFrustum) {
    core::FrameProbe::Scope probe { *view.probe, "velocity" };
    render::GpuProbe::Scope gpu { gpuProbe, frame.device, "velocity" };
    // On the surface itself: lifted by less than anything can stand before
    // it, for the shader is not the one that wrote the depth.
    const auto recipe = [&](const char* shader,
                            const rhi::VertexBufferLayout& layout) {
        return frame.device.createPipeline(
            { .shader = shaders->get(shader),
              .vertexBuffers = { layout },
              .depth = render::kDepthBackdrop,
              .depthBias = 2.0f,
              .depthBiasSlope = 0.5f,
              .pushConstantSize = sizeof(Mat4) });
    };
    velocityMeshPipeline.ensure(frame.device, *shaders, [&] {
        return recipe("velocity_mesh", render::meshVertexLayout());
    });
    velocitySkinnedPipeline.ensure(frame.device, *shaders, [&] {
        return recipe("velocity_skinned", skinnedVertexLayout());
    });
    temporalAa.beginVelocity(frame.cmd);
    const auto push = [&](const Motion& motion) {
        const Mat4 previous =
            temporalAa.previousClip(motion.before, motion.fromEye);
        frame.cmd.setPushConstants(&previous, sizeof(previous));
    };
    bool bound = false;
    for (size_t i = 0; i < snapshot.meshes.size(); ++i) {
        const render::RenderSnapshot::MeshInstance& instance =
            snapshot.meshes[i];
        MeshDraw& draw = meshDraws[i];
        if (!draw.motion.moves ||
            !instanceVisible(&viewFrustum, instance.transform,
                             view.meshCache->cpuMesh(instance.model))) {
            continue;
        }
        if (draw.plainGroup.id() == 0) {
            draw.plainGroup = { frame.device, frame.device.createBindGroup(
                { .entries = { { .binding = 1, .buffer = draw.ubo } } }) };
        }
        if (!bound) {
            frame.cmd.setPipeline(velocityMeshPipeline);
            frame.cmd.setBindGroup(0, frameBindGroup);
            bound = true;
        }
        const render::MeshCache::Gpu& mesh =
            view.meshCache->resolve(instance.model);
        push(draw.motion);
        frame.cmd.setBindGroup(1, draw.plainGroup);
        frame.cmd.setVertexBuffer(0, mesh.vertices);
        frame.cmd.setIndexBuffer(mesh.indices, rhi::IndexFormat::U32);
        frame.cmd.drawIndexed(mesh.indexCount);
    }
    bound = false;
    for (const render::RenderSnapshot::SkinnedInstance& instance :
         snapshot.skinned) {
        // Farther, a step is less than the colour test lets through.
        constexpr f32 kReach = 60.0f; // m
        if (!instance.fromEye &&
            glm::distance(Vec3 { instance.transform[3] },
                          view.camera.position) > kReach) {
            continue;
        }
        const auto slot = std::find_if(
            skinnedDraws.begin(), skinnedDraws.end(),
            [&](const SkinnedDraw& draw) {
                return draw.entityId == instance.entityId;
            });
        if (slot == skinnedDraws.end()) {
            continue;
        }
        if (slot->velocityGroup.id() == 0) {
            slot->velocityGroup = { frame.device, frame.device.createBindGroup(
                { .entries = { { .binding = 1, .buffer = slot->modelUbo },
                               { .binding = 2,
                                 .buffer = slot->paletteSsbo,
                                 .storage = true },
                               { .binding = 3,
                                 .buffer = slot->previousPaletteSsbo,
                                 .storage = true } } }) };
        }
        if (!bound) {
            frame.cmd.setPipeline(velocitySkinnedPipeline);
            frame.cmd.setBindGroup(0, frameBindGroup);
            bound = true;
        }
        push(slot->motion);
        frame.cmd.setBindGroup(1, slot->velocityGroup);
        frame.cmd.setVertexBuffer(0, instance.vertices);
        frame.cmd.setIndexBuffer(instance.indices, rhi::IndexFormat::U32);
        if (instance.parts.empty()) {
            frame.cmd.drawIndexed(instance.indexCount);
        }
        for (const render::RenderSnapshot::SkinnedPart& part :
             instance.parts) {
            frame.cmd.drawIndexed(part.indexCount, 1, part.firstIndex);
        }
    }
    frame.cmd.endRenderPass();
}

void WorldRenderer::pumpPipelinesAndRequests(engine::FrameContext& frame) {
    shaders->pollHotReload(frame.dt);
    for (const SystemEntry& system : kSystems) {
        if (system.refresh && mounted.*(system.mounted)) {
            system.refresh(*this, frame.device);
        }
    }
    if (mounted.terrain) {
        terrain.setWireframe(tuning.wireframe, frame.device, *shaders);
    }
    if (regenerateRequested) {
        regenerateRequested = false;
        for (const SystemEntry& system : kSystems) {
            if (system.regenerate && mounted.*(system.mounted)) {
                system.regenerate(*this, frame.device);
            }
        }
        occlusion.invalidate();
    }
    // A/B mesh-only swap at the safe point — instance buffers and
    // scatter stay resident.
    if (reseedVegetation) {
        reseedVegetation = false;
        if (mounted.vegetation) {
            vegetation.reseedVariantMeshes(frame.device);
        }
    }
    // Grass panel: a scatter knob moved — re-scatter the meadow only.
    if (grassRescatterRequested) {
        grassRescatterRequested = false;
        if (mounted.grass) {
            grass.regenerate(frame.device);
        }
    }
    // CSM resolution knob: recreate on change; the
    // round-robin then re-renders every cascade next frames (the fresh
    // maps start empty — one frame of unshadowed sun at worst).
    if (static_cast<u32>(tuning.shadowResolution) != shadows.resolution()) {
        shadows.destroy(frame.device);
        shadows.create(frame.device,
                       static_cast<u32>(tuning.shadowResolution));
        lastCascadesValid = false; // force a full cascade re-render
    }
    // Terrain sculpt: re-mesh JUST the chunks a stroke touched (in place, no
    // hole) — runs live during the stroke for real-time feedback. Grass/veg
    // re-scatter only on commit (`sculptScatterChunks`) so they don't flicker
    // every preview frame. The rest of the world stays put.
    if (mounted.terrain && !sculptDirtyChunks.empty()) {
        terrain.remeshChunks(sculptDirtyChunks);
        sculptDirtyChunks.clear();
    }
    if (!sculptScatterChunks.empty()) {
        if (mounted.grass) {
            grass.invalidateChunks(frame.device, sculptScatterChunks);
        }
        if (mounted.vegetation) {
            vegetation.invalidateChunks(frame.device, sculptScatterChunks);
        }
        sculptScatterChunks.clear();
    }
}

// The far rings' cut under the near ground: the resident chunks of
// the terrain ring (+2 of eviction hysteresis) as bits, side 0 when
// the A/B is off. Same-frame: the queue-style write lands before this
// frame's far draws, like the rain occlusion matrix.
void WorldRenderer::updateFarResidency(rhi::Device& device,
                                       const Vec3& cameraPos) {
    if (!mounted.terrain || farResidencyUbo.get().id == 0) {
        return;
    }
    FarResidencyUbo ubo {};
    const i32 reach = terrain.viewRadius + 2;
    const u32 side = static_cast<u32>(2 * reach + 1);
    if (side > 0) {
        const i32 originCx =
            core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize) -
            reach;
        const i32 originCz =
            core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize) -
            reach;
        terrain.collectResidency(originCx, originCz, side, farResidencyBits);
        const size_t words = glm::min(farResidencyBits.size(), ubo.bits.size());
        std::copy_n(farResidencyBits.begin(), words, ubo.bits.begin());
        ubo.info = { static_cast<f32>(originCx), static_cast<f32>(originCz),
                     static_cast<f32>(side), TerrainSystem::kChunkSize };
    }
    device.updateBuffer(farResidencyUbo, &ubo, sizeof(ubo), 0);
}

void WorldRenderer::render(engine::FrameContext& frame,
                               const render::RenderSnapshot& snapshot,
                               const RenderView& view) {
    // The world params for this frame, BEFORE any pump: the regenerate
    // and remesh requests below and every streaming/bake system read the
    // renderer's copy (the workers capture it by value at enqueue).
    if (view.terrain) {
        terrain.params = *view.terrain;
    }
    // Resolve last frames' timestamps (never blocking) and
    // open this frame's slot — the scopes below feed the budget table.
    gpuProbe.beginFrame(frame.device);
    logBudgetOnce(view.probe);
    pumpPipelinesAndRequests(frame);
    pumpStreaming(frame, view);

    const render::Camera3D& camera = view.camera;
    // First of all: a new size drops the histories, and the frame's uniforms
    // say whether there is one.
    if (mounted.offscreen) {
        ensureOffscreenTarget(frame.device, sceneWidth(frame),
                              sceneHeight(frame), frame.width, frame.height);
    }
    const Mat4 stableViewProj = camera.viewProj(frame.aspect);
    // CPU chunk culling: one frustum per rendered viewpoint.
    const render::Frustum viewFrustum =
        render::Frustum::fromViewProj(stableViewProj);
    // Temporal anti-aliasing: the scene is drawn through a view shifted by
    // a fraction of a scene pixel. The debug buffers are shown raw.
    temporalActive = tuning.temporalAa && mounted.postFx &&
                     temporalAa.ready() && tuning.debugBuffer == 0;
    Mat4 viewProj = stableViewProj;
    Vec4 aaInfo { 0.0f };
    if (temporalActive) {
        const f32 scale = static_cast<f32>(sceneWidth(frame)) /
                          static_cast<f32>(frame.width);
        const Vec2 shift =
            render::TemporalAa::jitter(frameCounter, scale) /
            Vec2 { static_cast<f32>(sceneWidth(frame)),
                   static_cast<f32>(sceneHeight(frame)) };
        viewProj = glm::translate(Mat4 { 1.0f },
                                  Vec3 { shift * 2.0f, 0.0f }) *
                   stableViewProj;
        constexpr f32 kGoldenRatio = 0.61803398875f;
        aaInfo = { shift, std::log2(scale) + tuning.temporalMipBias,
                   glm::fract(static_cast<f32>(frameCounter & 1023u) *
                              kGoldenRatio) };
        temporalAa.sharpening = tuning.temporalSharpening;
        temporalAa.beginFrame(
            frame.device, render::TemporalAa::viewOf(camera, frame.aspect));
    } else {
        temporalAa.forget();
    }
    sky.scatteredSky = tuning.scatteredSky;
    const render::SkySystem::SkyState skyState =
        sky.evaluate({ .cloudCoverage = view.atmos.cloudCoverage,
                       .sunIntensity = view.atmos.sunIntensity,
                       .ambientIntensity = view.atmos.ambientIntensity,
                       .saturation = view.atmos.saturation,
                       .warmth = view.atmos.warmth });

    // Shadows ramp out as the sun crosses the horizon (no sun, no shadows),
    // and soften away under heavy cloud cover (diffuse light casts none).
    const bool shadowsAvailable = shadows.receiverBindGroup().id != 0;
    const f32 shadowStrength =
        (tuning.shadows && shadowsAvailable && !view.interiorMode)
            ? glm::smoothstep(-0.02f, 0.06f, skyState.sunDirection.y) *
                  (1.0f - 0.65f * view.atmos.cloudCoverage)
            : 0.0f;
    render::ShadowMapper::Cascades cascades {};
    array<bool, render::ShadowMapper::kCascadeCount> cascadeDue {
        true, true, true
    };
    fitShadowCascades(frame, camera, skyState.sunDirection, shadowStrength,
                      cascades, cascadeDue);
    const bool reflectionsActive = reflectionWanted(view, viewFrustum);

    // GI: decide this frame's inject + snap the grid origins
    // BEFORE the UBO composition so uGiGridInfo matches the volume
    // content the apply will sample (the moving-halo lag fix).
    if (mounted.gi) {
        radianceCascades.prepare(camera.position);
    }

    // The whole UBO composition is pure: gather the inputs,
    // let the composer build both variants, upload. This side keeps only
    // the GPU-availability gates and the updateBuffer calls.
    const bool clustered = tuning.clusteredLights && lightClusters.ready();
    // Key-shadow atlas selection (docs/RENDERING.md §5 B6): the up-to-4
    // best-scored castsShadow lights get a 1024² tile. Selected HERE so
    // the tile matrices ride this frame-UBO upload and the per-light
    // slot lands in the lights UBO below (windowInfo.z). The tiles
    // themselves render after the cloud bake.
    vector<KeyShadowPick> keyShadowPicks;
    if (tuning.keyShadow && tuning.meshShadowCasters) {
        keyShadowPicks = pickKeyShadows(snapshot.shadowLights, camera.position,
                                        shadowSunDirection, kKeyShadowSlots);
    }
    FrameComposerInputs inputs =
        composerInputs(frame, snapshot, view, viewProj, skyState, cascades,
                       shadowStrength, reflectionsActive);
    inputs.frameIndex = static_cast<f32>(frameCounter++ & 1023u);
    inputs.stableViewProj = stableViewProj;
    inputs.aaInfo = aaInfo;
    inputs.clusteredLights = clustered;
    for (size_t slot = 0; slot < keyShadowPicks.size(); ++slot) {
        inputs.keyShadowAtlasViewProj[slot] = keyShadowPicks[slot].viewProj;
    }
    const ComposedFrame composed = composeFrameUniforms(inputs);
    const render::FrameUniforms& uniforms = composed.base;
    const render::FrameUniforms& frameData = composed.resolved;
    updateFarResidency(frame.device, view.camera.position);
    if (mounted.sky && frameData.stormInfo.y > 0.003f) {
        frame.device.updateBuffer(rainOcclusionUbo,
                                  &frameData.rainOcclusionViewProj,
                                  sizeof(Mat4), 0);
    }
    frame.device.updateBuffer(frameUbo, &frameData, sizeof(frameData), 0);

    // The selected local lights. Only the clustered path may consume
    // the full budget; the legacy per-pixel loop stays capped at
    // kFallbackLights (its cost is per-slot x per-pixel). With "lights
    // via RC only" the lights exist purely in the GI volume: their
    // occlusion and penumbras come from the cascades, at voxel
    // resolution.
    {
        const LightsUniforms lights = fillLightsUbo({
            .lights = snapshot.lights,
            .budget = clustered ? kMaxLights : kFallbackLights,
            .rcOnly = radianceCascades.tuning.rcOnlyLights &&
                      radianceCascades.tuning.technique ==
                          render::GiTechnique::RadianceCascades,
            .shadowSunDirection = shadowSunDirection,
            .sunColor = Vec3 { uniforms.sunColor },
            .buriedBelowY = view.buriedBelowY,
            .timeSeconds = view.timeSeconds,
            .keyShadowPicks = keyShadowPicks,
        });
        frame.device.updateBuffer(lightsUbo, &lights, sizeof(lights), 0);
    }

    // Cluster the UBO's lights for this frame (the frame bind group —
    // bound by every consumer — carries the list SSBO at binding 4).
    if (clustered) {
        render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                      "clusterCull" };
        frame.cmd.setBindGroup(0, frameBindGroup);
        lightClusters.run(frame.cmd);
    }

    // Bake this frame's cloud field before anything lights with it.
    if (mounted.sky && !view.interiorMode) {
        render::GpuProbe::Scope gpu { gpuProbe, frame.device, "cloudBake" };
        sky.bakeCloudMap(frame.cmd, frameBindGroup, noiseVolume.bindGroup());
        // hand-tuned share of the history kept by the next bake
        constexpr f32 kCloudMapKeep = 0.9f;
        cloudMapPrevious = frameData.cloudWeatherInfo.x > 0.5f
                               ? Vec4 { frameData.cloudMapInfo.x,
                                        frameData.cloudMapInfo.y,
                                        frameData.cloudMapInfo.z,
                                        kCloudMapKeep }
                               : Vec4 { 0.0f };
    } else {
        cloudMapPrevious = Vec4 { 0.0f };
    }

    uploadInstances(frame, snapshot, camera);
    recordKeyShadowTiles(frame, snapshot, view, keyShadowPicks);

    recordRainOcclusion(frame, snapshot, view, frameData);

    recordShadowCascades(frame, snapshot, view, cascades, cascadeDue,
                         shadowStrength);

    // GI voxel clipmap re-injection (docs/RENDERING.md) — its
    // HISTORICAL slot: after the CSM passes (the inject samples fresh
    // shadow maps), outside any render pass. Pipelined (PG2), the chain
    // records at the END of the frame instead and this slot only fences
    // LAST frame's cascade 0 for this frame's consumers — everything
    // recorded above (cluster cull, cloud bake, CSM, key shadows) reads
    // no GI and overlaps the still-running chain.
    if (mounted.gi) {
        if (!radianceCascades.tuning.pipelined) {
            recordGiUpdate(frame, snapshot, view, uniforms, clustered);
        } else if (radianceCascades.applyGroup().id != 0 &&
                   !(radianceCascades.tuning.asyncCompute &&
                     frame.device.caps().asyncCompute)) {
            // Async: the cross-queue semaphore already publishes last
            // frame's chain to this frame's consumers — no fence needed.
            frame.cmd.memoryBarrier(rhi::BarrierStage_Fragment |
                                    rhi::BarrierStage_Compute);
        }
    }

    const bool useOffscreen = mounted.offscreen;
    if (useOffscreen) {
        blitPipeline.ensure(frame.device, *shaders, [&] {
            return frame.device.createPipeline(
                { .shader = shaders->get(kTonemapShader) });
        });
    }

    // The far-tree impostor atlas: re-baked (one pass, ~80 draws) when
    // the tree variants landed or changed — before the passes that
    // draw the far rings. The tree pipeline's layout wants the main
    // pass's pass-level groups bound.
    if (mounted.vegetation && mounted.terrain &&
        !vegetation.showcaseActive()) {
        const u64 generation = vegetation.treeMeshGeneration();
        if (treeImpostors.stale(generation)) {
            treeImpostors.bake(frame.cmd, frame.device, vegetation, uniforms,
                               shadows.receiverBindGroup(),
                               passGroups(PassGroups::Main),
                               generation);
        }
    }

    recordReflection(frame, view, uniforms, reflectionsActive);

    // (The Hi-Z verdict readback is gone — docs/RENDERING.md §6.0 I6:
    // the cull's verdict lives in the indirect commands and never
    // crosses the CPU. The legacy draw path keeps the CPU horizon
    // occlusion only.)

    recordMainPass(frame, snapshot, view, viewFrustum, frameData,
                   useOffscreen);

    recordCopyHizWater(frame, view, viewProj, useOffscreen);

    if (temporalActive) {
        recordVelocity(frame, snapshot, view, viewFrustum);
    }

    recordPostFx(frame, view, frameData, useOffscreen);

    // Pipelined GI (docs/RENDERING.md PG2): the chain records HERE, at the
    // end of the frame — this frame consumed LAST frame's cascade 0; the
    // chain overlaps the composite, the present and the next frame's
    // front, up to the consumer fence before the next reflection.
    if (mounted.gi && radianceCascades.tuning.pipelined) {
        recordGiUpdate(frame, snapshot, view, uniforms, clustered);
    }

    recordComposite(frame, view, useOffscreen);
}

vector<std::pair<u32, rhi::BindGroupHandle>>
WorldRenderer::passGroups(PassGroups which) const {
    vector<std::pair<u32, rhi::BindGroupHandle>> groups;
    const auto add = [&](u32 slot, rhi::BindGroupHandle group) {
        if (group.id != 0) {
            groups.emplace_back(slot, group);
        }
    };
    add(3, sky.cloudMapBindGroup());
    add(4, terrainLightMap.bindGroup());
    if (which == PassGroups::Main) {
        add(5, keyShadowReceiverGroup.get());
        // The merged GI cascade 0 for gi.glsl (unit 11).
        add(6, radianceCascades.applyGroup());
    }
    add(7, terrainShadeMap.bindGroup());
    add(8, fireScorch.bindGroup());
    if (noiseVolume.ready()) {
        add(9, noiseVolume.fireBindGroup());
    }
    // The trodden paths for pathmap.glsl (unit 13).
    add(10, terrainPathMap.bindGroup());
    return groups;
}

FrameComposerInputs WorldRenderer::composerInputs(
    engine::FrameContext& frame, const render::RenderSnapshot& snapshot,
    const RenderView& view, const Mat4& viewProj,
    const render::SkySystem::SkyState& skyState,
    const render::ShadowMapper::Cascades& cascades, f32 shadowStrength,
    bool reflectionsActive) {
    const render::Camera3D& camera = view.camera;
    // The low cloud layer's thickness: cumulus tower as the sky fills
    // (the FBM clouds' rule, skyclouds.frag), a sheet has its own.
    const f32 coverage = glm::clamp(view.atmos.cloudCoverage, 0.0f, 1.0f);
    const f32 cumulusThickness =
        tuning.skyCloudShape.x *
        glm::mix(glm::max(1.0f - tuning.skyCloudShape.w, 0.15f),
                 1.0f + tuning.skyCloudShape.w, coverage);
    const f32 cloudSheet = glm::clamp(view.atmos.cloudStratus, 0.0f, 1.0f);
    return {
        .viewProj = viewProj,
        .cameraPosition = camera.position,
        .width = sceneWidth(frame),
        .height = sceneHeight(frame),
        .dt = frame.dt,
        .timeSeconds = view.timeSeconds,
        .sky = skyState,
        .cascades = cascades,
        .shadowStrength = shadowStrength,
        .atmos = view.atmos,
        .interiorMode = view.interiorMode,
        .interiorReach = view.interiorReach,
        .interiorAmbient = view.interiorAmbient,
        .interiorDaylightWeight =
            tuning.interiorDaylightWeight *
            aboveBuried(view.camera.position.y, view.buriedBelowY),
        .froxelFog =
            mounted.froxels && postFx.froxelFog && postFx.froxelReady(),
        .interiorDustDensity = tuning.interiorDustDensity,
        .seaLevel = terrain.params.seaLevel,
        .snowLine = view.snowLine,
        .splatUvScale = view.splatUvScale,
        .splatBlendDepth = view.splatBlendDepth,
        .terrainTintStrength = view.terrainTintStrength,
        .splatDetailFade = view.splatDetailFade,
        .pomDistance = view.pomDistance,
        .splatVariety = view.splatVariety,
        .pomShadowStrength = view.pomShadowStrength,
        .pomDepth = view.pomDepth,
        // AO/sheen read the cooked ORM: the procedural fallback binds
        // a placeholder there, so the knobs must go dark with it.
        .surfAoStrength =
            terrain.hasCookedMaterials() ? view.surfAoStrength : 0.0f,
        .wetDarken = view.wetDarken,
        .wetSheen = terrain.hasCookedMaterials() ? view.wetSheen : 0.0f,
        .snowSheen = terrain.hasCookedMaterials() ? view.snowSheen : 0.0f,
        .barkEnabled = vegetation.barkLoaded() || vegetation.stoneLoaded(),
        .ssaoStrength = tuning.ssaoStrength,
        .ssaoRadius = tuning.ssaoRadius,
        .ssdmAmplitude = tuning.ssdmMode != 0 ? tuning.ssdmAmp : 0.0f,
        .shadowFarUvScale = render::ShadowMapper::kFarCascadeScale,
        .reflectionsActive = reflectionsActive,
        // Horizon closure: the active horizon (far mesh reach or the
        // streaming ring), NEVER past the camera's farPlane — the fog
        // must finish dissolving before the clip plane cuts (a closure
        // beyond the farPlane leaves a hard geometry edge against the
        // sky). z of the same uniform carries the ring for the far
        // mesh's sink bias.
        .drawDistance =
            mounted.terrain ? glm::min(horizonReach(),
                                       view.camera.farPlane * 0.95f)
                            : 0.0f,
        .nearRingDistance = mounted.terrain
                                ? static_cast<f32>(terrain.viewRadius) *
                                      render::TerrainSystem::kChunkSize
                                : 0.0f,
        .treeFadeEnd = vegetation.treeFadeEnd(),
        .treeHandoffBand = tuning.treeHandoffBand,
        .seasonAutumn = tuning.seasonAutumn,
        .seasonLeafFall = tuning.seasonLeafFall,
        .leafSeason = vegetation.leafSeason(),
        .leafColour = vegetation.leafColour(),
        .debugBuffer = tuning.debugBuffer,
        .stylized = tuning.stylized,
        .tonemap = tuning.tonemap,
        .exposure = tuning.exposure,
        .cascadeDebug = tuning.cascadeDebug,
        .grading = tuning.grading,
        .gradeVibrance = tuning.gradeVibrance,
        .gradeSplitTone = tuning.gradeSplitTone,
        .gradeContrast = tuning.gradeContrast,
        .autoExposure = tuning.autoExposure,
        .autoExposureMin = tuning.autoExposureMin,
        .autoExposureMax = tuning.autoExposureMax,
        .waterMapInfo = water.poolMapInfo(),
        .terrainLightInfo = terrainLightMap.info(),
        .terrainLightActive =
            tuning.terrainLight && !view.interiorMode && terrainLightMap.ready(),
        .waterSurfaceY = effectiveWaterSurfaceY(snapshot, view),
        .windTime = view.windTime,
        .windDrift = view.windDrift,
        .grassBend = view.grassBend,
        .playerFeet = view.playerFeet,
        .grassShapeInfo = { grass.renderTuning.heightScale,
                            grass.renderTuning.widthScale,
                            grass.renderTuning.detailNear,
                            grass.renderTuning.detailFar },
        .grassLodInfo = { grass.renderTuning.thinStart,
                          grass.renderTuning.thinEnd,
                          grass.renderTuning.farDensity,
                          grass.renderTuning.widthCompensation },
        .grassBaseTint = { grass.renderTuning.baseTint,
                           grass.renderTuning.fadeStart },
        .grassTipTint = { grass.renderTuning.tipTint,
                          grass.renderTuning.fadeEnd },
        .grassShadeInfo = { grass.renderTuning.rootShade,
                            grass.renderTuning.sheen,
                            grass.renderTuning.roundness, 0.0f },
        .grassBladeInfo = { grass.renderTuning.brightMin,
                            grass.renderTuning.brightMax,
                            grass.renderTuning.turfReach, 0.0f },
        .grassFlora = grass.scatterTuning.flora.get(),
        .stylizedDiffuseInfo = tuning.stylizedDiffuse,
        .stylizedShadowInfo = tuning.stylizedShadow,
        .stylizedSpecInfo = tuning.stylizedSpec,
        // giInfo() gates on ready() itself (interiors included).
        .giInfo = radianceCascades.giInfo(),
        .giGridInfo = radianceCascades.giGridInfo(),
        .giBandInfo = { radianceCascades.tuning.bandCount,
                        radianceCascades.tuning.bandAa,
                        radianceCascades.tuning.giFloor, 0.0f },
        .mistActive = tuning.mist && mistMap.ready(),
        .mistCoverageSoftness = tuning.mistCoverageSoftness,
        .mistReach = tuning.mistReach,
        .fogHorizonTail = tuning.fogHorizonTail,
        // The sea reaches the farthest enabled ring (phantom-land
        // guard); the inner ring's span when none is drawn.
        .seaQuadHalfSpan =
            kFarRingConfigs[farRingEnabled(kHorizonRing) ? kHorizonRing
                                                         : kInnerRing]
                .span *
            0.5f,
        .mistShapeInfo = tuning.mistShape,
        .mistMapInfo = mistMap.info(),
        .mistDetailInfo = { noiseVolume.ready() && tuning.mistNoiseTex ? 1.0f
                                                                  : 0.0f,
                            static_cast<f32>(tuning.mistSteps),
                            tuning.mistDetailDropout, tuning.mistSunBoost },
        .mistLightInfo = tuning.mistLight,
        .cloudVolInfo = { tuning.skyClouds && noiseVolume.ready() ? 1.0f : 0.0f,
                          tuning.skyCloudShape.x, tuning.skyCloudShape.y,
                          tuning.skyCloudShape.z },
        .cloudVolLightInfo = tuning.skyCloudLight,
        .cloudVolShapeInfo = { tuning.skyCloudShape.w, tuning.skyCloudLiningLobe,
                               tuning.skyCloudPowder, tuning.skyCloudPuffiness },
        .cloudVolRimInfo = { tuning.skyCloudRimGain, tuning.skyCloudRimLobe,
                             tuning.skyCloudBaseDark, 0.0f },
        .cloudWeatherInfo = { tuning.skyCloudWeather && noiseVolume.ready() &&
                                      sky.weatherMapReady()
                                  ? 1.0f
                                  : 0.0f,
                              1.0f / render::SkySystem::kWeatherMapSpan,
                              tuning.skyCloudBanks, tuning.skyCloudHaze },
        .cloudLayerInfo = { view.atmos.highCloudCover,
                            tuning.skyCloudHighHeight, cloudSheet,
                            glm::mix(cumulusThickness,
                                     tuning.skyCloudSheetThickness,
                                     cloudSheet) },
        .cloudSheetInfo = { tuning.skyCloudSheetSwell,
                            tuning.skyCloudSheetSlope,
                            tuning.skyCloudSheetTrough,
                            static_cast<f32>(
                                tuning.skyCloudAmortize >= 4
                                    ? 4
                                    : tuning.skyCloudAmortize >= 2 ? 2 : 1) },
        // A stage settles above where it starts: the pairs stay ordered
        // whatever the sliders say.
        .heathInfo = { glm::max(tuning.heathTurfStart,
                                tuning.heathTurfFull + 1.0f),
                       tuning.heathTurfFull,
                       glm::max(tuning.heathMeadowStart,
                                tuning.heathMeadowFull + 1.0f),
                       tuning.heathMeadowFull },
        .steepInfo = { tuning.steepSideStrength, tuning.steepSideStart,
                       glm::max(tuning.steepSideFull,
                                tuning.steepSideStart + 0.01f),
                       0.0f },
        .farHorizonInfo =
            tuning.farReliefLight && tuning.farTerrain &&
                    farRings[kInnerRing].horizonStamp() == receiverHorizonStamp
                ? farRings[kInnerRing].horizonInfoBaked()
                : Vec4 { 0.0f },
        .cloudHeightOffset = tuning.skyCloudDailyRise *
                             cloudBaseDailyRise(sky.timeOfDay) *
                             (1.0f - cloudSheet),
        .skyAmbientAmount = tuning.skyAmbient ? 1.0f : 0.0f,
        .skyAmbientTint = tuning.skyAmbientTint,
        .skyAmbientEnergy = tuning.skyAmbientEnergy,
        .skyAmbientGround = tuning.skyAmbientGround,
        .skyBounceBaked = tuning.skyBounceBaked,
        .skyBounceSlope = tuning.skyBounceSlope,
        .screenGiHistory = tuning.screenGi && screenGiValid,
        .screenGiViewProj = screenGiViewProj,
        .cloudMapHistory = cloudMapPrevious,
        .screenGiOcclusion = tuning.screenGiOcclusion,
        .screenGiBounce = tuning.screenGiBounce,
        .screenGiRadius = tuning.screenGiRadius,
        .screenGiDistance = tuning.screenGiDistance,
        .screenGiSlices = glm::clamp(tuning.screenGiSlices,
                                     temporalActive ? 1 : 2, 4),
        .screenGiSteps = glm::clamp(tuning.screenGiSteps, 2, 12),
        .screenGiThickness = tuning.screenGiThickness,
        .airDensity = tuning.airDensity,
        .reflectInfo = { tuning.reflectSky, tuning.reflectSun,
                         tuning.leafTranslucency, 0.0f },
        .localExposureInfo = { tuning.localShadows, tuning.localHighlights,
                               tuning.localDetail,
                               tuning.localExposure && localExposure.ready()
                                   ? 1.0f
                                   : 0.0f },
        .mistPuffInfo = { tuning.mistPuffiness, 0.0f, 0.0f, 0.0f },
        .waterDebugInfo = { static_cast<f32>(tuning.waterDebug),
                            water.simConfig().pinRiverHalfWidth,
                            0.0f, 0.0f },
        .waterSimMapInfo = water.simMapInfo(),
        .waterSimTuneInfo = water.simTuneInfo(),
        .waterSimFrozen = water.simFrozenInfo(),
        .terrainShadeMapInfo = terrainShadeMap.info(),
        .fireScorchInfo = fireScorch.info(),
        .fireEmberInfo = { fireScorch.look.bedIntensity, fireScorch.look.pulse,
                           fireScorch.look.erode,
                           noiseVolume.ready() ? 1.0f : 0.0f },
        .fireEmberHot = { fireScorch.look.emberHot, fireScorch.look.coalScale },
        .fireEmberCold = { fireScorch.look.emberCold, fireScorch.look.ash },
        .fireCharInfo = { fireScorch.look.charColor, fireScorch.look.grassCull },
        .fireFlameInfo = { snapshot.flameSheet.columns, snapshot.flameSheet.rows,
                           snapshot.flameSheet.fps, snapshot.flameSheet.aspect },
        .fireFlameLook = { fireScorch.look.flameBoost,
                           fireScorch.look.flamePosterize,
                           fireScorch.look.hazeStrength, 0.0f },
        .pathMapInfo = terrainPathMap.info(),
        .pathLook = { terrainPathMap.look.halfWidth,
                      terrainPathMap.look.vergeWidth,
                      terrainPathMap.look.stones,
                      terrainPathMap.look.centreGrass },
        .pathLook2 = { terrainPathMap.look.edgeWobble,
                       terrainPathMap.look.ruts,
                       terrainPathMap.look.grassClear,
                       terrainPathMap.look.variation },
        .buildingLook = { buildingMaterials.look.tileMeters,
                          buildingMaterials.look.reliefDepth,
                          buildingMaterials.look.repairs,
                          buildingMaterials.look.moss },
        .buildingLook2 = { buildingMaterials.look.reliefShadow,
                           buildingMaterials.look.damp,
                           buildingMaterials.look.screenRelief ? 1.0f : 0.0f,
                           buildingMaterials.look.normalStrength },
        .waterSimOwnerRect = water.simOwnerRect(),
    };
}

void WorldRenderer::logBudgetOnce(const core::FrameProbe* cpuProbe) {
    // One-shot GPU budget line for headless/scripted sessions (the F6
    // table without eyes on the HUD): logged once past driver warmup,
    // with the rolling window full.
    ++perfFrames;
    if (perfFrames == 2000 && gpuProbe.active()) {
        str line;
        char cell[64];
        for (const render::GpuProbe::PassRow& row : gpuProbe.rows()) {
            std::snprintf(cell, sizeof(cell), " | %s %.2f/%.2f", row.name,
                          row.stats.averageMs, row.stats.maxMs);
            line += cell;
        }
        LOG_INFO("gpu budget (avg/max ms, 120f): frame {:.2f}/{:.2f}{}",
                 gpuProbe.frameAverageMs(), gpuProbe.frameMaxMs(), line);
    }
    // The main thread's side of the same window: the frame period, then
    // every scope the scene and the renderer opened.
    if (perfFrames == 2000 && cpuProbe && !cpuProbe->rows().empty()) {
        str line;
        char cell[64];
        for (const core::FrameProbe::Row& row : cpuProbe->rows()) {
            std::snprintf(cell, sizeof(cell), " | %s %.2f/%.2f", row.name,
                          row.averageMs, row.maxMs);
            line += cell;
        }
        LOG_INFO("cpu frame (avg/max ms, {}f):{}",
                 core::FrameProbe::kWindowFrames, line.substr(2));
    }
    // Worker-job telemetry: fold landed costs every frame; mirror the
    // one-shot budget line for headless/scripted sessions.
    if (jobSystem) {
        core::JobProbe& probe = jobSystem->probe();
        probe.drain();
        if (perfFrames == 2000 && !probe.rows().empty()) {
            str line;
            char cell[96];
            for (const core::JobProbe::Row& row : probe.rows()) {
                std::snprintf(cell, sizeof(cell), " | %s %ux avg %.0fms",
                              row.name, row.runs, row.averageMs());
                line += cell;
            }
            LOG_INFO("cpu bakes (window): {:.1f} s total{}",
                     probe.windowTotalMs() / 1000.0, line);
        }
    }
}

void WorldRenderer::fitShadowCascades(
    engine::FrameContext& frame, const render::Camera3D& camera,
    const Vec3& sunDirection, f32 shadowStrength,
    render::ShadowMapper::Cascades& cascades,
    array<bool, render::ShadowMapper::kCascadeCount>& cascadeDue) {
    // The cascades use a QUANTIZED sun (otherwise tree shadows tremble).
    // The texel snap absorbs camera translation, but the game clock spins
    // the light a fraction of a degree every frame, re-basing the snap —
    // the edges crawl. Hysteresis instead: shadows sit rock-stable, then
    // take an imperceptible ~0.4° step every ~8 real seconds; the VISIBLE
    // sun/lighting keeps moving smoothly.
    bool sunStepped = false;
    if (glm::dot(shadowSunDirection, sunDirection) <
        std::cos(glm::radians(0.4f))) {
        shadowSunDirection = sunDirection;
        sunStepped = true;
    }
    // Which cascades actually re-render this frame (docs/RENDERING.md):
    // most of the shadow cost is the two
    // far cascades. Round-robin: cascade 0 every frame, cascades 1 and 2
    // on alternate frames, each keeping its PREVIOUS matrix when skipped
    // (the stale depth must be sampled with the matrix it was drawn
    // with). A sun step (or the A/B toggle off) re-renders all three.
    if (shadowStrength > 0.0f) {
        cascades = shadows.computeCascades(camera, frame.aspect,
                                           shadowSunDirection);
        ++shadowFrame;
        const bool full =
            !tuning.shadowRoundRobin || !lastCascadesValid || sunStepped;
        if (!full) {
            for (u32 i = 1; i < render::ShadowMapper::kCascadeCount; ++i) {
                cascadeDue[i] = (shadowFrame + i) % 2 == 0;
                if (!cascadeDue[i]) {
                    cascades.viewProj[i] = lastCascades.viewProj[i];
                    cascades.splitFar[i] = lastCascades.splitFar[i];
                    cascades.texelWorld[i] = lastCascades.texelWorld[i];
                }
            }
        }
        lastCascades = cascades;
        lastCascadesValid = true;
        shadows.updateCascadeUbos(frame.device, cascades);
    } else {
        lastCascadesValid = false; // interiors/night: refit from scratch
    }
}

bool WorldRenderer::reflectionWanted(const RenderView& view,
                                     const render::Frustum& viewFrustum) {
    // Planar reflection is meaningful only from above the surface —
    // and (auto-skip) only when some water can actually show: a
    // RESIDENT chunk dipping below sea level inside the frustum.
    bool waterVisible = true;
    if (mounted.water && tuning.reflectionAutoSkip && !view.interiorMode &&
        tuning.reflections) {
        terrain.collectChunkAabbs(occlusionAabbs);
        waterVisible = seaVisibleInFrustum(occlusionAabbs,
                                           terrain.params.seaLevel,
                                           view.camera.position, viewFrustum);
    }
    return tuning.reflections && reflectionFb.id() != 0 &&
           !view.interiorMode &&
           view.camera.position.y > terrain.params.seaLevel && waterVisible;
}

void WorldRenderer::recordComposite(engine::FrameContext& frame,
                                    const RenderView& view,
                                    bool useOffscreen) {
    if (useOffscreen) {
        core::FrameProbe::Scope probe { *view.probe, "composite" };
        if (temporalActive) {
            {
                render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                              "compose" };
                temporalAa.compose(frame.cmd, frameBindGroup,
                                   blitBindGroups[postFx.exposureSide()]);
            }
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "temporalAa" };
            temporalAa.resolve(frame.cmd, frameBindGroup);
        }
        if (temporalActive && tuning.localExposure) {
            render::GpuProbe::Scope gpu { gpuProbe, frame.device,
                                          "localExpo" };
            localExposure.record(frame.cmd, frameBindGroup);
        }
        frameCapture.record(frame.device, frame.cmd, frameBindGroup,
                            temporalActive
                                ? std::optional { temporalAa.side() }
                                : std::nullopt);
        render::GpuProbe::Scope gpu { gpuProbe, frame.device, "composite" };
        // Tonemap composite: HDR scene -> filmic curve -> gamma -> backbuffer.
        frame.cmd.beginRenderPass({ .loadOp = rhi::LoadOp::DontCare,
                                    .depthLoadOp = rhi::LoadOp::DontCare });
        if (temporalActive) {
            temporalAa.present(frame.cmd, frameBindGroup);
        } else {
            frame.cmd.setPipeline(blitPipeline);
            frame.cmd.setBindGroup(0, frameBindGroup); // FrameUbo (uPostInfo)
            // The side the adaptation pass just wrote.
            frame.cmd.setBindGroup(1, blitBindGroups[postFx.exposureSide()]);
            frame.cmd.draw(3);
        }
        // GI debug raymarch of a clip volume over the frame.
        if (mounted.gi) {
            radianceCascades.drawDebug(frame.cmd, frameBindGroup);
        }
        // The game UI composes over the tonemapped scene,
        // under the dev ImGui layer.
        if (view.inPassUi) {
            view.inPassUi(frame.cmd, frame.device, frame.width,
                          frame.height);
        }
        frame.cmd.endRenderPass();
    } else if (view.inPassUi) {
        frame.cmd.beginRenderPass({ .loadOp = rhi::LoadOp::Load,
                                    .depthLoadOp = rhi::LoadOp::DontCare });
        view.inPassUi(frame.cmd, frame.device, frame.width, frame.height);
        frame.cmd.endRenderPass();
    }
}

// The GI chain's per-frame recording (docs/RENDERING.md):
// gathers the injection lists (props, NPCs, vegetation, lights) and
// records inject/build/extend/merge. Called from render() at its
// historical post-CSM slot, or at the END of the frame when the GI is
// pipelined (docs/RENDERING.md PG2).
void WorldRenderer::recordGiUpdate(engine::FrameContext& frame,
                                       const render::RenderSnapshot& snapshot,
                                       const RenderView& view,
                                       const render::FrameUniforms& uniforms,
                                       bool clustered) {
    const render::Camera3D& camera = view.camera;
        // Props/kits as world AABBs (v1 box occlusion — assumed
        // stylized), NPCs as capsuloid boxes, the frame's local lights.
        rcBoxes.clear();
        rcLights.clear();
        const f32 clipHalf = static_cast<f32>(radianceCascades.tuning
                                                  .resolution) *
                             radianceCascades.tuning.coarseVoxel * 0.5f;
        const Vec3 clipMin = camera.position - Vec3 { clipHalf };
        const Vec3 clipMax = camera.position + Vec3 { clipHalf };
        for (const auto& mesh : snapshot.meshes) {
            if (rcBoxes.size() >= render::RadianceCascades::kMaxBoxes) {
                break;
            }
            if (!mesh.giOccluder) {
                continue; // viewmodel: no self-shadowing GI box
            }
            const render::MeshCache::CpuMesh* cpu =
                view.meshCache ? view.meshCache->cpuMesh(mesh.model)
                               : nullptr;
            if (!cpu) {
                continue; // not resident yet — next inject picks it up
            }
            Vec3 lo;
            Vec3 hi;
            instanceWorldBounds(mesh.transform, *cpu, lo, hi);
            if (glm::any(glm::lessThan(hi, clipMin)) ||
                glm::any(glm::greaterThan(lo, clipMax))) {
                continue; // outside the coarse clip
            }
            // Albedo proxy: the material tint over a mid gray (real splat
            // colors never leave the mesh shader); emissive feeds the GI.
            rcBoxes.push_back(
                { { lo, 1.0f },
                  { hi, 0.0f },
                  { Vec3 { mesh.tint } * 0.35f, mesh.emissive } });
        }
        for (const auto& npc : snapshot.skinned) {
            if (rcBoxes.size() >= render::RadianceCascades::kMaxBoxes) {
                break;
            }
            const Vec3 feet { npc.transform[3] };
            rcBoxes.push_back({ { feet - Vec3 { 0.4f, 0.0f, 0.4f }, 1.0f },
                                { feet + Vec3 { 0.4f, 1.8f, 0.4f }, 0.0f },
                                { Vec3 { 0.10f }, 0.0f } });
        }
        // The vegetation joins the GI
        // volume — forests get green bounce and canopy sky occlusion.
        // Trees inject their CANOPY as a semi-transparent green box (the
        // march filters through, soft light under the crowns); rocks and
        // bushes as small solid/soft boxes. Nearest chunks first, capped
        // by the shared box budget.
        if (mounted.vegetation && !view.interiorMode) {
            vegGiProps.clear();
            vegetation.collectGiProps(
                camera.position, clipHalf, vegGiProps,
                render::RadianceCascades::kMaxBoxes - rcBoxes.size());
            for (const auto& prop : vegGiProps) {
                const f32 s = prop.scale;
                const Vec3 p = prop.position;
                switch (prop.kind) {
                case 0: // tree canopy (leaf-green, filters light)
                    // PER-VOXEL opacity: realistic-scale canopies span
                    // tens of voxels, and the march multiplies
                    // (1 - opacity) per voxel — anything high saturates
                    // to a pitch-black lid. 0.12 leaves ~20% of the sky
                    // under a dense crown. hand-tuned.
                    rcBoxes.push_back(
                        { { p + Vec3 { -2.2f * s, 2.2f * s, -2.2f * s },
                            0.12f },
                          { p + Vec3 { 2.2f * s, 5.8f * s, 2.2f * s },
                            0.0f },
                          { Vec3 { 0.055f, 0.115f, 0.032f }, 0.0f } });
                    break;
                case 1: // rock
                    rcBoxes.push_back(
                        { { p + Vec3 { -1.1f * s, 0.0f, -1.1f * s }, 1.0f },
                          { p + Vec3 { 1.1f * s, 1.6f * s, 1.1f * s },
                            0.0f },
                          { Vec3 { 0.17f, 0.16f, 0.15f }, 0.0f } });
                    break;
                default: // bush
                    rcBoxes.push_back(
                        { { p + Vec3 { -0.9f * s, 0.0f, -0.9f * s }, 0.8f },
                          { p + Vec3 { 0.9f * s, 1.2f * s, 0.9f * s },
                            0.0f },
                          { Vec3 { 0.050f, 0.105f, 0.030f }, 0.0f } });
                    break;
                }
            }
        }
        // Sun-linked emitters carry the live sun into the GI field too —
        // same color/gate as the direct path above.
        const f32 sunGate =
            glm::smoothstep(0.05f, 0.20f, shadowSunDirection.y);
        for (const auto& light : snapshot.lights) {
            const Vec3 color = light.sunLinked
                                   ? Vec3 { uniforms.sunColor }
                                   : light.color;
            f32 intensity = light.intensity;
            if (light.sunLinked) {
                intensity *= sunGate *
                             glm::smoothstep(
                                 0.15f, 0.40f,
                                 glm::dot(-shadowSunDirection,
                                          glm::normalize(light.direction))) *
                             aboveBuried(light.position.y, view.buriedBelowY);
            }
            // §5.1 re-contract: clustered direct reaches EVERY surface,
            // so a normal light's splat drops to its bounce share —
            // full splat would light the ground twice. rcOnly lights
            // keep it all (the field is their lighting). EXTERIOR only:
            // interiors draw no terrain/grass/trees, so clustered adds
            // no new direct receiver there — the tuned interior look
            // keeps its full splat.
            if (clustered && !light.rcOnly && !view.interiorMode) {
                intensity *= radianceCascades.tuning.lightSplatBounce;
            }
            rcLights.push_back({ { light.position, light.radius },
                                 { color * intensity, 0.0f } });
        }
        radianceCascades.update(frame.device, frame.cmd, terrain.params,
                                camera.position, rcBoxes, rcLights,
                                /*bakeTerrain=*/!view.interiorMode,
                                frameBindGroup,
                                shadows.receiverBindGroup(),
                                terrainLightMap.bindGroup(), &frame.device,
                                &gpuProbe);
}

} // namespace render
