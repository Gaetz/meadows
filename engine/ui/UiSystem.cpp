#include "engine/ui/UiSystem.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <unordered_map>

#include <glm/glm.hpp>

#include <RmlUi/Core.h>

#include "engine/assets/Image.hpp"
#include "engine/core/Assert.hpp"
#include "engine/core/Clock.hpp"
#include "engine/core/Log.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/WatchedPipeline.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/rhi/UniqueHandle.hpp"

// RmlUi adapters over the RHI (docs/ARCHITECTURE.md). Design notes:
//  - Geometry is COMPILED (static VB/IB per handle): RmlUi compiles once
//    and re-renders many frames — a perfect fit for retained buffers.
//  - Colors arrive premultiplied; the pipeline blends ONE/1-SRC_ALPHA
//    (BlendMode::PremultipliedAlpha added to the RHI for this).
//  - The advanced 6.x features (clip masks, layers, filters) keep their
//    default no-op implementations for now: box-shadow/filter effects
//    render as nothing until they are implemented.
//  - RmlUi's global interfaces mean ONE UiSystem instance per process
//    (asserted); fine for a game.

namespace ui {

namespace {

struct UiVertex {
    Vec2 position;
    Vec4 color; // premultiplied
    Vec2 uv;
};

constexpr const char* kUiShader = "ui";

// Sources of the form "runtime://<name>" resolve to CPU pixels
// pushed through UiSystem::setRuntimeTexture instead of a file. RmlUi's
// SystemInterface::JoinPath passes the scheme through untouched (the ':'
// before the first '/' reads as a Windows drive), so LoadTexture sees the
// source verbatim.
constexpr std::string_view kRuntimeTexturePrefix = "runtime://";

// std140 mirror of the UiPush push-constant block in ui.vert.
struct UiUniforms {
    Vec4 transform; // xy = translation (px), zw = viewport size (px)
};

u32 gInstances = 0;

} // namespace

// --- Render interface ---------------------------------------------------------

class RhiRenderInterface final : public Rml::RenderInterface {
public:
    rhi::Device* device { nullptr };
    rhi::CommandBuffer* cmd { nullptr }; // valid during render() only
    render::ShaderLibrary* shaders { nullptr };
    render::WatchedPipeline pipeline;

    // Owning handles: members destroy in reverse declaration order, so the
    // white bind group goes before the texture/sampler it references, and
    // the per-handle maps (declared last) empty first. All of them must be
    // released while the Device is alive — UiSystem::destroy() is that
    // path (the owner outlives scene teardown).
    rhi::UniqueSampler sampler;
    rhi::UniqueTexture whiteTexture;
    rhi::UniqueBindGroup whiteGroup;
    u32 viewportWidth { 0 };
    u32 viewportHeight { 0 };
    vector<std::filesystem::path> roots;

    // RmlUi gets an opaque key; erasing a map entry releases the GPU
    // objects behind it.
    struct Geometry {
        rhi::UniqueBuffer vertices;
        rhi::UniqueBuffer indices;
        u32 indexCount { 0 };
    };
    std::unordered_map<uintptr_t, Geometry> geometries;
    struct Texture {
        rhi::UniqueTexture texture;
        rhi::UniqueBindGroup group; // after the texture: destroyed first
    };
    std::unordered_map<uintptr_t, Texture> textures;
    uintptr_t nextHandle { 1 };

    // Name -> CPU pixels behind runtime:// sources. Kept (not
    // consumed) so a released document reloading the texture still finds
    // them.
    struct RuntimePixels {
        vector<u8> rgba;
        u32 width { 0 };
        u32 height { 0 };
    };
    std::unordered_map<str, RuntimePixels> runtimePixels;

    // Builds the pipeline on first use and rebuilds it after a shader
    // hot-reload; called every render() and once eagerly in create().
    void ensurePipeline() {
        pipeline.ensure(*device, *shaders, [&] {
            return device->createPipeline(
                { .shader = shaders->get(kUiShader),
                  .vertexBuffers =
                      { { .stride = sizeof(UiVertex),
                          .attributes =
                              { { .location = 0,
                                  .format = rhi::VertexFormat::F32x2,
                                  .offset = offsetof(UiVertex, position) },
                                { .location = 1,
                                  .format = rhi::VertexFormat::F32x4,
                                  .offset = offsetof(UiVertex, color) },
                                { .location = 2,
                                  .format = rhi::VertexFormat::F32x2,
                                  .offset = offsetof(UiVertex, uv) } } } },
                  .blend = rhi::BlendMode::PremultipliedAlpha,
                  .pushConstantSize = sizeof(UiUniforms) });
        });
    }

