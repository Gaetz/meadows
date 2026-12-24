#pragma once

#include "engine/core/Defines.hpp"
#include "engine/render/WatchedPipeline.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

// The broad brightness of each part of the picture, for the local exposure
// (local_exposure.glsl): a bilateral grid filled from the finished scene and
// smoothed, two small compute passes. Whoever shows the picture reads grid().
class LocalExposure {
public:
    void create(rhi::Device& device, ShaderLibrary& shaders);
    void destroy(rhi::Device& device);
    void refreshPipelines(rhi::Device& device, ShaderLibrary& shaders);
    // The picture it reads; call when that texture is (re)created.
    void bindScene(rhi::Device& device, rhi::TextureHandle composed);
    void record(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup);

    bool ready() const { return sceneGroup.id() != 0; }
    // Black texture on a device without compute: the shader then does nothing.
    rhi::TextureHandle grid() const { return smooth; }
    rhi::SamplerHandle sampler() const { return linearSampler; }

private:
    rhi::UniqueSampler linearSampler;
    rhi::UniqueTexture raw;
    rhi::UniqueTexture smooth;
    rhi::UniqueBindGroup sceneGroup;
    rhi::UniqueBindGroup blurGroup;
    WatchedPipeline gridPipeline;
    WatchedPipeline blurPipeline;
};

} // namespace render
