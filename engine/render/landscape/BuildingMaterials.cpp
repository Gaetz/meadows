#include "engine/render/landscape/BuildingMaterials.hpp"

#include "engine/assets/CookedTexture.hpp"
#include "engine/building/BuildingLayers.hpp"
#include "engine/core/Log.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

void BuildingMaterials::create(rhi::Device& device, const Paths& paths) {
    destroy();
    if (!device.caps().textureCompressionBC || paths.albedo.empty()) {
        return;
    }
    const auto load = [&](const str& path, rhi::TextureFormat expected) {
        const auto tex = assets::loadCookedTexture(path);
        if (!tex || tex->format != expected ||
            tex->arrayLayers != building::Layer_Count) {
            LOG_WARN("BuildingMaterials: '{}' missing, of the wrong format "
                     "or not {} layers — buildings draw unlit of texture",
                     path, static_cast<u32>(building::Layer_Count));
            return rhi::TextureHandle {};
        }
        return device.createTexture(tex->desc(), tex->payload.data());
    };
    albedo = { device, load(paths.albedo, rhi::TextureFormat::BC7_SRGB) };
    normal = { device, load(paths.normal, rhi::TextureFormat::BC5_UNORM) };
    orm = { device, load(paths.orm, rhi::TextureFormat::BC7_UNORM) };
    height = { device, load(paths.height, rhi::TextureFormat::R16_UNORM) };
    if (albedo.id() == 0 || normal.id() == 0 || orm.id() == 0 ||
        height.id() == 0) {
        destroy();
        return;
    }
    sampler = { device,
                device.createSampler({ .mipmapFilter = true,
                                       .addressU = rhi::AddressMode::Repeat,
                                       .addressV = rhi::AddressMode::Repeat,
                                       .maxAnisotropy = 8.0f }) };
    group = { device,
              device.createBindGroup(
                  { .entries = { { .binding = 0,
                                   .texture = albedo,
                                   .sampler = sampler },
                                 { .binding = 3,
                                   .texture = height,
                                   .sampler = sampler },
                                 { .binding = 8,
                                   .texture = normal,
                                   .sampler = sampler },
                                 { .binding = 9,
                                   .texture = orm,
                                   .sampler = sampler } } }) };
    LOG_INFO("BuildingMaterials: cooked arrays loaded ({} layers)",
             static_cast<u32>(building::Layer_Count));
}

void BuildingMaterials::destroy() {
    group.reset();
    sampler.reset();
    albedo.reset();
    normal.reset();
    orm.reset();
    height.reset();
}

} // namespace render