    Rml::CompiledGeometryHandle CompileGeometry(
        Rml::Span<const Rml::Vertex> vertices,
        Rml::Span<const int> indices) override {
        vector<UiVertex> converted;
        converted.reserve(vertices.size());
        for (const Rml::Vertex& v : vertices) {
            converted.push_back(
                { { v.position.x, v.position.y },
                  { v.colour.red / 255.0f, v.colour.green / 255.0f,
                    v.colour.blue / 255.0f, v.colour.alpha / 255.0f },
                  { v.tex_coord.x, v.tex_coord.y } });
        }
        vector<u32> converted_indices { indices.begin(), indices.end() };
        Geometry geometry;
        geometry.indexCount = static_cast<u32>(converted_indices.size());
        geometry.vertices = { *device,
                              device->createBuffer(
                                  { .usage = rhi::BufferUsage::Vertex,
                                    .size = converted.size() *
                                            sizeof(UiVertex) },
                                  converted.data()) };
        geometry.indices = { *device,
                             device->createBuffer(
                                 { .usage = rhi::BufferUsage::Index,
                                   .size = converted_indices.size() *
                                           sizeof(u32) },
                                 converted_indices.data()) };
        const uintptr_t handle = nextHandle++;
        geometries.emplace(handle, std::move(geometry));
        return handle;
    }

    void RenderGeometry(Rml::CompiledGeometryHandle handle,
                        Rml::Vector2f translation,
                        Rml::TextureHandle texture) override {
        const auto it = geometries.find(handle);
        if (it == geometries.end() || !cmd) {
            return;
        }
        const UiUniforms uniforms { { translation.x, translation.y,
                                      static_cast<f32>(viewportWidth),
                                      static_cast<f32>(viewportHeight) } };
        const auto texIt = textures.find(texture);
        cmd->setPipeline(pipeline);
        // Push constants, not a UBO write: RmlUi issues one draw per element
        // and each needs ITS translation. A rewritten UBO only works because
        // GL executes in order; on Vulkan every recorded draw would read the
        // last element's translation and the UI would come out misaligned.
        cmd->setPushConstants(&uniforms, sizeof(uniforms));
        cmd->setBindGroup(0, texIt != textures.end()
                                 ? texIt->second.group.get()
                                 : whiteGroup.get());
        cmd->setVertexBuffer(0, it->second.vertices);
        cmd->setIndexBuffer(it->second.indices, rhi::IndexFormat::U32);
        cmd->drawIndexed(it->second.indexCount);
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override {
        const auto it = geometries.find(handle);
        if (it == geometries.end()) {
            return;
        }
        geometries.erase(it); // releases both buffers
    }

    Rml::TextureHandle registerTexture(rhi::UniqueTexture texture) {
        Texture entry;
        // Texture only: the per-draw transform moved to push constants, so
        // nothing here needs a buffer any more.
        entry.group = { *device,
                        device->createBindGroup(
                            { .entries = { { .binding = 0,
                                             .texture = texture,
                                             .sampler = sampler } } }) };
        entry.texture = std::move(texture);
        const uintptr_t handle = nextHandle++;
        textures.emplace(handle, std::move(entry));
        return handle;
    }

    Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions,
                                   const Rml::String& source) override {
        // Runtime-generated pixels (setRuntimeTexture).
        if (source.starts_with(kRuntimeTexturePrefix)) {
            const auto it = runtimePixels.find(
                str { source.substr(kRuntimeTexturePrefix.size()) });
            if (it == runtimePixels.end() || it->second.rgba.empty()) {
                return 0; // not pushed yet — RmlUi logs the source
            }
            const RuntimePixels& px = it->second;
            dimensions = { static_cast<int>(px.width),
                           static_cast<int>(px.height) };
            rhi::UniqueTexture texture { *device,
                                         device->createTexture(
                                             { .width = px.width,
                                               .height = px.height,
                                               .format =
                                                   rhi::TextureFormat::RGBA8,
                                               .filter =
                                                   rhi::FilterMode::Linear },
                                             px.rgba.data()) };
            return registerTexture(std::move(texture));
        }
        // Resolve through the roots, last root first (mod override).
        std::filesystem::path resolved;
        for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
            const std::filesystem::path candidate = *it / source;
            if (std::filesystem::exists(candidate)) {
                resolved = candidate;
                break;
            }
        }
        if (resolved.empty()) {
            resolved = source; // absolute / working-dir path
        }
        const auto image = assets::loadImageFile(resolved);
        if (!image) {
            return 0;
        }
        dimensions = { static_cast<int>(image->width),
                       static_cast<int>(image->height) };
        rhi::UniqueTexture texture { *device,
                                     device->createTexture(
                                         { .width = image->width,
                                           .height = image->height,
                                           .format = rhi::TextureFormat::RGBA8,
                                           .filter = rhi::FilterMode::Linear },
                                         image->pixels.data()) };
        return registerTexture(std::move(texture));
    }

