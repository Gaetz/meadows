#include "engine/render/landscape/FxRenderer.hpp"

#include "engine/rhi/FrameContext.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/render/PipelinePresets.hpp"

namespace render {

namespace {
constexpr const char* kShader = "fxparticle";
constexpr const char* kFlameShader = "fxflame";
constexpr const char* kHazeShader = "fxhaze";
constexpr const char* kTrailShader = "fxtrail";
constexpr u32 kMinCapacity = 1024;
// The batches are uploaded inside the main pass, where the write goes
// straight to memory the previous frames' draws may still be reading: each
// frame has a slice of its own, one more of them than frames in flight.
constexpr u32 kSlices = 3;
} // namespace

void FxRenderer::create(rhi::Device& device, ShaderLibrary& shaders) {
    shaders.load(kShader, { render::kFrameUbo });
    shaders.load(kFlameShader, { render::kFrameUbo },
                 { { "uFlameSheet", 3 }, { "uSceneDepth", 1 } });
    shaders.load(kHazeShader, { render::kFrameUbo }, { { "uSceneColor", 0 } });
    shaders.load(kTrailShader, { render::kFrameUbo });
    sheetSampler = { device, device.createSampler({}) }; // linear clamp
    ensurePipelines(device, shaders);
}

void FxRenderer::destroy(rhi::Device&) {
    alphaPipeline.reset();
    additivePipeline.reset();
    flamePipeline.reset();
    hazePipeline.reset();
    trailPipeline.reset();
    sheetGroup.reset();
    sheetSampler.reset();
    boundSheet = {};
    group.reset();
    instances.reset();
    capacity = 0;
}

void FxRenderer::ensurePipelines(rhi::Device& device,
                                 ShaderLibrary& shaders) {
    const auto make = [&](rhi::BlendMode blend, const char* shader) {
        return device.createPipeline(
            { .shader = shaders.get(shader),
              .blend = blend,
              // Transparents: tested against the opaques, never writing.
              .depth = render::kDepthReadOnly,
              .cull = rhi::CullMode::None,
              // ivec4 uFxBase: this batch's first particle in the shared SSBO.
              .pushConstantSize = 16 });
    };
    alphaPipeline.ensure(device, shaders, [&] {
        return make(rhi::BlendMode::Alpha, kShader);
    });
    additivePipeline.ensure(device, shaders, [&] {
        return make(rhi::BlendMode::Additive, kShader);
    });
    flamePipeline.ensure(device, shaders, [&] {
        return make(rhi::BlendMode::Alpha, kFlameShader);
    });
    hazePipeline.ensure(device, shaders, [&] {
        return make(rhi::BlendMode::Alpha, kHazeShader);
    });
    trailPipeline.ensure(device, shaders, [&] {
        return make(rhi::BlendMode::Alpha, kTrailShader);
    });
}

void FxRenderer::drawBatch(engine::FrameContext& frame,
                           const vector<FxInstance>& batch, u32 baseInstance,
                           rhi::PipelineHandle pipeline,
                           rhi::BindGroupHandle frameGroup,
                           rhi::BindGroupHandle sheet,
                           rhi::BindGroupHandle scene) {
    if (batch.empty()) {
        return;
    }
    frame.cmd.setPipeline(pipeline);
    // The batch's slice was already uploaded; the shader offsets into it.
    // Rewriting the SSBO between the two draws would read back the LAST
    // batch on Vulkan (recorded draws share the buffer's final contents).
    const i32 push[4] = { static_cast<i32>(baseInstance), 0, 0, 0 };
    frame.cmd.setPushConstants(push, sizeof(push));
    frame.cmd.setBindGroup(0, frameGroup);
    frame.cmd.setBindGroup(1, group);
    // After the pipeline, like every group of a draw's own: the pass-wide
    // groups share these units, and win when a pipeline is set
    // (CommandBuffer::setBindGroup).
    if (sheet.id != 0) {
        frame.cmd.setBindGroup(2, sheet);
    }
    if (scene.id != 0) {
        frame.cmd.setBindGroup(3, scene);
    }
    frame.cmd.draw(static_cast<u32>(batch.size()) * 6);
}

void FxRenderer::draw(engine::FrameContext& frame, ShaderLibrary& shaders,
                      rhi::BindGroupHandle frameGroup,
                      const vector<FxInstance>& alpha,
                      const vector<FxInstance>& additive,
                      const vector<FxInstance>& flames,
                      const vector<FxInstance>& haze,
                      const vector<FxInstance>& trails,
                      rhi::TextureHandle flameSheet,
                      rhi::BindGroupHandle sceneGroup) {
    if (alpha.empty() && additive.empty() && flames.empty() &&
        haze.empty() && trails.empty()) {
        return;
    }
    ensurePipelines(frame.device, shaders);
    if (!flames.empty() && flameSheet.id != 0 &&
        (sheetGroup.id() == 0 || boundSheet.id != flameSheet.id)) {
        sheetGroup = { frame.device, frame.device.createBindGroup(
            { .entries = { { .binding = 3,
                             .texture = flameSheet,
                             .sampler = sheetSampler } } }) };
        boundSheet = flameSheet;
    }
    // The batches live in the SSBO at once (alpha, additive, flames), so
    // it is written ONCE per frame and never rewritten between draws.
    const u32 needed = static_cast<u32>(alpha.size() + additive.size() +
                                        flames.size() + haze.size() +
                                        trails.size());
    if (needed > capacity || instances.id() == 0) {
        capacity = glm::max(needed, kMinCapacity);
        instances = { frame.device, frame.device.createBuffer(
            { .usage = rhi::BufferUsage::Storage,
              .size = kSlices * capacity * sizeof(FxInstance),
              .dynamic = true },
            nullptr) };
        group = { frame.device, frame.device.createBindGroup(
            { .entries = { { .binding = 2,
                             .buffer = instances,
                             .storage = true } } }) };
    }
    slice = (slice + 1) % kSlices;
    const size_t base = static_cast<size_t>(slice) * capacity;
    // One upload for every batch, before any draw is recorded.
    if (!alpha.empty()) {
        frame.device.updateBuffer(instances, alpha.data(),
                                  alpha.size() * sizeof(FxInstance),
                                  base * sizeof(FxInstance));
    }
    if (!additive.empty()) {
        frame.device.updateBuffer(instances, additive.data(),
                                  additive.size() * sizeof(FxInstance),
                                  (base + alpha.size()) * sizeof(FxInstance));
    }
    if (!flames.empty()) {
        frame.device.updateBuffer(
            instances, flames.data(), flames.size() * sizeof(FxInstance),
            (base + alpha.size() + additive.size()) * sizeof(FxInstance));
    }
    if (!haze.empty()) {
        frame.device.updateBuffer(
            instances, haze.data(), haze.size() * sizeof(FxInstance),
            (base + alpha.size() + additive.size() + flames.size()) *
                sizeof(FxInstance));
    }
    const size_t trailBase =
        base + alpha.size() + additive.size() + flames.size() + haze.size();
    if (!trails.empty()) {
        frame.device.updateBuffer(instances, trails.data(),
                                  trails.size() * sizeof(FxInstance),
                                  trailBase * sizeof(FxInstance));
    }
    // Alpha first, far-to-near (the caller sorted); flames (alpha too,
    // sorted) next; additive last — order-free over the blended layers.
    drawBatch(frame, alpha, static_cast<u32>(base), alphaPipeline,
              frameGroup);
    // `sceneGroup` is the pre-fx scene snapshot (the water pass's group): its
    // depth (unit 1) fades the flames where they cross the ground, its colour
    // (unit 0) is what the haze refracts.
    drawBatch(frame, flames, static_cast<u32>(base + alpha.size() + additive.size()),
              // Flames need their sheet; without one they are plain sprites.
              flameSheet.id != 0 ? flamePipeline : alphaPipeline, frameGroup,
              flameSheet.id != 0 ? sheetGroup.get() : rhi::BindGroupHandle {},
              sceneGroup);
    if (sceneGroup.id != 0) { // no snapshot (GL without copies): no haze
        drawBatch(frame, haze,
                  static_cast<u32>(base + alpha.size() + additive.size() +
                                   flames.size()),
                  hazePipeline, frameGroup, {}, sceneGroup);
    }
    drawBatch(frame, additive, static_cast<u32>(base + alpha.size()),
              additivePipeline, frameGroup);
    // The nearest thing there is: over all of them.
    drawBatch(frame, trails, static_cast<u32>(trailBase), trailPipeline,
              frameGroup);
}

} // namespace render
