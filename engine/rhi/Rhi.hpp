#pragma once

// Subsystem map: docs/RENDERING.md

#include <iterator>
#include <optional>

#include "engine/core/Defines.hpp"

namespace rhi {

// Which graphics API drives the Device. Chosen at runtime (§2.1); one binary
// holds every backend it was compiled with (which ones are compiled is a
// compile-time CMake gate — MEADOWS_RHI_VULKAN). The startup
// selection is a preference/fallback chain (Vulkan -> GL); see Device::create.
enum class Backend {
    OpenGL, // GL 4.6 (DSA) with a GL 4.1 fallback inside createGlDevice
    Vulkan, // Vulkan 1.x (+ MoltenVK on macOS), behind the same interface
};

struct Color {
    f32 r { 0.0f };
    f32 g { 0.0f };
    f32 b { 0.0f };
    f32 a { 1.0f };
};

// --- Resource handles --------------------------------------------------------
// Opaque ids owned by the Device: cheap to copy and safe to pass across
// subsystem boundaries (§8). 0 = invalid.

struct BufferHandle      { u32 id { 0 }; };
struct TextureHandle     { u32 id { 0 }; };
struct SamplerHandle     { u32 id { 0 }; };
struct ShaderHandle      { u32 id { 0 }; };
struct PipelineHandle    { u32 id { 0 }; };
struct BindGroupHandle   { u32 id { 0 }; };
struct FramebufferHandle { u32 id { 0 }; };
struct FenceHandle       { u32 id { 0 }; }; // single-use GPU marker
struct TimestampHandle   { u32 id { 0 }; }; // single-use GPU clock

// --- Capabilities --------------------------------------------------------------

// Per-feature flags, granular on purpose: a future GL 4.1 degraded mode
// lights features up one by one without changing this contract. Renderer
// systems check the flags they need and disable themselves gracefully.
struct DeviceCaps {
    bool offscreenTargets { false }; // framebuffers + RenderPassDesc.framebuffer
    bool textureArrays { false };    // TextureDesc::arrayLayers > 1
    bool hdrFormats { false };       // RGBA16F / R16F attachments
    bool samplerObjects { false };   // createSampler + BindGroupEntry::sampler
    bool mipmapGeneration { false }; // Device::generateMipmaps
    bool copyTexture { false };      // CommandBuffer::copyTexture
    bool computeShaders { false };   // compute pipelines + dispatch + SSBOs
                                     // (GL >= 4.3; absent on the 4.1 path)
    bool timerQueries { false };     // insertTimestamp/timestampReady
                                     // (GL >= 3.3 timer queries)
    bool midPassTimestamps { false }; // timestamps INSIDE a render pass
                                     // measure real GPU time. False on
                                     // Vulkan/MoltenVK: Metal executes a
                                     // pass as one tiled unit, mid-encoder
                                     // samples collapse (~0.01 ms deltas)
    bool volumeTextures { false };   // TextureDesc::depth > 1 (3D textures —
                                     // GI voxel clipmap / radiance cascades)
    // A second, compute-capable queue backed by distinct hardware
    // scheduling (Vulkan only — docs/RENDERING.md PG3): work recorded via
    // Device::asyncComputeCmd() runs concurrently with the graphics queue.
    bool asyncCompute { false };
    // drawIndexedIndirect with drawCount > 1 in one call (GPU-driven
    // culling). Backends without it still accept the call (per-draw
    // loop / no-op on the 4.1 path) — check the flag to pick the path.
    bool multiDrawIndirect { false };
    // BC5/BC7 (+ cooked R16_UNORM) creation and sampling with offline mip
    // chains (TextureDesc::pixelsIncludeMips). Vulkan-only: GL backends
    // leave it false and consumers keep their procedural fallback.
    bool textureCompressionBC { false };
};

// --- Barriers ------------------------------------------------------------------

// Pipeline stages for the barrier calls: the DESTINATION scope of
// memoryBarrier(dst) (which later work must see the compute writes) and
// the SOURCE scope of readBarrier(src) (whose reads must finish first).
// OR-able. Scoping is what gives the GPU permission to overlap
// independent passes across a barrier (docs/RENDERING.md) — an All
// barrier forbids any overlap.
enum BarrierStage : u32 {
    BarrierStage_Compute = 1u << 0,  // dispatches
    BarrierStage_Fragment = 1u << 1, // fragment-stage reads
    BarrierStage_Vertex = 1u << 2,   // vertex-stage reads
    BarrierStage_Transfer = 1u << 3, // copyBuffer/copyTexture
    BarrierStage_Indirect = 1u << 4, // drawIndexedIndirect argument reads
    BarrierStage_All = 0xFFFFFFFFu,  // everything, CPU readback included
};

// --- Buffers -------------------------------------------------------------------

enum class BufferUsage {
    Vertex,
    Index,
    Uniform,
    Storage,  // SSBO: read/written by compute shaders (caps.computeShaders)
    Indirect, // drawIndexedIndirect arguments — ALSO SSBO-writable, so a
              // cull dispatch fills the commands the draw consumes
};

// drawIndexedIndirect argument layout — identical on Vulkan
// (VkDrawIndexedIndirectCommand) and GL (DrawElementsIndirectCommand),
// so compute shaders write this struct directly.
struct DrawIndexedIndirectCommand {
    u32 indexCount { 0 };
    u32 instanceCount { 0 }; // 0 = culled: the draw costs nothing
    u32 firstIndex { 0 };
    i32 vertexOffset { 0 };  // slot offset into a pooled vertex buffer
    u32 firstInstance { 0 };
};

struct BufferDesc {
    BufferUsage usage { BufferUsage::Vertex };
    u64 size { 0 };
    // True for buffers rewritten every frame (instance data, per-frame
    // uniforms); lets the backend pick an upload strategy.
    bool dynamic { false };
    // True for GPU-written buffers read back via Device::readBuffer every
    // frame (compute culling results): the backend keeps them host-visible
    // (Vulkan: readback heap) instead of bouncing VRAM->RAM per read.
    bool readback { false };
};

// --- Textures ------------------------------------------------------------------

enum class TextureFormat {
    RGBA8,
    SRGBA8,   // sRGB-decoded on sample (albedo/splat tiles)
    RGBA16F,  // HDR color target
    R16F,     // single-channel (AO, masks). Initial-data contract:
              // packed f32 per texel; every backend converts on upload.
    R32F,     // full-precision single channel (Hi-Z depth pyramid)
    Depth32F, // depth attachment, sampleable (shadow maps, scene depth)
    // Block-compressed sampled formats (caps.textureCompressionBC), cooked
    // offline by tools/cooker with their full mip chain: initial pixels are
    // mandatory and must include every mip (TextureDesc::pixelsIncludeMips) —
    // generateMipmaps cannot blit BC images.
    BC7_SRGB,  // albedo (sRGB-decoded on sample)
    BC7_UNORM, // linear color-like data (ORM)
    BC5_UNORM, // two-channel tangent normals; reconstruct Z in shader
    R16_UNORM, // 16-bit normalized single channel (terrain material heights —
               // height blending bands with only 8 bits). Initial-data
               // contract: raw u16 per texel, UNLIKE R16F's f32-to-half.
    Count,
};

// THE format table: every backend-agnostic property of a TextureFormat in
// one row, in enum order (pinned below). Backends keep only their API
// column (GL internal format, VkFormat); loaders, the cooker, the
// validation and the size arithmetic read this table. Adding a format =
// one enum value + one row, and the static_assert refuses a missing row.
struct FormatTraits {
    TextureFormat format;
    u32 uploadBytes;      // bytes of one texel (one 4x4 block for BC) in the
                          // initial-data contract handed to createTexture
    u32 gpuBytes;         // bytes of one texel in GPU memory (staging,
                          // readbacks); 0 for block formats (mipLevelBytes)
    bool blockCompressed;
    bool depth;
    bool srgb;
    bool uploadable;      // accepts initial pixels through the base-mip path
    bool storage;         // may back a storage image (compute writes)
    bool cooked;          // produced offline by tools/cooker only (BC chain,
                          // R16_UNORM); needs caps.textureCompressionBC
    u32 cookCode;         // stable .mtex on-disk code, 0 = not cookable.
                          // Never renumber, only append.
};

inline constexpr FormatTraits kFormatTraits[] = {
    // format                  upload gpu   bc     depth  srgb   upld   stor   cooked code
    { TextureFormat::RGBA8,     4,     4,   false, false, false, true,  true,  false, 1 },
    { TextureFormat::SRGBA8,    4,     4,   false, false, true,  true,  false, false, 2 },
    { TextureFormat::RGBA16F,   16,    8,   false, false, false, true,  true,  false, 0 },
    { TextureFormat::R16F,      4,     2,   false, false, false, true,  true,  false, 0 },
    { TextureFormat::R32F,      4,     4,   false, false, false, true,  true,  false, 0 },
    { TextureFormat::Depth32F,  4,     4,   false, true,  false, false, false, false, 0 },
    { TextureFormat::BC7_SRGB,  16,    0,   true,  false, true,  false, false, true,  3 },
    { TextureFormat::BC7_UNORM, 16,    0,   true,  false, false, false, false, true,  4 },
    { TextureFormat::BC5_UNORM, 16,    0,   true,  false, false, false, false, true,  5 },
    { TextureFormat::R16_UNORM, 2,     2,   false, false, false, true,  true,  true,  6 },
};
static_assert(std::size(kFormatTraits) == size_t(TextureFormat::Count),
              "one row per TextureFormat");

constexpr const FormatTraits& formatTraits(TextureFormat f) {
    return kFormatTraits[static_cast<size_t>(f)];
}

namespace detail {
constexpr bool formatRowsInEnumOrder() {
    for (size_t i = 0; i < std::size(kFormatTraits); ++i) {
        if (kFormatTraits[i].format != static_cast<TextureFormat>(i)) {
            return false;
        }
    }
    return true;
}
} // namespace detail
static_assert(detail::formatRowsInEnumOrder(),
              "kFormatTraits rows must follow the TextureFormat order");

// Bytes of one 4x4 block for compressed formats, of one texel otherwise —
// in the INITIAL-DATA contract (R16F and RGBA16F upload f32 components,
// converted to halves on the way in). With
// mipLevelBytes/textureDataBytes below, the authority for upload-size
// arithmetic shared by backends, loaders, the cooker and tests.
constexpr u32 formatBlockBytes(TextureFormat f) {
    return formatTraits(f).uploadBytes;
}
// Bytes of one texel in GPU memory (0 for block formats).
constexpr u32 formatGpuBytes(TextureFormat f) {
    return formatTraits(f).gpuBytes;
}
constexpr bool isBlockCompressed(TextureFormat f) {
    return formatTraits(f).blockCompressed;
}
constexpr bool isDepthFormat(TextureFormat f) {
    return formatTraits(f).depth;
}
// .mtex code of a format (0 = not cookable) and back (nullopt = unknown).
constexpr u32 formatCookCode(TextureFormat f) {
    return formatTraits(f).cookCode;
}
constexpr std::optional<TextureFormat> formatFromCookCode(u32 code) {
    if (code == 0) {
        return std::nullopt;
    }
    for (const FormatTraits& row : kFormatTraits) {
        if (row.cookCode == code) {
            return row.format;
        }
    }
    return std::nullopt;
}

// Byte size of one layer of one mip level, block-aligned (4x4) for BC.
constexpr u64 mipLevelBytes(TextureFormat f, u32 width, u32 height) {
    if (isBlockCompressed(f))
        return u64((width + 3) / 4) * ((height + 3) / 4) * formatBlockBytes(f);
    return u64(width) * height * formatBlockBytes(f);
}

enum class FilterMode {
    Nearest,
    Linear,
};

enum class AddressMode {
    ClampToEdge,
    Repeat,
};

// Bitmask. Attachment textures stay sampleable afterwards (shadow maps,
// post-process chains).
enum TextureUsage : u32 {
    TextureUsage_Sampled          = 1u << 0,
    TextureUsage_RenderAttachment = 1u << 1,
};

// `pixels` at creation covers the base mip of every layer, tightly packed
// and contiguous (width*height*bpp*arrayLayers) — or, with pixelsIncludeMips,
// the full offline-generated mip chain (see textureDataBytes for the exact
// size). Uploadable formats: RGBA8/SRGBA8/R16F, plus the cooked
// BC*/R16_UNORM formats (mip chain mandatory); render-target formats are
// created empty.
struct TextureDesc {
    u32 width { 0 };
    u32 height { 0 };
    u32 arrayLayers { 1 }; // > 1 = texture array (splat layers, CSM cascades)
    // > 1 = 3D VOLUME texture (Vulkan VK_IMAGE_TYPE_3D) — GI voxel clipmap
    // and radiance cascades. Exclusive with arrayLayers;
    // GPU-written via storageImage, never uploaded; caps().volumeTextures.
    u32 depth { 1 };
    u32 mipLevels { 1 };   // storage levels; fill base, then generateMipmaps()
    // Initial pixels carry the full mip chain, mip-major with layers
    // contiguous inside each mip: mip0[layer0..N-1], mip1[layer0..N-1], ...
    // Required for block-compressed formats; generateMipmaps() is invalid
    // on a texture created this way (the chain is authoritative).
    bool pixelsIncludeMips { false };
    // R16F / RGBA16F only: the pixels are 16-bit halves, as the GPU keeps
    // them, instead of one f32 per component — for a caller that prepares
    // them off the frame thread. Holds for updateTexture as well.
    bool pixelsAreHalf { false };
    TextureFormat format { TextureFormat::RGBA8 };
    FilterMode filter { FilterMode::Nearest };
    AddressMode wrap { AddressMode::ClampToEdge };
    u32 usage { TextureUsage_Sampled };
};

// Total byte size of the initial `pixels` createTexture expects for `desc`:
// base mip of every layer, or the whole mip-major chain when
// pixelsIncludeMips is set. Backends validate uploads against this; the
// cooker writes payloads with exactly this layout.
constexpr u64 textureDataBytes(const TextureDesc& desc) {
    const u32 mips = desc.pixelsIncludeMips ? desc.mipLevels : 1;
    u64 total = 0;
    u32 w = desc.width;
    u32 h = desc.height;
    for (u32 m = 0; m < mips; ++m) {
        total += mipLevelBytes(desc.format, w, h) * desc.arrayLayers * desc.depth;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    return total;
}

// --- Samplers --------------------------------------------------------------------

enum class CompareFunc {
    Never,
    Less,
    Equal,
    LessEqual,
    Greater,
    NotEqual,
    GreaterEqual,
    Always,
};

// Immutable sampler object (Vulkan VkSampler). When CompareFunc != Never the
// sampler is a COMPARISON sampler (COMPARE_REF_TO_TEXTURE) for shadow PCF.
struct SamplerDesc {
    FilterMode minFilter { FilterMode::Linear };
    FilterMode magFilter { FilterMode::Linear };
    bool mipmapFilter { false }; // trilinear across mips when true
    AddressMode addressU { AddressMode::ClampToEdge };
    AddressMode addressV { AddressMode::ClampToEdge };
    AddressMode addressW { AddressMode::ClampToEdge }; // 3D volumes
    CompareFunc compare { CompareFunc::Never }; // Never = regular sampler
    f32 maxAnisotropy { 1.0f };
};

// --- Shaders -------------------------------------------------------------------

// ONE GLSL corpus feeds every backend: GL compiles the sources directly;
// the Vulkan backend compiles the same GLSL to SPIR-V (glslang). The few
// divergent spellings live in shaders/compat.glsl.
//
// uniformBlocks / samplers: explicit binding assignments applied after link via
// glUniformBlockBinding / glUniform1i. Required on GL 4.1 (no layout(binding=N)
// in GLSL 4.10); harmless on GL 4.6 (overrides the layout qualifier).
struct UniformBlockBinding {
    str name;
    u32 binding { 0 };
};
struct SamplerBinding {
    str name;
    u32 unit { 0 };
};
struct ShaderDesc {
    str debugName;
    str vertexSource;
    str fragmentSource;
    // Compute program when non-empty (vertex/fragment must be empty);
    // requires caps.computeShaders.
    str computeSource;
    vector<UniformBlockBinding> uniformBlocks;
    vector<SamplerBinding>      samplers;
};

// --- Pipelines -------------------------------------------------------------------

enum class VertexFormat {
    F32x1,
    F32x2,
    F32x3,
    F32x4,
    Snorm16x4, // read as floats in -1..1
    Snorm8x4,
    Unorm8x4, // in 0..1
};

struct VertexAttribute {
    u32 location { 0 };
    VertexFormat format { VertexFormat::F32x4 };
    u32 offset { 0 };
};

enum class VertexStepMode {
    Vertex,   // advance per vertex
    Instance, // advance per instance
};

// Layout of one vertex buffer slot (see CommandBuffer::setVertexBuffer).
struct VertexBufferLayout {
    u32 stride { 0 };
    VertexStepMode stepMode { VertexStepMode::Vertex };
    vector<VertexAttribute> attributes;
};

enum class BlendMode {
    Opaque,
    Alpha,
    Additive,
    // Premultiplied alpha (ONE, ONE_MINUS_SRC_ALPHA) — RmlUi's output.
    PremultipliedAlpha,
};

enum class PrimitiveTopology {
    Triangles,
    TriangleStrip,
    Lines,
};

// Depth test/write state, part of the immutable pipeline (Vulkan
// VkPipelineDepthStencilState). Defaults keep every 2D pipeline unchanged.
struct DepthState {
    bool testEnable { false };
    bool writeEnable { false };
    CompareFunc compare { CompareFunc::Less };
};

enum class CullMode {
    None,
    Back,
    Front,
};

// Winding of front faces (Vulkan VK_DYNAMIC_STATE_FRONT_FACE). Mirrored
// passes (planar reflections) flip it instead of duplicating pipelines.
enum class FrontFace {
    CounterClockwise, // default
    Clockwise,
};

// Whole-pipeline state object, immutable once created (maps 1:1 to a Vulkan
// pipeline later; the GL backend translates it to program + VAO + state).
// The backend applies ALL state — enables and disables — on every setPipeline,
// so no state leaks between passes (2D after 3D, ImGui after either).
struct PipelineDesc {
    ShaderHandle shader;
    vector<VertexBufferLayout> vertexBuffers; // index = buffer slot
    BlendMode blend { BlendMode::Opaque };
    PrimitiveTopology topology { PrimitiveTopology::Triangles };
    DepthState depth {};
    CullMode cull { CullMode::None };
    // Polygon offset for shadow casters (Vulkan depthBias*). Applied when
    // either value is non-zero.
    f32 depthBias { 0.0f };
    f32 depthBiasSlope { 0.0f };
    // Debug rasterization (Vulkan polygonMode = LINE).
    bool wireframe { false };
    // Bytes of push-constant data the shader declares (0 = none). Vulkan
    // needs the range at pipeline-layout creation, which is why this is
    // pipeline state and not a draw-time argument. Keep it <= 128: that is
    // the minimum every Vulkan implementation guarantees.
    u32 pushConstantSize { 0 };
};

// Reserved GL uniform-block binding backing push constants (see
// MEADOWS_PUSH_CONSTANTS in compat.glsl). Bind groups must not use it.
constexpr u32 kPushConstantBinding = 15;

// A compute pipeline is just its program (Vulkan VkComputePipeline): no
// vertex layout, no raster state. Dispatched via CommandBuffer::dispatch.
struct ComputePipelineDesc {
    ShaderHandle shader;
    // Same contract as PipelineDesc::pushConstantSize: per-dispatch constants
    // that stick to the dispatches following each setPushConstants.
    u32 pushConstantSize { 0 };
};

// --- Bind groups -----------------------------------------------------------------

// The resources a draw reads, bound as one immutable unit (a Vulkan
// descriptor set later). Exactly one of buffer/texture is set per entry;
// `binding` matches the shader's binding index. `sampler` is only valid
// alongside `texture` (combined image-sampler); when unset, the texture's
// own creation-time parameters apply (legacy 2D path). `storage` marks a
// buffer entry as an SSBO (Vulkan STORAGE_BUFFER descriptor type) instead
// of a uniform block.
// `storageImage` binds one mip of the texture for imageLoad/imageStore in a
// compute shader (Vulkan STORAGE_IMAGE) instead of sampling — the Hi-Z
// pyramid builds level N from level N-1 this way, no feedback loop.
struct BindGroupEntry {
    u32 binding { 0 };
    BufferHandle buffer {};
    TextureHandle texture {};
    SamplerHandle sampler {};
    bool storage { false };
    bool storageImage { false };
    u32 imageMip { 0 };
};

struct BindGroupDesc {
    vector<BindGroupEntry> entries;
};

// --- Framebuffers ----------------------------------------------------------------

// One mip level of one layer of a texture, used as a render target (a Vulkan
// image view). arrayLayer selects CSM cascades; mipLevel selects bloom mips.
struct FramebufferAttachment {
    TextureHandle texture {};
    u32 mipLevel { 0 };
    u32 arrayLayer { 0 };
};

// Fixed attachment set (a Vulkan VkFramebuffer). Empty colorAttachments with
// a depth attachment = depth-only pass (shadow maps). All attachments must
// share the same dimensions at their selected mip.
struct FramebufferDesc {
    vector<FramebufferAttachment> colorAttachments; // 0..4
    FramebufferAttachment depthAttachment {};       // texture.id 0 = none
};

// --- Draw / render pass ------------------------------------------------------------

enum class IndexFormat {
    U16,
    U32,
};

enum class LoadOp {
    Clear,
    Load,
    DontCare,
};

// DontCare = the attachment's contents are dead after the pass: nothing
// samples them before they are next cleared/overwritten. On tiled GPUs
// (Apple/mobile) this skips the tile flush to memory; on desktop it lets
// the driver drop the write-back and keep render-target compression.
// CONTRACT: a DontCare attachment must not be sampled until rewritten —
// the backend may leave garbage in it.
enum class StoreOp {
    Store,
    DontCare,
};

// framebuffer 0 targets the swapchain backbuffer (existing callers
// unchanged). beginRenderPass binds the target and sets the viewport to its
// full size. Depth defaults clear to the far plane, which is a no-op for
// depth-less 2D passes and the right start for 3D ones.
struct RenderPassDesc {
    FramebufferHandle framebuffer {};
    LoadOp loadOp { LoadOp::Clear };
    Color clearColor {};
    LoadOp depthLoadOp { LoadOp::Clear };
    f32 clearDepth { 1.0f };
    StoreOp storeOp { StoreOp::Store };      // every color attachment
    StoreOp depthStoreOp { StoreOp::Store };
};

} // namespace rhi
