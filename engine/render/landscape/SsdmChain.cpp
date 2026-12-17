#include "engine/render/landscape/SsdmChain.hpp"

#include <algorithm>

#include <glm/glm.hpp>

#include "engine/render/GpuProbe.hpp"
#include "engine/render/PipelinePresets.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

namespace {
constexpr const char* kFullscreenVert = "fullscreen";
constexpr const char* kFlowShader = "ssdm_flow";
constexpr const char* kBounds1Shader = "ssdm_bounds1";
constexpr const char* kBoundsDownShader = "ssdm_bounds_down";
constexpr const char* kResolveShader = "ssdm_resolve";
constexpr const char* kResolveHalfShader = "ssdm_resolve_half";
constexpr const char* kUpsampleShader = "ssdm_upsample";
constexpr const char* kClearShader = "ssdm_scatter_clear";
constexpr const char* kDepthShader = "ssdm_scatter_depth";
constexpr const char* kPickShader = "ssdm_scatter_pick";
constexpr const char* kResolveScatterShader = "ssdm_resolve_scatter";
constexpr const char* kResolveScatterHalfShader = "ssdm_resolve_scatter_half";
} // namespace

void SsdmChain::create(rhi::Device& device, ShaderLibrary& shaders) {
    scatterAvailable = device.caps().computeShaders;
    scatter = scatterAvailable;
    if (scatterAvailable) {
        for (const char* name : { kClearShader, kDepthShader, kPickShader }) {
            shaders.loadCompute(name, {}, { { "uFlow", 2 } });
        }
        for (const char* name :
             { kResolveScatterShader, kResolveScatterHalfShader }) {
            shaders.load(name, { render::kFrameUbo },
                         { { "uSceneColor", 0 },
                           { "uSceneDepth", 1 },
                           { "uFlow", 2 } },
                         kFullscreenVert);
        }
    }
    shaders.load(kFlowShader, { render::kFrameUbo },
                 { { "uSceneColor", 0 }, { "uSceneDepth", 1 } },
                 kFullscreenVert);
    shaders.load(kBounds1Shader, { render::kFrameUbo }, { { "uFlow", 0 } },
                 kFullscreenVert);
    shaders.load(kBoundsDownShader, { render::kFrameUbo },
                 { { "uPrev", 0 } }, kFullscreenVert);
    shaders.load(kResolveHalfShader, { render::kFrameUbo },
                 { { "uSceneColor", 0 },
                   { "uSceneDepth", 1 },
                   { "uFlow", 2 },
                   { "uBounds1", 4 },
                   { "uBounds2", 5 },
                   { "uBounds3", 6 },
                   { "uBounds4", 7 } },
                 kFullscreenVert);
    shaders.load(kUpsampleShader, { render::kFrameUbo },
                 { { "uHalf", 0 }, { "uSceneColor", 1 } }, kFullscreenVert);
    shaders.load(kResolveShader, { render::kFrameUbo },
                 { { "uSceneColor", 0 },
                   { "uSceneDepth", 1 },
                   { "uFlow", 2 },
                   { "uBounds1", 4 },
                   { "uBounds2", 5 },
                   { "uBounds3", 6 },
                   { "uBounds4", 7 } },
                 kFullscreenVert);
}

void SsdmChain::destroy(rhi::Device& device) {
    // Every handle is an rhi::Unique: the resets free NOW, while the
    // device is alive (the Unique lifetime contract).
    destroyTargets(device);
    flowPipeline.reset();
    bounds1Pipeline.reset();
    downPipeline.reset();
    resolvePipeline.reset();
    resolveHalfPipeline.reset();
    upsamplePipeline.reset();
    clearPipeline.reset();
    depthPipeline.reset();
    pickPipeline.reset();
    resolveScatterPipeline.reset();
    resolveScatterHalfPipeline.reset();
}

