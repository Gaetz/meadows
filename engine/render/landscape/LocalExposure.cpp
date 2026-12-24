#include "engine/render/landscape/LocalExposure.hpp"

#include "engine/render/PipelinePresets.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

namespace {

constexpr const char* kGridShader = "local_exposure_grid";
constexpr const char* kBlurShader = "local_exposure_blur";
// Mirrors local_exposure.glsl.
constexpr u32 kWidth = 32;
constexpr u32 kHeight = 18;
constexpr u32 kDepth = 16;

} // namespace

void LocalExposure::create(rhi::Device& device, ShaderLibrary& shaders) {
    if (!device.caps().computeShaders || !device.caps().volumeTextures) {
        return;
    }
    linearSampler = { device, device.createSampler({}) };
    const auto volume = [&] {
        return rhi::UniqueTexture { device, device.createTexture(
            { .width = kWidth,
              .height = kHeight,
              .depth = kDepth,
              .format = rhi::TextureFormat::RGBA16F,
              .filter = rhi::FilterMode::Linear },
            nullptr) };
    };
    raw = volume();
    smooth = volume();
    shaders.loadCompute(kGridShader, { kFrameUbo }, { { "uScene", 0 } });
    shaders.loadCompute(kBlurShader, {}, { { "uRawGrid", 0 } });
    blurGroup = { device, device.createBindGroup(
        { .entries = { { .binding = 0,
                         .texture = raw,
                         .sampler = linearSampler },
                       { .binding = 12,
                         .texture = smooth,
                         .storageImage = true } } }) };
    refreshPipelines(device, shaders);
}

void LocalExposure::destroy(rhi::Device& device) {
    (void)device; // the Unique handles free through it
    *this = LocalExposure {};
}

void LocalExposure::refreshPipelines(rhi::Device& device,
                                     ShaderLibrary& shaders) {
    if (raw.id() == 0) {
        return;
    }
    gridPipeline.ensure(device, shaders, [&] {
        return device.createComputePipeline({ shaders.get(kGridShader) });
    });
    blurPipeline.ensure(device, shaders, [&] {
        return device.createComputePipeline({ shaders.get(kBlurShader) });
    });
}

void LocalExposure::bindScene(rhi::Device& device,
                              rhi::TextureHandle composed) {
    if (raw.id() == 0) {
        return;
    }
    sceneGroup = { device, device.createBindGroup(
        { .entries = { { .binding = 0,
                         .texture = composed,
                         .sampler = linearSampler },
                       { .binding = 12,
                         .texture = raw,
                         .storageImage = true } } }) };
}

void LocalExposure::record(rhi::CommandBuffer& cmd,
                           rhi::BindGroupHandle frameBindGroup) {
    if (!ready()) {
        return;
    }
    cmd.setPipeline(gridPipeline);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.setBindGroup(1, sceneGroup);
    cmd.dispatch(kWidth, kHeight, 1);
    cmd.memoryBarrier(rhi::BarrierStage_Compute);
    cmd.setPipeline(blurPipeline);
    cmd.setBindGroup(1, blurGroup);
    cmd.dispatch(kWidth / 4, (kHeight + 3) / 4, kDepth / 4);
    cmd.memoryBarrier(rhi::BarrierStage_Fragment | rhi::BarrierStage_Compute);
}

} // namespace render
