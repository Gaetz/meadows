#include "engine/render/landscape/FrameCapture.hpp"

#include "engine/core/Log.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include <stb_image_write.h>

namespace render {

namespace {
constexpr const char* kCaptureShader = "frame_capture";
constexpr u64 kBytes =
    static_cast<u64>(FrameCapture::kWidth) * FrameCapture::kHeight * 4;
// The driver runs a frame or two deep: read once the pass has surely run.
constexpr u32 kReadDelayFrames = 6;
} // namespace

void FrameCapture::create(rhi::Device& device, ShaderLibrary& shaders) {
    if (!device.caps().computeShaders) {
        return;
    }
    shaders.loadCompute(kCaptureShader);
    pipeline = { device, device.createComputePipeline(
        { shaders.get(kCaptureShader) }) };
    buffer = { device, device.createBuffer(
        { .usage = rhi::BufferUsage::Storage,
          .size = kBytes,
          .readback = true },
        nullptr) };
}

void FrameCapture::destroy(rhi::Device& device) {
    (void)device;
    *this = FrameCapture {};
}

void FrameCapture::bindTargets(rhi::Device& device,
                               rhi::TextureHandle sceneColor,
                               rhi::TextureHandle skyClouds,
                               rhi::SamplerHandle sampler) {
    group.reset();
    if (buffer.get().id == 0 || sceneColor.id == 0 || skyClouds.id == 0) {
        return;
    }
    group = { device, device.createBindGroup(
        { .entries = { { .binding = 0,
                         .texture = sceneColor,
                         .sampler = sampler },
                       { .binding = 7,
                         .texture = skyClouds,
                         .sampler = sampler },
                       { .binding = 3,
                         .buffer = buffer.get(),
                         .storage = true } } }) };
}

bool FrameCapture::request(const str& filePath) {
    if (state != State::Idle || pipeline.get().id == 0) {
        return false;
    }
    path = filePath;
    state = State::Requested;
    return true;
}

void FrameCapture::record(rhi::Device& device, rhi::CommandBuffer& cmd) {
    switch (state) {
    case State::Idle:
        return;
    case State::Requested:
        if (group.get().id == 0) {
            return; // targets not there yet: keep the request
        }
        cmd.setPipeline(pipeline.get());
        cmd.setBindGroup(1, group.get());
        cmd.dispatch((kWidth + 7) / 8, (kHeight + 7) / 8, 1);
        cmd.memoryBarrier();
        framesToRead = kReadDelayFrames;
        state = State::Reading;
        return;
    case State::Reading: {
        if (--framesToRead > 0) {
            return;
        }
        vector<u8> pixels(kBytes);
        device.readBuffer(buffer.get(), pixels.data(), kBytes);
        const bool written =
            stbi_write_png(path.c_str(), static_cast<int>(kWidth),
                           static_cast<int>(kHeight), 4, pixels.data(),
                           static_cast<int>(kWidth * 4)) != 0;
        if (written) {
            LOG_INFO("Frame capture written: {}", path);
        } else {
            LOG_ERROR("Frame capture: could not write {}", path);
        }
        state = State::Idle;
        return;
    }
    }
}

} // namespace render
