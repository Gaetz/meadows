#pragma once

#include "engine/core/Defines.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Rhi.hpp"

namespace platform {
class Window;
}

namespace rhi {

// Backend-agnostic rules every createTexture/createBindGroup enforces
// before touching its API (the backends add only their own limits).
// Logs the first violation and returns false.
bool validateTextureDesc(const TextureDesc& desc, bool hasPixels,
                         const DeviceCaps& caps);
bool validateBindGroupDesc(const BindGroupDesc& desc);

// Owns the GPU: context/swapchain, resources, frame submission. One per
// application. Everything that talks to the graphics API goes through here
// or through the CommandBuffer it hands out (§2.1).
class Device {
public:
    virtual ~Device() = default;

    // Runtime backend selection (§2.1). Returns nullptr (with a logged error)
    // when the backend cannot be initialized.
    static uptr<Device> create(Backend backend, platform::Window& window);

    // Begins the frame and returns the command buffer to record into.
    // The reference is valid until endFrame().
    virtual CommandBuffer& beginFrame() = 0;

    // Submits the recorded work and presents the backbuffer.
    virtual void endFrame() = 0;

    // Async compute (caps().asyncCompute — docs/RENDERING.md PG3): a
    // second command buffer submitted to a dedicated compute queue AFTER
    // this frame's graphics work (it waits it) and awaited by the NEXT
    // frame's consumers (fragment/compute stages) — everything in
    // between runs concurrently. Null when unsupported: record on the
    // frame command buffer instead. While recording this buffer,
    // updateBuffer() staging copies are routed INTO it (they execute on
    // the compute queue, ordered with the work that reads them).
    virtual CommandBuffer* asyncComputeCmd() { return nullptr; }
    // Closes the async-recording WINDOW (updateBuffer routing back to the
    // frame command buffer). Call when the async chain is fully recorded;
    // submission itself happens in endFrame().
    virtual void endAsyncCompute() {}

    virtual Backend backend() const = 0;

    // Per-feature capabilities (§ degraded-mode goal): renderer systems check
    // the flags they need instead of testing GL versions.
    virtual const DeviceCaps& caps() const = 0;

    // Dev-tool escape hatch (e.g. anim preview): the backend-native
    // name behind a TextureHandle, so offscreen targets can be handed to the
    // ImGui backend (imgui_impl_opengl3 wants the raw GLuint as ImTextureID).
    // 0 = unknown handle or a backend without a meaningful native id. NOT a
    // rendering path — engine draws keep going through bind groups.
    virtual u64 nativeTextureId(TextureHandle /*handle*/) const { return 0; }

    // --- Resources -----------------------------------------------------------
    // All creation functions return a 0 handle (with a logged error) on
    // failure. Destroying a 0 handle is a no-op.

    virtual BufferHandle createBuffer(const BufferDesc& desc,
                                      const void* initialData = nullptr) = 0;
    // Queue-style write: the data is visible to the next frame's commands.
    // Honors BufferDesc::dynamic for the upload strategy.
    virtual void updateBuffer(BufferHandle handle, const void* data, u64 size,
                              u64 offset = 0) = 0;
    virtual void destroyBuffer(BufferHandle handle) = 0;

    // `pixels` is tightly packed, desc.width * desc.height * arrayLayers
    // texels (base mip only; see TextureDesc).
    virtual TextureHandle createTexture(const TextureDesc& desc,
                                        const void* pixels) = 0;
    virtual void destroyTexture(TextureHandle handle) = 0;
    // Rewrites the whole base level of a single-mip 2D texture in place:
    // `pixels` as createTexture takes them for the texture's format. The
    // frame being recorded samples the new content. False when the backend
    // cannot do it now (outside a frame, no upload lane, a mip chain) —
    // the texture is then untouched and the caller creates a new one.
    virtual bool updateTexture(TextureHandle /*handle*/,
                               const void* /*pixels*/) {
        return false;
    }
    // Fills mip levels 1..N from the base level (requires mipLevels > 1).
    virtual void generateMipmaps(TextureHandle handle) = 0;

    virtual SamplerHandle createSampler(const SamplerDesc& desc) = 0;
    virtual void destroySampler(SamplerHandle handle) = 0;

    virtual FramebufferHandle createFramebuffer(const FramebufferDesc& desc) = 0;
    virtual void destroyFramebuffer(FramebufferHandle handle) = 0;

    virtual ShaderHandle createShader(const ShaderDesc& desc) = 0;
    virtual void destroyShader(ShaderHandle handle) = 0;

    virtual PipelineHandle createPipeline(const PipelineDesc& desc) = 0;
    virtual void destroyPipeline(PipelineHandle handle) = 0;

    // Compute pipeline (caps.computeShaders): destroyed via destroyPipeline.
    virtual PipelineHandle createComputePipeline(
        const ComputePipelineDesc& desc) = 0;

    // Synchronous GPU->CPU readback (Vulkan: staging copy + fence). NOTE:
    // "written last frame" is NOT enough to avoid a pipeline
    // stall — the driver runs 1-2 frames deep. Gate the read behind a
    // fence (below) and keep the previous result while it is pending.
    virtual void readBuffer(BufferHandle handle, void* dst, u64 size,
                            u64 offset = 0) = 0;

    // GPU progress marker (GL sync object / Vulkan fence): insertFence
    // drops a marker after everything submitted so far; fenceReady polls
    // WITHOUT blocking and releases the fence once signaled (a handle is
    // single-use). destroyFence abandons a pending one (teardown).
    virtual FenceHandle insertFence() = 0;
    virtual bool fenceReady(FenceHandle handle) = 0;
    virtual void destroyFence(FenceHandle handle) = 0;

    // GPU clock marker (GL timer query / Vulkan timestamp):
    // insertTimestamp records the GPU clock when the stream REACHES this
    // point; timestampReady polls WITHOUT blocking and, once available,
    // writes the time (nanoseconds) and releases the handle (single-use,
    // like fences). An unknown handle, or one whose result was lost (its
    // query region recycled before it was read), returns false and is dead:
    // callers abandon it rather than poll it again. destroyTimestamp
    // abandons a pending one (teardown). Gate on caps().timerQueries.
    virtual TimestampHandle insertTimestamp() = 0;
    virtual bool timestampReady(TimestampHandle handle, u64& nanos) = 0;
    virtual void destroyTimestamp(TimestampHandle handle) = 0;

    virtual BindGroupHandle createBindGroup(const BindGroupDesc& desc) = 0;
    virtual void destroyBindGroup(BindGroupHandle handle) = 0;

    // Validation-layer messages (errors + warnings) counted since creation;
    // stays 0 when the backend runs without a validation layer. Lets a
    // harness judge a recorded sequence by "no new message".
    virtual u32 validationMessageCount() const { return 0; }
};

} // namespace rhi
