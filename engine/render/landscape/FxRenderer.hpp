#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"
#include "engine/render/landscape/FxInstance.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/WatchedPipeline.hpp"

namespace rhi {
class Device;
}
namespace engine {
struct FrameContext;
}

namespace render {

class ShaderLibrary;

// The 3D particle pass: camera-facing quads pulled from
// an instance SSBO (gl_VertexID corners, no vertex buffers — the rain
// pattern with CPU-simulated data). Two batches per frame: ALPHA drawn
// far-to-near (the caller pre-sorts), then ADDITIVE (order-free). Soft
// round falloff lives in the shader — no texture needed until an asset
// asks. Depth-tested against the opaques, never writing (transparents).
//
// Renderer-side only: the SIM stays fx::ParticleSim (headless); the
// scene's extract copies live particles into FxInstance PODs on the
// snapshot — this class never sees the sim or the world (the docs/ARCHITECTURE.md §7
// seam). FxInstance itself lives in FxInstance.hpp so snapshot
// carriers include the POD without this renderer header.
class FxRenderer {
public:
    void create(rhi::Device& device, ShaderLibrary& shaders);
    void destroy(rhi::Device& device);

    // Draw inside the main pass, after the opaques (the rain slot).
    // `alpha` must arrive far-to-near; `additive` in any order.
    void draw(engine::FrameContext& frame, ShaderLibrary& shaders,
              rhi::BindGroupHandle frameGroup,
              const vector<FxInstance>& alpha,
              const vector<FxInstance>& additive,
              const vector<FxInstance>& flames,
              const vector<FxInstance>& haze,
              const vector<FxInstance>& trails,
              rhi::TextureHandle flameSheet = {},
              rhi::BindGroupHandle sceneGroup = {});


private:
    void ensurePipelines(rhi::Device& device, ShaderLibrary& shaders);
    // Uploads the batch at the SSBO's base and issues 6 verts/instance —
    // called once per blend batch (GL keeps the two draws coherent).
    void drawBatch(engine::FrameContext& frame,
                   const vector<FxInstance>& batch, u32 baseInstance,
                   rhi::PipelineHandle pipeline,
                   rhi::BindGroupHandle frameGroup,
                   rhi::BindGroupHandle sheet = {},
                   rhi::BindGroupHandle scene = {});

    WatchedPipeline alphaPipeline;
    WatchedPipeline additivePipeline;
    WatchedPipeline flamePipeline;
    WatchedPipeline hazePipeline;
    WatchedPipeline trailPipeline;
    rhi::UniqueBuffer instances;
    rhi::UniqueBindGroup group;
    rhi::UniqueSampler sheetSampler;
    rhi::UniqueBindGroup sheetGroup; // uFlameSheet (binding 3)
    rhi::TextureHandle boundSheet {};
    u32 capacity { 0 }; // FxInstance slots in one frame's slice
    u32 slice { 0 };    // the slice this frame writes (see draw)
};

} // namespace render