    Rml::TextureHandle GenerateTexture(
        Rml::Span<const Rml::byte> source,
        Rml::Vector2i dimensions) override {
        rhi::UniqueTexture texture { *device,
                                     device->createTexture(
                                         { .width = static_cast<u32>(
                                               dimensions.x),
                                           .height = static_cast<u32>(
                                               dimensions.y),
                                           .format = rhi::TextureFormat::RGBA8,
                                           .filter = rhi::FilterMode::Linear },
                                         source.data()) };
        return registerTexture(std::move(texture));
    }

    void ReleaseTexture(Rml::TextureHandle handle) override {
        const auto it = textures.find(handle);
        if (it == textures.end()) {
            return;
        }
        textures.erase(it); // releases the bind group, then the texture
    }

    void EnableScissorRegion(bool enable) override {
        if (cmd && !enable) {
            cmd->clearScissor();
        }
    }

    void SetScissorRegion(Rml::Rectanglei region) override {
        if (!cmd) {
            return;
        }
        // RmlUi is top-left origin; GL scissor is bottom-left.
        const i32 y = static_cast<i32>(viewportHeight) -
                      (region.Top() + region.Height());
        cmd->setScissor(static_cast<u32>(std::max(region.Left(), 0)),
                        static_cast<u32>(std::max(y, 0)),
                        static_cast<u32>(region.Width()),
                        static_cast<u32>(region.Height()));
    }

    // Releases every GPU object this interface owns; the Device must still
    // be alive (UiSystem::destroy).
    void releaseAll() {
        geometries.clear();
        textures.clear();
        whiteGroup.reset();
        whiteTexture.reset();
        sampler.reset();
        pipeline.reset();
    }
};

// --- System interface ---------------------------------------------------------

class RhiSystemInterface final : public Rml::SystemInterface {
public:
    core::TimePoint start = core::clockNow();

    double GetElapsedTime() override { return core::secondsSince(start); }

    bool LogMessage(Rml::Log::Type type, const Rml::String& message)
        override {
        if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT) {
            LOG_ERROR("RmlUi: {}", message);
        } else if (type == Rml::Log::LT_WARNING) {
            LOG_WARN("RmlUi: {}", message);
        } else {
            LOG_INFO("RmlUi: {}", message);
        }
        return true;
    }
};

// --- File interface (plugin path overlay) --------------------------------------

class RootsFileInterface final : public Rml::FileInterface {
public:
    vector<std::filesystem::path> roots;

