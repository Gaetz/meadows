#include "engine/render/landscape/TerrainPathMap.hpp"

#include <utility>

#include "engine/core/Jobs.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/terrain/PathField.hpp"

namespace render {

void TerrainPathMap::bind(rhi::Device& device, const u8* pixels, u32 size) {
    // Re-assignment releases the previous texture and group.
    texture = { device,
                device.createTexture({ .width = size,
                                       .height = size,
                                       .format = rhi::TextureFormat::RGBA8,
                                       .filter = rhi::FilterMode::Linear,
                                       .usage = rhi::TextureUsage_Sampled },
                                     pixels) };
    group = { device,
              device.createBindGroup({ .entries = { { .binding = 13,
                                                      .texture = texture,
                                                      .sampler = sampler } } }) };
}

void TerrainPathMap::create(rhi::Device& device, core::JobSystem& jobSystem) {
    mailbox.create(jobSystem, "terrainPathMap");
    sampler = { device, device.createSampler({}) };
    const u8 blank[4] = { 255, 0, 0, 0 }; // far from every path, absent
    bind(device, blank, 1);
}

void TerrainPathMap::destroy(rhi::Device& device) {
    (void)device;
    // Orphan in-flight bakes: the mailbox generation must keep moving
    // ACROSS the reset (a fresh mailbox would restart it at zero).
    core::BakeMailbox<Baked> saved = std::move(mailbox);
    saved.reset();
    const PathLook keptLook = look;
    *this = TerrainPathMap {}; // the owning handles release themselves
    look = keptLook;
    mailbox = std::move(saved);
}

void TerrainPathMap::update(rhi::Device& device, const TerrainParams& params,
                            const Vec3& focus) {
    mailbox.drain([&](Baked& done) {
        bind(device, done.texels.data(), kSize);
        center = done.center;
        bakedField = done.field;
        hasPaths = true;
    });
    if (mailbox.busy()) {
        return;
    }
    if (!params.paths) {
        // No path on this map: nothing to bake, the shader's gate closes.
        if (hasPaths || bakedField) {
            hasPaths = false;
            bakedField.reset();
        }
        return;
    }
    const Vec2 want { focus.x, focus.z };
    const bool changed = params.paths != bakedField;
    if (!changed && !mailbox.strayed(center, want, kSpan * 0.2f)) {
        return;
    }
    mailbox.kick([field = params.paths, want](Baked& baked,
                                              const std::atomic<bool>& stop) {
        baked.center = want;
        baked.field = field;
        baked.texels.resize(static_cast<size_t>(kSize) * kSize * 4);
        const f32 texel = kSpan / static_cast<f32>(kSize);
        const f32 originX = want.x - kSpan * 0.5f;
        const f32 originZ = want.y - kSpan * 0.5f;
        const auto toByte = [](f32 v) {
            return static_cast<u8>(glm::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        for (u32 row = 0; row < kSize; ++row) {
            if (stop.load(std::memory_order_relaxed)) {
                return; // shutdown: the mailbox drops the partial bake
            }
            const f32 z = originZ + (static_cast<f32>(row) + 0.5f) * texel;
            for (u32 col = 0; col < kSize; ++col) {
                const f32 x = originX + (static_cast<f32>(col) + 0.5f) * texel;
                const PathField::Sample s = field->sample(x, z);
                u8* out =
                    &baked.texels[(static_cast<size_t>(row) * kSize + col) * 4];
                out[0] = toByte(s.distance / PathField::kReach);
                out[1] = toByte(s.strength);
                out[2] = toByte(s.country / PathField::kCountrySlopeMax);
                out[3] = 255;
            }
        }
    });
}

} // namespace render
