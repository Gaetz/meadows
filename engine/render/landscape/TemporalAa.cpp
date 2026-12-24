#include "engine/render/landscape/TemporalAa.hpp"

#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/render/Camera3D.hpp"
#include "engine/render/PipelinePresets.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

namespace {

constexpr const char* kComposeShader = "compose";
constexpr const char* kResolveShader = "temporal_aa";
constexpr const char* kPresentShader = "present";

// std140 mirror of temporal_aa.frag's TemporalAaUbo.
struct TemporalAaUniforms {
    Mat4 reproject { 1.0f };
    Vec4 size { 1.0f };
    Vec4 blend { 0.0f };
};

f32 halton(u32 index, u32 base) {
    f32 result = 0.0f;
    f32 fraction = 1.0f;
    for (; index > 0; index /= base) {
        fraction /= static_cast<f32>(base);
        result += fraction * static_cast<f32>(index % base);
    }
    return result;
}

} // namespace

Vec2 TemporalAa::jitter(u32 index, f32 renderScale) {
    // Eight samples for a pixel of the window, whatever the scene's own size.
    const f32 area = 1.0f / glm::max(renderScale * renderScale, 0.1f);
    const u32 length = static_cast<u32>(std::ceil(8.0f * area));
    const u32 step = index % length + 1;
    return { halton(step, 2) - 0.5f, halton(step, 3) - 0.5f };
}

TemporalAa::View TemporalAa::viewOf(const Camera3D& camera, f32 aspect) {
    Camera3D atOrigin = camera;
    atOrigin.position = Vec3 { 0.0f };
    return { glm::dmat4 { camera.proj(aspect) } * glm::dmat4 { atOrigin.view() },
             glm::dvec3 { camera.position } };
}

Mat4 TemporalAa::reprojection(const View& now, const View& before) {
    return Mat4 { before.rotationProjection *
                  glm::translate(glm::dmat4 { 1.0 }, now.eye - before.eye) *
                  glm::inverse(now.rotationProjection) };
}

void TemporalAa::create(rhi::Device& device, ShaderLibrary& shaders) {
    linearSampler = { device, device.createSampler({}) };
    nearestSampler = { device, device.createSampler(
        { .minFilter = rhi::FilterMode::Nearest,
          .magFilter = rhi::FilterMode::Nearest }) };
    ubo = { device, device.createBuffer(
        { .usage = rhi::BufferUsage::Uniform,
          .size = sizeof(TemporalAaUniforms),
          .dynamic = true },
        nullptr) };
    shaders.load(kComposeShader, { kFrameUbo },
                 { { "uSceneColor", 0 }, { "uBloom", 1 }, { "uGodRays", 2 },
                   { "uVolumetric", 3 }, { "uMist", 4 }, { "uExposure", 5 },
                   { "uContact", 6 }, { "uSkyClouds", 7 },
                   { "uSceneDepth", 8 }, { "uSsao", 9 },
                   { "uScreenGi", 10 } },
                 "fullscreen");
    shaders.load(kResolveShader, { kFrameUbo, { "TemporalAaUbo", 2 } },
                 { { "uScene", 0 }, { "uHistory", 1 }, { "uSceneDepth", 2 },
                   { "uVelocity", 3 } },
                 "fullscreen");
    shaders.load(kPresentShader, { kFrameUbo }, { { "uResolved", 0 }, { "uExposureGrid", 1 } },
                 "fullscreen");
    refreshPipelines(device, shaders);
}

void TemporalAa::destroy(rhi::Device& device) {
    (void)device; // the Unique handles free through it
    TemporalAa fresh;
    fresh.newShare = newShare;
    fresh.colourRange = colourRange;
    fresh.sharpening = sharpening;
    *this = std::move(fresh);
}

void TemporalAa::refreshPipelines(rhi::Device& device,
                                  ShaderLibrary& shaders) {
    composePipeline.ensure(device, shaders, [&] {
        return device.createPipeline({ .shader = shaders.get(kComposeShader) });
    });
    resolvePipeline.ensure(device, shaders, [&] {
        return device.createPipeline({ .shader = shaders.get(kResolveShader) });
    });
    presentPipeline.ensure(device, shaders, [&] {
        return device.createPipeline({ .shader = shaders.get(kPresentShader),
                                       .pushConstantSize = sizeof(Vec4) });
    });
}

void TemporalAa::releaseTargets() {
    for (u32 i = 0; i < 2; ++i) {
        resolveGroup[i].reset();
        presentGroup[i].reset();
        resolveFb[i].reset();
        resolved[i].reset();
    }
    velocityFb.reset();
    velocity.reset();
    composedFb.reset();
    composed.reset();
    historyFrames = 0;
}