    Rml::FileHandle Open(const Rml::String& path) override {
        // Last root wins: a mod's ui/ dir overrides the base document.
        for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
            const std::filesystem::path candidate = *it / path;
            if (FILE* file = std::fopen(candidate.string().c_str(), "rb")) {
                return reinterpret_cast<Rml::FileHandle>(file);
            }
        }
        if (FILE* file = std::fopen(path.c_str(), "rb")) {
            return reinterpret_cast<Rml::FileHandle>(file);
        }
        return 0;
    }
    void Close(Rml::FileHandle file) override {
        std::fclose(reinterpret_cast<FILE*>(file));
    }
    size_t Read(void* buffer, size_t size, Rml::FileHandle file) override {
        return std::fread(buffer, 1, size, reinterpret_cast<FILE*>(file));
    }
    bool Seek(Rml::FileHandle file, long offset, int origin) override {
        return std::fseek(reinterpret_cast<FILE*>(file), offset, origin) == 0;
    }
    size_t Tell(Rml::FileHandle file) override {
        return static_cast<size_t>(
            std::ftell(reinterpret_cast<FILE*>(file)));
    }
};

// --- UiSystem -------------------------------------------------------------------

namespace {

Rml::Input::KeyIdentifier rmlKeyFor(platform::Key key) {
    using platform::Key;
    using namespace Rml::Input;
    switch (key) {
    case Key::W: return KI_W;
    case Key::A: return KI_A;
    case Key::S: return KI_S;
    case Key::D: return KI_D;
    case Key::E: return KI_E;
    case Key::F: return KI_F;
    case Key::Q: return KI_Q;
    case Key::I: return KI_I;
    case Key::T: return KI_T;
    case Key::J: return KI_J;
    case Key::R: return KI_R;
    case Key::M: return KI_M;
    case Key::X: return KI_X;
    case Key::C: return KI_C;
    case Key::Up: return KI_UP;
    case Key::Down: return KI_DOWN;
    case Key::Left: return KI_LEFT;
    case Key::Right: return KI_RIGHT;
    case Key::Space: return KI_SPACE;
    case Key::Enter: return KI_RETURN;
    case Key::Escape: return KI_ESCAPE;
    case Key::Tab: return KI_TAB;
    case Key::Backspace: return KI_BACK;
    case Key::Delete: return KI_DELETE;
    case Key::Home: return KI_HOME;
    case Key::End: return KI_END;
    case Key::PageUp: return KI_PRIOR;
    case Key::PageDown: return KI_NEXT;
    case Key::Shift: return KI_LSHIFT;
    case Key::Ctrl: return KI_LCONTROL;
    case Key::Num1: return KI_1;
    case Key::Num2: return KI_2;
    case Key::Num3: return KI_3;
    case Key::Num4: return KI_4;
    case Key::Num5: return KI_5;
    case Key::Alt: return KI_LMENU; // Alt/Option — RmlUi's menu modifier
    case Key::Count: break;
    }
    return KI_UNKNOWN;
}

} // namespace

struct UiSystem::Impl {
    RhiRenderInterface renderInterface;
    RhiSystemInterface systemInterface;
    RootsFileInterface fileInterface;
    Rml::Context* context { nullptr };

    // Documents kept by the path they were shown with (screen stack).
    std::unordered_map<str, Rml::ElementDocument*> documents;

    // Localizer: key -> text, provided by the scene (a lambda over its
    // TextTable — this lib never sees data/). Applied to data-loc
    // elements on document load and on relocalize().
    std::function<str(std::string_view)> localizer;

    // Data models: map nodes give the bound values stable addresses.
    struct ModelStore {
        std::map<str, double> numbers;
        std::map<str, Rml::String> strings;
        std::map<str, bool> bools;
        vector<UiRow> rows;
        Rml::DataModelHandle handle;
    };
    std::unordered_map<str, uptr<ModelStore>> models;
    UiModelEventHandler eventHandler;
    bool rowTypeRegistered { false };

    // An input is being handed to the context: what separates the player
    // moving a slider from the document filling one in (a form control
    // dispatches `change` in both cases, and passes through clamped
    // values on the way). `change` reaches the models only under it.
    bool playerInput { false };

    struct InputScope {
        Impl& impl;
        bool before;
        InputScope(Impl& target, bool input)
            : impl { target }, before { target.playerInput } {
            impl.playerInput = input;
        }
        ~InputScope() { impl.playerInput = before; }
        InputScope(const InputScope&) = delete;
        InputScope& operator=(const InputScope&) = delete;
    };

    // Modifier state for Rml key events (tracked from processKey).
    bool shiftDown { false };
    bool ctrlDown { false };

