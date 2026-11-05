#include "engine/render/landscape/TerrainLightMap.hpp"

#include <chrono>
#include <cmath>
#include <utility>

#include "engine/core/Jobs.hpp"
#include "engine/core/Math.hpp"
#include "engine/core/Log.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

namespace {

// One texel of the bake: sun visibility + sky openness at (x, z).
// Pure CPU over the deterministic height function (patches included) —
// worker-safe by construction. `field` (nullable): the shared height
// pyramid — the ~89 samples per texel then read grids (footprint
// growing with the march distance) instead of the pointwise function;
// this is what turned the bake from minutes into ~a second
// (docs/CPU-PERF.md). Null = the exact path, bit-identical to before.
// `skyIn` (nullable): the texel's sky openness from the previous bake
// of the same ground — the openness loop is skipped and the value
// copied (TerrainLightMap::lastPixels).
void bakeTexel(const TerrainParams& params,
               const HeightField::Snapshot* field, f32 x, f32 z,
               const Vec3& sun, const u8* skyIn, u8& outSun, u8& outSky) {
    const auto ground = [&](f32 sx, f32 sz, f32 minTexel) {
        return field ? field->heightCoarse(sx, sz, minTexel)
                     : terrain::height(params, sx, sz);
    };
    const f32 h0 = ground(x, z, 4.0f) + 1.2f; // eye-ish height

    // R — sun visibility: march toward the sun; blocked when the terrain
    // rises above the ray. Soft edge: accumulate how far above.
    f32 sunVis = 1.0f;
    if (sun.y > 0.01f) {
        const f32 horiz =
            std::sqrt(glm::max(sun.x * sun.x + sun.z * sun.z, 1e-6f));
        const f32 slopeUp = sun.y / horiz; // rise per horizontal meter
        f32 t = 10.0f;
        for (u32 i = 0; i < 24; ++i) {
            const f32 rise = ground(x + sun.x / horiz * t,
                                    z + sun.z / horiz * t,
                                    glm::max(4.0f, 0.03f * t)) -
                             (h0 + slopeUp * t);
            if (rise > 0.0f) {
                sunVis = 0.0f;
                break;
            }
            t *= 1.22f; // ~10 m -> ~1 km, geometric
        }
    }

    outSun = static_cast<u8>(glm::clamp(sunVis, 0.0f, 1.0f) * 255.0f);
    if (skyIn) {
        outSky = *skyIn;
        return;
    }
    // G — sky openness: 8 azimuth horizon angles, ~200 m reach.
    f32 openness = 0.0f;
    for (u32 a = 0; a < 8; ++a) {
        const f32 angle = static_cast<f32>(a) * (core::kTau / 8.0f);
        const f32 dx = std::cos(angle);
        const f32 dz = std::sin(angle);
        f32 maxSlope = 0.0f;
        f32 t = 8.0f;
        for (u32 i = 0; i < 8; ++i) {
            const f32 rise = ground(x + dx * t, z + dz * t, 4.0f) - h0;
            maxSlope = glm::max(maxSlope, rise / t);
            t *= 1.8f;
        }
        // Slope -> fraction of the azimuth's sky band left visible.
        openness += 1.0f - glm::clamp(maxSlope / (1.0f + maxSlope), 0.0f,
                                      1.0f);
    }
    openness /= 8.0f;
    outSky = static_cast<u8>(glm::clamp(openness, 0.0f, 1.0f) * 255.0f);
}

} // namespace

void TerrainLightMap::create(rhi::Device& device, core::JobSystem& jobSystem) {
    mailbox.create(jobSystem, "terrainLightMap");
    sampler = { device, device.createSampler({}) };
    // The texture is (re)created per landed bake — the RHI has no
    // texture update, and a rebuild every ~8 s costs nothing.
}

void TerrainLightMap::destroy(rhi::Device& device) {
    (void)device;
    // Orphan in-flight bakes: the mailbox generation must keep moving
    // ACROSS the reset (a fresh mailbox would restart it at zero).
    core::BakeMailbox<Baked> saved = std::move(mailbox);
    saved.reset();
    *this = TerrainLightMap {}; // the owning handles release themselves
    mailbox = std::move(saved);
}