void TemporalAa::resize(rhi::Device& device, u32 sceneWidth, u32 sceneHeight,
                        u32 windowWidth, u32 windowHeight,
                        rhi::TextureHandle sceneDepth,
                        rhi::TextureHandle sceneDepthCopy,
                        rhi::TextureHandle exposureGrid) {
    releaseTargets();
    sizes = { static_cast<f32>(sceneWidth), static_cast<f32>(sceneHeight),
              static_cast<f32>(windowWidth), static_cast<f32>(windowHeight) };
    const auto target = [&](u32 width, u32 height) {
        return rhi::UniqueTexture { device, device.createTexture(
            { .width = width,
              .height = height,
              .format = rhi::TextureFormat::RGBA16F,
              .filter = rhi::FilterMode::Linear,
              .usage = rhi::TextureUsage_Sampled |
                       rhi::TextureUsage_RenderAttachment },
            nullptr) };
    };
    composed = target(sceneWidth, sceneHeight);
    composedFb = { device, device.createFramebuffer(
        { .colorAttachments = { { .texture = composed } } }) };
    velocity = target(sceneWidth, sceneHeight);
    velocityFb = { device, device.createFramebuffer(
        { .colorAttachments = { { .texture = velocity } },
          .depthAttachment = { .texture = sceneDepth } }) };
    for (u32 i = 0; i < 2; ++i) {
        resolved[i] = target(windowWidth, windowHeight);
        resolveFb[i] = { device, device.createFramebuffer(
            { .colorAttachments = { { .texture = resolved[i] } } }) };
    }
    for (u32 i = 0; i < 2; ++i) {
        resolveGroup[i] = { device, device.createBindGroup(
            { .entries = { { .binding = 0,
                             .texture = composed,
                             .sampler = nearestSampler },
                           { .binding = 1,
                             .texture = resolved[1 - i],
                             .sampler = linearSampler },
                           { .binding = 2,
                             .texture = sceneDepthCopy,
                             .sampler = nearestSampler },
                           { .binding = 3,
                             .texture = velocity,
                             .sampler = nearestSampler },
                           { .binding = 2, .buffer = ubo } } }) };
        presentGroup[i] = { device, device.createBindGroup(
            { .entries = { { .binding = 0,
                             .texture = resolved[i],
                             .sampler = nearestSampler },
                           { .binding = 1,
                             .texture = exposureGrid,
                             .sampler = linearSampler } } }) };
    }
}

void TemporalAa::beginFrame(rhi::Device& device, const View& view) {
    before = now;
    now = view;
    // A jump of the eye is a cut: nothing of the last picture is in this one.
    if (glm::distance(now.eye, before.eye) > 10.0) {
        historyFrames = 0;
    }
    const TemporalAaUniforms uniforms {
        reprojection(now, before),
        sizes,
        { historyFrames > 0 ? 1.0f : 0.0f, newShare, colourRange, 0.0f }
    };
    device.updateBuffer(ubo, &uniforms, sizeof(uniforms), 0);
}

Mat4 TemporalAa::previousClip(const Mat4& model, bool fromEye) const {
    glm::dmat4 placed { model };
    if (!fromEye) {
        placed = glm::translate(glm::dmat4 { 1.0 }, -before.eye) * placed;
    }
    return Mat4 { before.rotationProjection * placed };
}

void TemporalAa::beginVelocity(rhi::CommandBuffer& cmd) const {
    cmd.beginRenderPass({ .framebuffer = velocityFb,
                          .loadOp = rhi::LoadOp::Clear,
                          .clearColor = { 0.0f, 0.0f, 0.0f, 0.0f },
                          .depthLoadOp = rhi::LoadOp::Load });
}

void TemporalAa::compose(rhi::CommandBuffer& cmd,
                         rhi::BindGroupHandle frameBindGroup,
                         rhi::BindGroupHandle composeGroup) {
    cmd.beginRenderPass({ .framebuffer = composedFb,
                          .loadOp = rhi::LoadOp::DontCare,
                          .depthLoadOp = rhi::LoadOp::DontCare });
    cmd.setPipeline(composePipeline);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.setBindGroup(1, composeGroup);
    cmd.draw(3);
    cmd.endRenderPass();
}

void TemporalAa::resolve(rhi::CommandBuffer& cmd,
                         rhi::BindGroupHandle frameBindGroup) {
    current = 1 - current;
    cmd.beginRenderPass({ .framebuffer = resolveFb[current],
                          .loadOp = rhi::LoadOp::DontCare,
                          .depthLoadOp = rhi::LoadOp::DontCare });
    cmd.setPipeline(resolvePipeline);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.setBindGroup(1, resolveGroup[current]);
    cmd.draw(3);
    cmd.endRenderPass();
    ++historyFrames;
}

void TemporalAa::present(rhi::CommandBuffer& cmd,
                         rhi::BindGroupHandle frameBindGroup) {
    const Vec4 push { sharpening, 0.0f, 0.0f, 0.0f };
    cmd.setPipeline(presentPipeline);
    cmd.setBindGroup(0, frameBindGroup);
    cmd.setBindGroup(1, presentGroup[current]);
    cmd.setPushConstants(&push, sizeof(push));
    cmd.draw(3);
}

} // namespace render