    int rmlModifiers() const {
        return (shiftDown ? Rml::Input::KM_SHIFT : 0) |
               (ctrlDown ? Rml::Input::KM_CTRL : 0);
    }
};

UiSystem::UiSystem() = default;
UiSystem::~UiSystem() = default;

bool UiSystem::create(rhi::Device& device, render::ShaderLibrary& shaders,
                      vector<std::filesystem::path> documentRoots,
                      u32 width, u32 height) {
    ENGINE_ASSERT_MSG(gInstances == 0,
                      "RmlUi interfaces are global: one UiSystem only");
    ++gInstances;
    pimpl = std::make_unique<Impl>();
    auto& impl = *pimpl;

    impl.renderInterface.device = &device;
    impl.renderInterface.shaders = &shaders;
    impl.renderInterface.roots = documentRoots;
    impl.renderInterface.viewportWidth = width;
    impl.renderInterface.viewportHeight = height;
    impl.fileInterface.roots = std::move(documentRoots);

    shaders.load(kUiShader, {}, { { "uTexture", 0 } });
    impl.renderInterface.ensurePipeline();
    impl.renderInterface.sampler = { device, device.createSampler({}) };
    const u32 white[1] = { 0xffffffffu };
    impl.renderInterface.whiteTexture = {
        device, device.createTexture({ .width = 1,
                                       .height = 1,
                                       .format = rhi::TextureFormat::RGBA8 },
                                     white) };
    impl.renderInterface.whiteGroup = {
        device, device.createBindGroup(
                    { .entries = { { .binding = 0,
                                     .texture =
                                         impl.renderInterface.whiteTexture,
                                     .sampler =
                                         impl.renderInterface.sampler } } }) };

    Rml::SetRenderInterface(&impl.renderInterface);
    Rml::SetSystemInterface(&impl.systemInterface);
    Rml::SetFileInterface(&impl.fileInterface);
    if (!Rml::Initialise()) {
        LOG_ERROR("RmlUi: Initialise failed");
        return false;
    }
    impl.context = Rml::CreateContext(
        "main", { static_cast<int>(width), static_cast<int>(height) });
    created = impl.context != nullptr;
    return created;
}

void UiSystem::destroy(rhi::Device& device) {
    if (!pimpl) {
        return;
    }
    (void)device; // the owning handles release through their Device
    // Shutdown first: RmlUi hands its remaining geometry/textures back
    // through the render interface, then releaseAll() drops the rest while
    // the Device is still alive.
    Rml::Shutdown();
    pimpl->renderInterface.releaseAll();
    pimpl.reset();
    created = false;
    --gInstances;
}

bool UiSystem::loadFont(const std::filesystem::path& path) {
    return Rml::LoadFontFace(path.string());
}

namespace {

// The data-loc pass. Every element carrying data-loc="key" gets its
// inner RML replaced by localizer(key) — the authored English text is the
// fallback the localizer overrides. A localized element is a LEAF (its
// content was just replaced): no recursion below it. RmlUi silently
// ignores unregistered data-* view types, so the attribute is free.
void localizeTree(Rml::Element* element,
                  const std::function<str(std::string_view)>& localizer) {
    const Rml::Variant* key = element->GetAttribute("data-loc");
    if (key) {
        element->SetInnerRML(Rml::String { localizer(
            key->Get<Rml::String>()) });
        return;
    }
    const int count = element->GetNumChildren();
    for (int i = 0; i < count; ++i) {
        localizeTree(element->GetChild(i), localizer);
    }
}

} // namespace

void UiSystem::setLocalizer(std::function<str(std::string_view)> localizer) {
    if (pimpl) {
        pimpl->localizer = std::move(localizer);
    }
}

void UiSystem::relocalize() {
    if (!pimpl || !pimpl->localizer) {
        return;
    }
    for (auto& [path, document] : pimpl->documents) {
        localizeTree(document, pimpl->localizer);
    }
}