void TerrainLightMap::update(rhi::Device& device, const TerrainParams& params,
                             const Vec3& focus, const Vec3& sunDirection,
                             sptr<const HeightField::Snapshot> field) {
    // 1. Land a finished bake (fresh texture + group — no RHI texture
    // update; a rebuild every sun step is negligible).
    mailbox.drain([&](Baked& done) {
        // Re-assignment releases the previous bake's texture and group.
        texture = { device, device.createTexture(
            { .width = kSize,
              .height = kSize,
              .format = rhi::TextureFormat::RGBA8,
              .filter = rhi::FilterMode::Linear,
              .usage = rhi::TextureUsage_Sampled },
            done.pixels.data()) };
        group = { device, device.createBindGroup(
            { .entries = { { .binding = 7,
                             .texture = texture,
                             .sampler = sampler } } }) };
        center = done.center;
        bakedSun = done.sun;
        lastFieldKey = done.fieldKey;
        lastContentStamp = done.contentStamp;
        lastSeed = done.seed;
        lastPixels = std::make_shared<const vector<u8>>(std::move(done.pixels));
        LOG_INFO("terrain light map baked: center ({:.0f}, {:.0f}) in "
                 "{:.0f} ms, sky {}",
                 center.x, center.y, done.bakeMs,
                 done.skyReused ? "reused" : "baked");
    });
    if (mailbox.busy()) {
        return;
    }

    // 2. Kick a re-bake when the (already-quantized) sun stepped or the
    // focus left the inner half of the map.
    const Vec2 focusXz { focus.x, focus.z };
    const bool sunMoved = glm::dot(bakedSun, sunDirection) < 0.99995f;
    const bool strayed = mailbox.strayed(center, focusXz, kSpan * 0.25f);
    if (!sunMoved && !strayed) {
        return;
    }
    // A sun step over unchanged ground keeps the baked center (the
    // focus is still inside its inner half) so every texel lands on
    // the same spot and the sky channel carries over.
    const bool skyReusable = !strayed && lastPixels &&
                             lastFieldKey == field.get() &&
                             lastContentStamp == params.contentStamp &&
                             lastSeed == params.seed;
    const Vec2 want = skyReusable ? center : focusXz;
    mailbox.kick([params, want, sun = sunDirection, field = std::move(field),
                  sky = skyReusable ? lastPixels : nullptr](
                     Baked& baked, const std::atomic<bool>& stop) {
        const auto t0 = std::chrono::steady_clock::now();
        baked.center = want;
        baked.sun = sun;
        baked.fieldKey = field.get();
        baked.contentStamp = params.contentStamp;
        baked.seed = params.seed;
        baked.skyReused = sky != nullptr;
        baked.pixels.resize(static_cast<size_t>(kSize) * kSize * 4, 255);
        const f32 texel = kSpan / static_cast<f32>(kSize);
        const f32 originX = want.x - kSpan * 0.5f;
        const f32 originZ = want.y - kSpan * 0.5f;
        for (u32 row = 0; row < kSize; ++row) {
            if (stop.load(std::memory_order_relaxed)) {
                return; // shutdown: the mailbox drops the partial bake
            }
            for (u32 col = 0; col < kSize; ++col) {
                u8* px = &baked.pixels[(static_cast<size_t>(row) * kSize +
                                        col) *
                                       4];
                const size_t at = (static_cast<size_t>(row) * kSize + col) * 4;
                bakeTexel(params, field.get(),
                          originX + (static_cast<f32>(col) + 0.5f) * texel,
                          originZ + (static_cast<f32>(row) + 0.5f) * texel,
                          sun, sky ? &(*sky)[at + 1] : nullptr, px[0],
                          px[1]);
                px[2] = 0;
                px[3] = 255;
            }
        }
        baked.bakeMs = std::chrono::duration<f64, std::milli>(
                           std::chrono::steady_clock::now() - t0)
                           .count();
    });
}

} // namespace render
