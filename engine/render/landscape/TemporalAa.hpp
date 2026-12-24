#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"
#include "engine/render/WatchedPipeline.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

struct Camera3D;

// Temporal anti-aliasing and upscaling (docs/RENDERING.md §3.7). The scene is
// drawn through a view shifted by a fraction of a pixel, a new one each frame;
// the finished picture (compose.frag) is gathered over the frames into one of
// the window's size (temporal_aa.frag), then shown (present.frag). The scene
// can so be drawn at two thirds of the window and still come out sharp.
//
// What stands still is found again through its depth and the two cameras.
// What moves by itself (characters, held and moving meshes) writes its own
// motion into a velocity target first: the renderer draws them between
// beginVelocity() and endRenderPass().
class TemporalAa {
public:
    // The part of a pixel frame `index` is shifted by, in [-0.5, 0.5]²: a
    // Halton sequence, longer when each scene pixel covers more of the window.
    static Vec2 jitter(u32 index, f32 renderScale);
    // Last frame's stable clip space from this frame's, both cameras taken
    // from the eye: exact to the hundredth of a pixel kilometres from the
    // origin.
    struct View {
        glm::dmat4 rotationProjection { 1.0 };
        glm::dvec3 eye { 0.0 };
    };
    static View viewOf(const Camera3D& camera, f32 aspect);
    static Mat4 reprojection(const View& now, const View& before);

    void create(rhi::Device& device, ShaderLibrary& shaders);
    void destroy(rhi::Device& device);
    // Follows both sizes; a change drops the history.
    void resize(rhi::Device& device, u32 sceneWidth, u32 sceneHeight,
                u32 windowWidth, u32 windowHeight,
                rhi::TextureHandle sceneDepth,
                rhi::TextureHandle sceneDepthCopy,
                rhi::TextureHandle exposureGrid);
    void releaseTargets();
    void refreshPipelines(rhi::Device& device, ShaderLibrary& shaders);

    // Once a frame, before any pass is recorded.
    void beginFrame(rhi::Device& device, const View& view);
    // The matrix taking a thing's place last frame to last frame's stable
    // clip space. `fromEye` = `model` is relative to the eye.
    Mat4 previousClip(const Mat4& model, bool fromEye) const;
    void beginVelocity(rhi::CommandBuffer& cmd) const;

    // `composeGroup` = the finished picture's inputs (scene_compose.glsl).
    void compose(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup,
                 rhi::BindGroupHandle composeGroup);
    void resolve(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup);
    // Inside the caller's pass on the window.
    void present(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup);
    // The next frame starts from nothing (a cut, the effect was off).
    void forget() { historyFrames = 0; }

    // The finished picture of this frame alone, at the scene's size.
    rhi::TextureHandle composedTexture() const { return composed; }
    bool ready() const { return resolveFb[0].id() != 0; }
    // The window-size picture in linear light, exposed: what resolve() last
    // wrote. One of two, see side().
    rhi::TextureHandle result(u32 which) const { return resolved[which]; }
    u32 side() const { return current; }

    f32 newShare { 0.10f };  // of a frame in the picture
    f32 colourRange { 1.15f }; // kept of the history, standard deviations
    f32 sharpening { 0.8f };

private:
    rhi::UniqueSampler linearSampler;
    rhi::UniqueSampler nearestSampler;
    rhi::UniqueTexture composed;
    rhi::UniqueFramebuffer composedFb;
    rhi::UniqueTexture velocity;
    rhi::UniqueFramebuffer velocityFb; // over the scene's own depth
    rhi::UniqueTexture resolved[2];
    rhi::UniqueFramebuffer resolveFb[2];
    rhi::UniqueBindGroup resolveGroup[2]; // [i] writes i, reads 1 - i
    rhi::UniqueBindGroup presentGroup[2];
    rhi::UniqueBuffer ubo;
    WatchedPipeline composePipeline;
    WatchedPipeline resolvePipeline;
    WatchedPipeline presentPipeline;

    View now;
    View before;
    Vec4 sizes { 1.0f };
    u32 current { 0 };
    u32 historyFrames { 0 };
};

} // namespace render