void UiSystem::setRuntimeTexture(const str& name, const u8* rgba, u32 width,
                                 u32 height) {
    if (!pimpl || !rgba || width == 0 || height == 0) {
        return;
    }
    auto& entry = pimpl->renderInterface.runtimePixels[name];
    entry.rgba.assign(rgba,
                      rgba + static_cast<size_t>(width) * height * 4u);
    entry.width = width;
    entry.height = height;
    // Invalidate RmlUi's per-source cache (FileTextureDatabase): this
    // releases the old GPU texture through our ReleaseTexture and blanks
    // the entry, so the next time an <img> with this source renders,
    // EnsureLoaded re-calls LoadTexture and picks up the new pixels. The
    // element keeps its texture index — no dirtying needed. NOTE: push
    // pixels BEFORE first showing a document that uses them — a load that
    // failed latches (load_texture_failed) and never retries.
    Rml::ReleaseTexture(str { kRuntimeTexturePrefix } + name);
}

bool UiSystem::showDocument(const str& path) {
    if (!pimpl || !pimpl->context) {
        return false;
    }
    // Often shown from a click: the document filling its own controls in is
    // no input of the player's.
    const Impl::InputScope scope { *pimpl, false };
    if (const auto it = pimpl->documents.find(path);
        it != pimpl->documents.end()) {
        it->second->Show();
        return true;
    }
    Rml::ElementDocument* document = pimpl->context->LoadDocument(path);
    if (!document) {
        return false;
    }
    if (pimpl->localizer) {
        localizeTree(document, pimpl->localizer); // before first show
    }
    document->Show();
    pimpl->documents.emplace(path, document);
    return true;
}

void UiSystem::closeDocument(const str& path) {
    if (!pimpl || !pimpl->context) {
        return;
    }
    const auto it = pimpl->documents.find(path);
    if (it == pimpl->documents.end()) {
        return;
    }
    pimpl->context->UnloadDocument(it->second);
    pimpl->documents.erase(it);
}

void UiSystem::closeDocuments() {
    if (pimpl && pimpl->context) {
        pimpl->context->UnloadAllDocuments();
        pimpl->documents.clear();
    }
}

void UiSystem::resize(u32 width, u32 height) {
    if (pimpl && pimpl->context) {
        if (pimpl->renderInterface.viewportWidth == width &&
            pimpl->renderInterface.viewportHeight == height) {
            return; // callers may resize() every frame
        }
        pimpl->renderInterface.viewportWidth = width;
        pimpl->renderInterface.viewportHeight = height;
        pimpl->context->SetDimensions(
            { static_cast<int>(width), static_cast<int>(height) });
    }
}

void UiSystem::update(f32) {
    if (pimpl && pimpl->context) {
        pimpl->context->Update();
    }
}

void UiSystem::render(rhi::CommandBuffer& cmd, rhi::Device& device,
                      u32 width, u32 height) {
    if (!pimpl || !pimpl->context) {
        return;
    }
    auto& ri = pimpl->renderInterface;
    ri.device = &device;
    ri.ensurePipeline();
    ri.cmd = &cmd;
    ri.viewportWidth = width;
    ri.viewportHeight = height;
    pimpl->context->Render();
    cmd.clearScissor();
    ri.cmd = nullptr;
}

void UiSystem::processMouseMove(i32 x, i32 y) {
    if (pimpl && pimpl->context) {
        const Impl::InputScope scope { *pimpl, true };
        pimpl->context->ProcessMouseMove(x, y, 0);
    }
}

void UiSystem::processMouseButton(i32 button, bool down) {
    if (pimpl && pimpl->context) {
        const Impl::InputScope scope { *pimpl, true };
        if (down) {
            pimpl->context->ProcessMouseButtonDown(button, 0);
        } else {
            pimpl->context->ProcessMouseButtonUp(button, 0);
        }
    }
}

void UiSystem::processMouseWheel(f32 delta) {
    if (pimpl && pimpl->context) {
        const Impl::InputScope scope { *pimpl, true };
        pimpl->context->ProcessMouseWheel(-delta, 0);
    }
}

void UiSystem::processKey(platform::Key key, bool down) {
    if (!pimpl || !pimpl->context) {
        return;
    }
    if (key == platform::Key::Shift) {
        pimpl->shiftDown = down;
    } else if (key == platform::Key::Ctrl) {
        pimpl->ctrlDown = down;
    }
    const Rml::Input::KeyIdentifier rmlKey = rmlKeyFor(key);
    if (rmlKey == Rml::Input::KI_UNKNOWN) {
        return;
    }
    const Impl::InputScope scope { *pimpl, true };
    if (down) {
        pimpl->context->ProcessKeyDown(rmlKey, pimpl->rmlModifiers());
    } else {
        pimpl->context->ProcessKeyUp(rmlKey, pimpl->rmlModifiers());
    }
}

