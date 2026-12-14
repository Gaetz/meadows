#pragma once

#include "engine/core/Defines.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

class ShaderLibrary;

// Development capture of the rendered frame to a PNG file, read back from
// the GPU targets — never from the screen, so it records the game's own
// picture whatever window is in front. One request at a time: request(),
// then record() runs the capture pass on the next frame and the file is
// written a few frames later (the readback blocks once). The picture is an
// approximation of the tonemap composite (frame_capture.comp). Gated on
// compute support.
class FrameCapture {
public:
    static constexpr u32 kWidth = 960;
    static constexpr u32 kHeight = 540;

    void create(rhi::Device& device, ShaderLibrary& shaders);
    void destroy(rhi::Device& device);
    // The targets the capture reads; call whenever they are (re)created.
    void bindTargets(rhi::Device& device, rhi::TextureHandle sceneColor,
                     rhi::TextureHandle skyClouds, rhi::SamplerHandle sampler);

    // False when a capture is pending or the feature is unavailable.
    bool request(const str& path);
    // Once per frame, outside a render pass, after the scene target is
    // complete.
    void record(rhi::Device& device, rhi::CommandBuffer& cmd);

private:
    enum class State : u8 { Idle, Requested, Reading };

    rhi::UniquePipeline pipeline;
    rhi::UniqueBuffer buffer;
    rhi::UniqueBindGroup group;
    State state { State::Idle };
    u32 framesToRead { 0 };
    str path;
};

} // namespace render