void SsdmChain::resize(rhi::Device& device, i32 mode, u32 width, u32 height,
                       rhi::TextureHandle sceneColorCopy,
                       rhi::TextureHandle sceneDepthCopy,
                       rhi::SamplerHandle sampler) {
    const u32 chainW = mode == kFull   ? width
                       : mode == kHalf ? glm::max(width / 2, 8u)
                                       : 4u;
    const u32 chainH = mode == kFull   ? height
                       : mode == kHalf ? glm::max(height / 2, 8u)
                                       : 4u;
    flowTex = { device, device.createTexture(
        { .width = chainW,
          .height = chainH,
          .format = rhi::TextureFormat::RGBA16F,
          .filter = rhi::FilterMode::Nearest,
          .usage = rhi::TextureUsage_Sampled |
                   rhi::TextureUsage_RenderAttachment },
        nullptr) };
    flowFb = { device, device.createFramebuffer(
        { .colorAttachments = { { .texture = flowTex.get() } } }) };
    flowGroup = { device, device.createBindGroup(
        { .entries = { { .binding = 0,
                         .texture = sceneColorCopy,
                         .sampler = sampler },
                       { .binding = 1,
                         .texture = sceneDepthCopy,
                         .sampler = sampler } } }) };
    u32 levelW = chainW;
    u32 levelH = chainH;
    for (u32 i = 0; i < kLevels; ++i) {
        if (i == 0) {
            // Level 0 is the flow itself: the tree starts at 2x2.
            levelW = std::max(levelW / 2, 1u);
            levelH = std::max(levelH / 2, 1u);
            continue;
        }
        boundsTex[i] = { device, device.createTexture(
            { .width = levelW,
              .height = levelH,
              .format = rhi::TextureFormat::RGBA16F,
              .filter = rhi::FilterMode::Nearest,
              .usage = rhi::TextureUsage_Sampled |
                       rhi::TextureUsage_RenderAttachment },
            nullptr) };
        boundsFb[i] = { device, device.createFramebuffer(
            { .colorAttachments = { { .texture = boundsTex[i].get() } } }) };
        boundsGroup[i] = { device, device.createBindGroup(
            { .entries = { { .binding = 0,
                             .texture = i == 1 ? flowTex.get()
                                               : boundsTex[i - 1].get(),
                             .sampler = sampler } } }) };
        levelW = std::max(levelW / 2, 1u);
        levelH = std::max(levelH / 2, 1u);
    }
    resolveGroup = { device, device.createBindGroup(
        { .entries = { { .binding = 0,
                         .texture = sceneColorCopy,
                         .sampler = sampler },
                       { .binding = 1,
                         .texture = sceneDepthCopy,
                         .sampler = sampler },
                       { .binding = 2,
                         .texture = flowTex.get(),
                         .sampler = sampler },
                       { .binding = 4,
                         .texture = boundsTex[1].get(),
                         .sampler = sampler },
                       { .binding = 5,
                         .texture = boundsTex[2].get(),
                         .sampler = sampler },
                       { .binding = 6,
                         .texture = boundsTex[3].get(),
                         .sampler = sampler },
                       { .binding = 7,
                         .texture = boundsTex[4].get(),
                         .sampler = sampler } } }) };
    chainWidth = chainW;
    chainHeight = chainH;
    if (scatterAvailable) {
        const u64 bytes = u64(chainW) * chainH * sizeof(u32);
        depthKeys = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Storage, .size = bytes },
            nullptr) };
        winners = { device, device.createBuffer(
            { .usage = rhi::BufferUsage::Storage, .size = bytes },
            nullptr) };
        scatterGroup = { device, device.createBindGroup(
            { .entries = { { .binding = 2,
                             .texture = flowTex.get(),
                             .sampler = sampler },
                           { .binding = 3,
                             .buffer = depthKeys.get(),
                             .storage = true },
                           { .binding = 4,
                             .buffer = winners.get(),
                             .storage = true } } }) };
        resolveScatterGroup = { device, device.createBindGroup(
            { .entries = { { .binding = 0,
                             .texture = sceneColorCopy,
                             .sampler = sampler },
                           { .binding = 1,
                             .texture = sceneDepthCopy,
                             .sampler = sampler },
                           { .binding = 2,
                             .texture = flowTex.get(),
                             .sampler = sampler },
                           { .binding = 3,
                             .buffer = depthKeys.get(),
                             .storage = true },
                           { .binding = 4,
                             .buffer = winners.get(),
                             .storage = true } } }) };
    }
    halfTex = { device, device.createTexture(
        { .width = chainW,
          .height = chainH,
          .format = rhi::TextureFormat::RGBA16F,
          .filter = rhi::FilterMode::Linear,
          .usage = rhi::TextureUsage_Sampled |
                   rhi::TextureUsage_RenderAttachment },
        nullptr) };
    halfFb = { device, device.createFramebuffer(
        { .colorAttachments = { { .texture = halfTex.get() } } }) };
    upsampleGroup = { device, device.createBindGroup(
        { .entries = { { .binding = 0,
                         .texture = halfTex.get(),
                         .sampler = sampler },
                       { .binding = 1,
                         .texture = sceneColorCopy,
                         .sampler = sampler } } }) };
}

void SsdmChain::destroyTargets(rhi::Device& device) {
    (void)device; // the Unique wrappers free through their device
    upsampleGroup.reset();
    halfFb.reset();
    halfTex.reset();
    resolveScatterGroup.reset();
    scatterGroup.reset();
    winners.reset();
    depthKeys.reset();
    resolveGroup.reset();
    for (u32 i = 0; i < kLevels; ++i) {
        boundsGroup[i].reset();
        boundsFb[i].reset();
        boundsTex[i].reset();
    }
    flowGroup.reset();
    flowFb.reset();
    flowTex.reset();
}