void UiSystem::processTextInput(const str& utf8) {
    if (pimpl && pimpl->context && !utf8.empty()) {
        const Impl::InputScope scope { *pimpl, true };
        pimpl->context->ProcessTextInput(Rml::String { utf8 });
    }
}

bool UiSystem::textFieldFocused() const {
    if (!pimpl || !pimpl->context) {
        return false;
    }
    const Rml::Element* focus = pimpl->context->GetFocusElement();
    if (!focus) {
        return false;
    }
    const Rml::String& tag = focus->GetTagName();
    return tag == "input" || tag == "textarea";
}

// --- Gamepad / keyboard focus navigation ---------------------------------------

namespace {

// A navigation target the way RmlUi's own spatial search defines one
// (ElementDocument's CanFocusElement): visible + `tab-index: auto`.
bool isNavigable(Rml::Element* element) {
    return element->IsVisible() &&
           element->GetComputedValues().tab_index() ==
               Rml::Style::TabIndex::Auto;
}

// First navigable element in document order; with preferSelected, only
// one that also carries the "selected" class (item rows keep the pad on
// the picked row across a data-for rebuild).
Rml::Element* findFocusable(Rml::Element* element, bool preferSelected) {
    const int count = element->GetNumChildren();
    for (int i = 0; i < count; ++i) {
        Rml::Element* child = element->GetChild(i);
        if (!child->IsVisible()) {
            continue; // display:none subtree (data-if off, hidden doc)
        }
        if (isNavigable(child) &&
            (!preferSelected || child->IsClassSet("selected"))) {
            return child;
        }
        if (Rml::Element* inner = findFocusable(child, preferSelected)) {
            return inner;
        }
    }
    return nullptr;
}

} // namespace

bool UiSystem::focusFirst(const str& documentPath) {
    if (!pimpl || !pimpl->context) {
        return false;
    }
    const auto it = pimpl->documents.find(documentPath);
    if (it == pimpl->documents.end()) {
        return false;
    }
    Rml::Element* target = findFocusable(it->second, true);
    if (!target) {
        target = findFocusable(it->second, false);
    }
    if (!target || !target->Focus(true)) {
        return false; // screen with nothing focusable (plain text)
    }
    target->ScrollIntoView(Rml::ScrollAlignment::Nearest);
    return true;
}

bool UiSystem::hasNavigableFocus() const {
    if (!pimpl || !pimpl->context) {
        return false;
    }
    // Walk up like RmlUi's arrow handling does (GetNearestFocusable):
    // a click can land the focus on a row's inner column div.
    for (Rml::Element* e = pimpl->context->GetFocusElement(); e;
         e = e->GetParentNode()) {
        if (isNavigable(e)) {
            return true;
        }
    }
    return false;
}

bool UiSystem::activateFocused() {
    if (!pimpl || !pimpl->context) {
        return false;
    }
    for (Rml::Element* e = pimpl->context->GetFocusElement(); e;
         e = e->GetParentNode()) {
        if (isNavigable(e)) {
            const Impl::InputScope scope { *pimpl, true };
            e->Click(); // the same click event a mouse press dispatches
            return true;
        }
    }
    return false;
}

// --- Data models ------------------------------------------------------------

