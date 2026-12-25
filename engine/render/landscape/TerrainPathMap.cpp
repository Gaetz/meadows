#include "engine/render/landscape/TerrainPathMap.hpp"

#include <cmath>
#include <utility>

#include "engine/core/Jobs.hpp"
#include "engine/render/landscape/CliffDressing.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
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

namespace {

constexpr f32 kTexel =
    TerrainPathMap::kSpan / static_cast<f32>(TerrainPathMap::kSize);

u8 toByte(f32 v) {
    return static_cast<u8>(glm::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

// Paints one chunk's talus in the map's fourth channel.
void paintTalus(const TerrainParams& params, const CliffTops& tops,
                const Vec2& origin, vector<u8>& texels) {
    constexpr i32 kSize = static_cast<i32>(TerrainPathMap::kSize);
    const f32 span = static_cast<f32>(tops.cells);
    const auto from = [](f32 v) {
        return glm::clamp(static_cast<i32>(std::ceil(v / kTexel - 0.5f)), 0,
                          kSize);
    };
    for (i32 row = from(tops.z0 - origin.y);
         row < from(tops.z0 + span - origin.y); ++row) {
        const f32 z = origin.y + (static_cast<f32>(row) + 0.5f) * kTexel;
        for (i32 col = from(tops.x0 - origin.x);
             col < from(tops.x0 + span - origin.x); ++col) {
            const f32 x = origin.x + (static_cast<f32>(col) + 0.5f) * kTexel;
            u8& out = texels[(static_cast<size_t>(row) * kSize +
                              static_cast<size_t>(col)) *
                                 4 +
                             3];
            // Under a block it runs on, or the filter would thin it at the
            // very foot.
            const f32 top = tops.topAt(x, z);
            if (top > 0.5f * CliffTops::kNone) {
                out = glm::max<u8>(out, 200);
                continue;
            }
            const i32 near = tops.nearest[static_cast<size_t>(
                static_cast<i32>(z - tops.z0) * tops.cells +
                static_cast<i32>(x - tops.x0))];
            if (near < 0 ||
                glm::distance(Vec2 { static_cast<f32>(near % tops.cells),
                                     static_cast<f32>(near / tops.cells) },
                              Vec2 { x - tops.x0, z - tops.z0 }) >
                    CliffTops::kTalusReach + 1.0f) {
                continue;
            }
            out = glm::max(out, toByte(tops.talusAt(
                                    params, x, z,
                                    terrain::height(params, x, z))));
        }
    }
}

} // namespace

void TerrainPathMap::update(rhi::Device& device, const TerrainParams& params,
                            const Vec3& focus,
                            const std::optional<Cliffs>& cliffs,
                            u32 generation) {
    mailbox.drain([&](Baked& done) {
        bind(device, done.texels->data(), kSize);
        center = done.center;
        if (!done.talus) {
            bakedField = done.field;
            hasPaths = done.field != nullptr;
            pathTexels = done.texels;
            talusAt = Vec2 { 1.0e9f }; // painted over
        }
    });
    if (mailbox.busy() || (!params.paths && !bakedField && !cliffs)) {
        return;
    }
    const Vec2 want { focus.x, focus.z };
    if (params.paths != bakedField ||
        mailbox.strayed(center, want, kStray)) {
        kickPaths(params.paths, want);
        return;
    }
    if (!pathTexels || !cliffs ||
        (generation == talusGeneration &&
         glm::distance(want, talusAt) < kTalusStray)) {
        return;
    }
    talusAt = want;
    talusGeneration = generation;
    mailbox.kick([params, blocks = *cliffs, paths = pathTexels, at = center](
                     Baked& baked, const std::atomic<bool>& stop) {
        baked.center = at;
        baked.talus = true;
        auto texels = std::make_shared<vector<u8>>(*paths);
        for (const sptr<const CliffTops>& tops : blocks) {
            if (stop.load(std::memory_order_relaxed)) {
                return;
            }
            paintTalus(params, *tops, at - Vec2 { kSpan * 0.5f }, *texels);
        }
        baked.texels = std::move(texels);
    });
}

void TerrainPathMap::kickPaths(sptr<const PathField> paths,
                               const Vec2& want) {
    mailbox.kick([field = std::move(paths),
                  want](Baked& baked, const std::atomic<bool>& stop) {
        baked.center = want;
        baked.field = field;
        // Far from every path, absent, no talus.
        auto texels = std::make_shared<vector<u8>>(
            static_cast<size_t>(kSize) * kSize * 4, u8 { 0 });
        const f32 originX = want.x - kSpan * 0.5f;
        const f32 originZ = want.y - kSpan * 0.5f;
        for (u32 row = 0; row < kSize; ++row) {
            if (stop.load(std::memory_order_relaxed)) {
                return; // shutdown: the mailbox drops the partial bake
            }
            const f32 z = originZ + (static_cast<f32>(row) + 0.5f) * kTexel;
            for (u32 col = 0; col < kSize; ++col) {
                u8* out = &(*texels)[(static_cast<size_t>(row) * kSize + col) *
                                     4];
                if (!field) {
                    out[0] = 255;
                    continue;
                }
                const f32 x = originX + (static_cast<f32>(col) + 0.5f) * kTexel;
                const PathField::Sample s = field->sample(x, z);
                out[0] = toByte(s.distance / PathField::kReach);
                out[1] = toByte(s.strength);
                out[2] = toByte(s.country / PathField::kCountrySlopeMax);
            }
        }
        baked.texels = std::move(texels);
    });
}

} // namespace render