void SsdmChain::ensurePipelines(rhi::Device& device,
                                const ShaderLibrary& shaders) {
    // Six fullscreen passes sharing one state, each watching its own
    // program.
    const auto pipe = [&](WatchedPipeline& p, const char* name) {
        p.ensure(device, shaders, [&] {
            return device.createPipeline({ .shader = shaders.get(name),
                                           .blend = rhi::BlendMode::Opaque });
        });
    };
    pipe(flowPipeline, kFlowShader);
    pipe(bounds1Pipeline, kBounds1Shader);
    pipe(downPipeline, kBoundsDownShader);
    pipe(resolvePipeline, kResolveShader);
    pipe(resolveHalfPipeline, kResolveHalfShader);
    pipe(upsamplePipeline, kUpsampleShader);
    if (scatterAvailable) {
        pipe(resolveScatterPipeline, kResolveScatterShader);
        pipe(resolveScatterHalfPipeline, kResolveScatterHalfShader);
        const auto compute = [&](WatchedPipeline& p, const char* name) {
            p.ensure(device, shaders, [&] {
                return device.createComputePipeline({ shaders.get(name) });
            });
        };
        compute(clearPipeline, kClearShader);
        compute(depthPipeline, kDepthShader);
        compute(pickPipeline, kPickShader);
    }
}

void SsdmChain::record(rhi::Device& device, rhi::CommandBuffer& cmd,
                       const ShaderLibrary& shaders, i32 mode,
                       rhi::FramebufferHandle sceneFb,
                       rhi::BindGroupHandle frameBindGroup,
                       GpuProbe* probe) {
    ensurePipelines(device, shaders);
    // `load` = the target keeps its content (the scene: only the
    // pixels the pass writes change).
    const auto fullscreen = [&](rhi::FramebufferHandle fb,
                                rhi::PipelineHandle pipeline,
                                rhi::BindGroupHandle group,
                                rhi::LoadOp load = rhi::LoadOp::DontCare) {
        cmd.beginRenderPass({ .framebuffer = fb,
                              .loadOp = load,
                              .depthLoadOp = load });
        cmd.setPipeline(pipeline);
        cmd.setBindGroup(0, frameBindGroup);
        cmd.setBindGroup(1, group);
        cmd.draw(3);
        cmd.endRenderPass();
    };
    {
        GpuProbe::Scope sub { probe, &device, "ssdmFlow" };
        fullscreen(flowFb.get(), flowPipeline.get(), flowGroup.get());
    }
    const bool half = mode == kHalf && halfFb.id() != 0;
    if (scatter) {
        {
            // One thread per chain pixel, three times: nothing landed,
            // the nearest depth per pixel, then its owner among the
            // sources that hold that depth.
            GpuProbe::Scope sub { probe, &device, "ssdmScatter" };
            const u32 groupsX = (chainWidth + 7) / 8;
            const u32 groupsY = (chainHeight + 7) / 8;
            cmd.setPipeline(clearPipeline.get());
            cmd.setBindGroup(0, scatterGroup.get());
            cmd.dispatch(groupsX, groupsY);
            cmd.memoryBarrier(rhi::BarrierStage_Compute);
            cmd.setPipeline(depthPipeline.get());
            cmd.setBindGroup(0, scatterGroup.get());
            cmd.dispatch(groupsX, groupsY);
            cmd.memoryBarrier(rhi::BarrierStage_Compute);
            cmd.setPipeline(pickPipeline.get());
            cmd.setBindGroup(0, scatterGroup.get());
            cmd.dispatch(groupsX, groupsY);
            cmd.memoryBarrier(rhi::BarrierStage_Fragment);
        }
        GpuProbe::Scope sub { probe, &device, "ssdmResolve" };
        if (half) {
            fullscreen(halfFb.get(), resolveScatterHalfPipeline.get(),
                       resolveScatterGroup.get());
            fullscreen(sceneFb, upsamplePipeline.get(), upsampleGroup.get(),
                       rhi::LoadOp::Load);
        } else {
            fullscreen(sceneFb, resolveScatterPipeline.get(),
                       resolveScatterGroup.get(), rhi::LoadOp::Load);
        }
        return;
    }
    {
        GpuProbe::Scope sub { probe, &device, "ssdmBounds" };
        fullscreen(boundsFb[1].get(), bounds1Pipeline.get(),
                   boundsGroup[1].get());
        for (u32 i = 2; i < kLevels; ++i) {
            fullscreen(boundsFb[i].get(), downPipeline.get(),
                       boundsGroup[i].get());
        }
    }
    GpuProbe::Scope sub { probe, &device, "ssdmResolve" };
    if (half) {
        // Half mode: resolve at chain res into the intermediate
        // (alpha = "this pixel moved"), then the edge-aware upsample
        // rewrites ONLY those pixels at full res.
        fullscreen(halfFb.get(), resolveHalfPipeline.get(),
                   resolveGroup.get());
        fullscreen(sceneFb, upsamplePipeline.get(), upsampleGroup.get(),
                   rhi::LoadOp::Load);
    } else {
        fullscreen(sceneFb, resolvePipeline.get(), resolveGroup.get(),
                   rhi::LoadOp::Load);
    }
}

} // namespace render