bool UiSystem::createModel(const UiModelDesc& desc) {
    if (!pimpl || !pimpl->context) {
        return false;
    }
    if (pimpl->models.contains(desc.name)) {
        return true; // idempotent (scene re-enter)
    }
    Rml::DataModelConstructor constructor =
        pimpl->context->CreateDataModel(desc.name);
    if (!constructor) {
        LOG_ERROR("RmlUi: data model '{}' creation failed", desc.name);
        return false;
    }
    auto store = std::make_unique<Impl::ModelStore>();
    for (const str& name : desc.numbers) {
        constructor.Bind(name, &store->numbers[name]);
    }
    for (const str& name : desc.strings) {
        constructor.Bind(name, &store->strings[name]);
    }
    for (const str& name : desc.bools) {
        constructor.Bind(name, &store->bools[name]);
    }
    if (desc.rows) {
        // The row struct/array types live in the context-wide register:
        // register them once, the first model that asks.
        if (!pimpl->rowTypeRegistered) {
            if (auto rowHandle = constructor.RegisterStruct<UiRow>()) {
                rowHandle.RegisterMember("id", &UiRow::id);
                rowHandle.RegisterMember("c0", &UiRow::c0);
                rowHandle.RegisterMember("c1", &UiRow::c1);
                rowHandle.RegisterMember("c2", &UiRow::c2);
                rowHandle.RegisterMember("c3", &UiRow::c3);
                rowHandle.RegisterMember("c4", &UiRow::c4);
                rowHandle.RegisterMember("selected", &UiRow::selected);
                rowHandle.RegisterMember("tag", &UiRow::tag);
            }
            constructor.RegisterArray<vector<UiRow>>();
            pimpl->rowTypeRegistered = true;
        }
        constructor.Bind("rows", &store->rows);
    }
    for (const str& event : desc.events) {
        const str modelName = desc.name;
        Impl* impl = pimpl.get();
        constructor.BindEventCallback(
            event,
            [impl, modelName, event](Rml::DataModelHandle, Rml::Event& source,
                                     const Rml::VariantList& variants) {
                if (!impl->eventHandler ||
                    (source == Rml::EventId::Change && !impl->playerInput)) {
                    return;
                }
                vector<str> args;
                args.reserve(variants.size());
                for (const Rml::Variant& variant : variants) {
                    args.push_back(variant.Get<Rml::String>());
                }
                impl->eventHandler(modelName, event, args);
            });
    }
    store->handle = constructor.GetModelHandle();
    pimpl->models.emplace(desc.name, std::move(store));
    return true;
}

void UiSystem::setModelEventHandler(UiModelEventHandler handler) {
    if (pimpl) {
        pimpl->eventHandler = std::move(handler);
    }
}

void UiSystem::setNumber(const str& model, const str& slot, f64 value) {
    if (!pimpl) {
        return;
    }
    const auto it = pimpl->models.find(model);
    if (it == pimpl->models.end()) {
        return;
    }
    const auto slotIt = it->second->numbers.find(slot);
    if (slotIt == it->second->numbers.end() || slotIt->second == value) {
        return;
    }
    slotIt->second = value;
    it->second->handle.DirtyVariable(slot);
}

void UiSystem::setString(const str& model, const str& slot,
                         const str& value) {
    if (!pimpl) {
        return;
    }
    const auto it = pimpl->models.find(model);
    if (it == pimpl->models.end()) {
        return;
    }
    const auto slotIt = it->second->strings.find(slot);
    if (slotIt == it->second->strings.end() || slotIt->second == value) {
        return;
    }
    slotIt->second = value;
    it->second->handle.DirtyVariable(slot);
}

void UiSystem::setBool(const str& model, const str& slot, bool value) {
    if (!pimpl) {
        return;
    }
    const auto it = pimpl->models.find(model);
    if (it == pimpl->models.end()) {
        return;
    }
    const auto slotIt = it->second->bools.find(slot);
    if (slotIt == it->second->bools.end() || slotIt->second == value) {
        return;
    }
    slotIt->second = value;
    it->second->handle.DirtyVariable(slot);
}

str UiSystem::getString(const str& model, const str& slot) const {
    if (!pimpl) {
        return {};
    }
    const auto it = pimpl->models.find(model);
    if (it == pimpl->models.end()) {
        return {};
    }
    const auto slotIt = it->second->strings.find(slot);
    return slotIt != it->second->strings.end() ? str { slotIt->second }
                                               : str {};
}

void UiSystem::setRows(const str& model, vector<UiRow> rows) {
    if (!pimpl) {
        return;
    }
    const auto it = pimpl->models.find(model);
    if (it == pimpl->models.end()) {
        return;
    }
    if (it->second->rows == rows) {
        return; // dirtying rebuilds the data-for — not on unchanged data
    }
    it->second->rows = std::move(rows);
    it->second->handle.DirtyVariable("rows");
}

} // namespace ui
