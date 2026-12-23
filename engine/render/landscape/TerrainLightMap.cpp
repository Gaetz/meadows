#include "engine/render/landscape/TerrainLightMap.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <utility>

#include "engine/core/Jobs.hpp"
#include "engine/core/Math.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/rhi/Device.hpp"

namespace render {

namespace {

// One texel of the bake: sun visibility + sky openness at (x, z).
// Pure CPU over the deterministic height function (patches included) —
// worker-safe by construction. `field` (nullable): the shared height
// pyramid — the ~89 samples per texel then read grids (footprint
// growing with the march distance) instead of the pointwise function;
// this is what turned the bake from minutes into ~a second
// (docs/archive/chantiers/CPU-PERF.md). Null = the exact path, bit-identical to before.
// `skyIn` (nullable): the texel's sky openness from the previous bake
// of the same ground — the openness loop is skipped and the value
// copied (TerrainLightMap::lastPixels).
void bakeTexel(const TerrainParams& params,
               const HeightField::Snapshot* field, f32 x, f32 z,
               const Vec3& sun, const u8* skyIn, u8& outSun, u8& outSky,
               f32& outHeight) {
    const auto ground = [&](f32 sx, f32 sz, f32 minTexel) {
        return field ? field->heightCoarse(sx, sz, minTexel)
                     : terrain::height(params, sx, sz);
    };
    const f32 h0 = ground(x, z, 4.0f) + 1.2f; // eye-ish height
    outHeight = h0;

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

// Mean of a kSize² byte grid over the square of `radius` texels around
// each texel (clamped at the borders), through a summed-area table.
class BoxMean {
public:
    BoxMean(const vector<u8>& values, u32 size)
        : size(size), sums(static_cast<size_t>(size + 1) * (size + 1), 0) {
        for (u32 row = 0; row < size; ++row) {
            u32 rowSum = 0;
            for (u32 col = 0; col < size; ++col) {
                rowSum += values[static_cast<size_t>(row) * size + col];
                at(col + 1, row + 1) = at(col + 1, row) + rowSum;
            }
        }
    }

    // In [0, 1] for bytes read as 0..255.
    f32 mean(i32 col, i32 row, i32 radius) const {
        const i32 last = static_cast<i32>(size);
        const u32 x0 = static_cast<u32>(glm::clamp(col - radius, 0, last));
        const u32 x1 =
            static_cast<u32>(glm::clamp(col + radius + 1, 0, last));
        const u32 z0 = static_cast<u32>(glm::clamp(row - radius, 0, last));
        const u32 z1 =
            static_cast<u32>(glm::clamp(row + radius + 1, 0, last));
        const u32 area = (x1 - x0) * (z1 - z0);
        if (area == 0) {
            return 0.0f;
        }
        const u32 sum = get(x1, z1) - get(x0, z1) - get(x1, z0) + get(x0, z0);
        return static_cast<f32>(sum) / (255.0f * static_cast<f32>(area));
    }

private:
    u32& at(u32 col, u32 row) {
        return sums[static_cast<size_t>(row) * (size + 1) + col];
    }
    u32 get(u32 col, u32 row) const {
        return sums[static_cast<size_t>(row) * (size + 1) + col];
    }

    u32 size;
    vector<u32> sums;
};

// B and A of the bake — the sunlight the terrain sends back, gathered on
// the texel grid itself (no terrain evaluation: `heights` and the sun
// channel are the first pass's).
//   B "ground return": how sunlit the ground around the texel is — the
//     mean over ~75 m of (sun visibility x cosine of the sun on the
//     slope). A flat sunlit plain gives sun.y.
//   A "slope return": the same quantity on the terrain that rises ABOVE
//     the texel's horizon, weighted by the solid angle it takes of an
//     up-facing receiver's hemisphere (8 azimuths, ~290 m reach). A
//     sunlit valley wall lights the valley floor and the shaded wall
//     facing it.
// Returns false when `stop` was raised.
bool bakeSunReturn(vector<u8>& pixels, const vector<f32>& heights,
                   const Vec3& sun, f32 texel,
                   const std::atomic<bool>& stop) {
    constexpr u32 n = TerrainLightMap::kSize;
    constexpr i32 kGroundRadius = 12; // texels
    constexpr i32 kSmoothRadius = 1; // half-resolution texels
    constexpr i32 kSteps[] = { 3, 6, 12, 24, 48, 96 }; // texels
    const auto heightAt = [&](i32 col, i32 row) {
        const i32 last = static_cast<i32>(n) - 1;
        return heights[static_cast<size_t>(glm::clamp(row, 0, last)) * n +
                       static_cast<size_t>(glm::clamp(col, 0, last))];
    };

    // Sunlight received per texel: visibility x cosine on the slope.
    vector<u8> lit(static_cast<size_t>(n) * n, 0);
    for (u32 row = 0; row < n; ++row) {
        for (u32 col = 0; col < n; ++col) {
            const i32 c = static_cast<i32>(col);
            const i32 r = static_cast<i32>(row);
            const Vec3 normal = glm::normalize(Vec3 {
                heightAt(c - 1, r) - heightAt(c + 1, r), 2.0f * texel,
                heightAt(c, r - 1) - heightAt(c, r + 1) });
            const size_t at = static_cast<size_t>(row) * n + col;
            const f32 visible = static_cast<f32>(pixels[at * 4]) / 255.0f;
            lit[at] = static_cast<u8>(
                glm::clamp(visible * glm::dot(normal, sun), 0.0f, 1.0f) *
                255.0f);
        }
    }
    if (stop.load(std::memory_order_relaxed)) {
        return false;
    }
    const BoxMean ground { lit, n };

    // The slope return varies slowly: gathered on every other texel.
    constexpr u32 half = n / 2;
    vector<u8> slope(static_cast<size_t>(half) * half, 0);
    core::parallelRows(n, [&](u32 row) {
        if (stop.load(std::memory_order_relaxed)) {
            return;
        }
        for (u32 col = 0; col < n; ++col) {
            const i32 c = static_cast<i32>(col);
            const i32 r = static_cast<i32>(row);
            const size_t at = static_cast<size_t>(row) * n + col;
            pixels[at * 4 + 2] = static_cast<u8>(
                glm::clamp(ground.mean(c, r, kGroundRadius), 0.0f, 1.0f) *
                255.0f);
            if ((row | col) & 1u) {
                continue;
            }

            const f32 h0 = heights[at];
            f32 gathered = 0.0f;
            for (u32 a = 0; a < 8; ++a) {
                const f32 angle = static_cast<f32>(a) * (core::kTau / 8.0f);
                const f32 dx = std::cos(angle);
                const f32 dz = std::sin(angle);
                // sin² of the horizon's elevation so far: what a step
                // adds above it is the solid angle it newly covers.
                f32 horizon = 0.0f;
                for (const i32 step : kSteps) {
                    const f32 t = static_cast<f32>(step);
                    const i32 sc = c + static_cast<i32>(std::lround(dx * t));
                    const i32 sr = r + static_cast<i32>(std::lround(dz * t));
                    const f32 rise = (heightAt(sc, sr) - h0) / (t * texel);
                    if (rise <= 0.0f) {
                        continue;
                    }
                    const f32 sin2 = rise * rise / (1.0f + rise * rise);
                    if (sin2 > horizon) {
                        gathered += ground.mean(sc, sr, step / 3) *
                                    (sin2 - horizon);
                        horizon = sin2;
                    }
                }
            }
            slope[static_cast<size_t>(row / 2) * half + col / 2] =
                static_cast<u8>(glm::clamp(gathered / 8.0f, 0.0f, 1.0f) *
                                255.0f);
        }
    });
    if (stop.load(std::memory_order_relaxed)) {
        return false;
    }
    const BoxMean smooth { slope, half };
    for (u32 row = 0; row < n; ++row) {
        for (u32 col = 0; col < n; ++col) {
            pixels[(static_cast<size_t>(row) * n + col) * 4 + 3] =
                static_cast<u8>(smooth.mean(static_cast<i32>(col / 2),
                                            static_cast<i32>(row / 2),
                                            kSmoothRadius) *
                                255.0f);
        }
    }
    return true;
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
                 "{:.0f} ms (sun return {:.0f} ms), sky {}",
                 center.x, center.y, done.bakeMs, done.sunReturnMs,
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
        vector<f32> heights(static_cast<size_t>(kSize) * kSize, 0.0f);
        const f32 texel = kSpan / static_cast<f32>(kSize);
        const f32 originX = want.x - kSpan * 0.5f;
        const f32 originZ = want.y - kSpan * 0.5f;
        // A texel reads the ground and writes its own cells: the rows
        // are baked side by side (core::parallelRows), the map lands a
        // frame-count sooner after a teleport and is the same map.
        core::parallelRows(kSize, [&](u32 row) {
            if (stop.load(std::memory_order_relaxed)) {
                return;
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
                          px[1], heights[at / 4]);
            }
        });
        if (stop.load(std::memory_order_relaxed)) {
            return; // shutdown: the mailbox drops the partial bake
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (!bakeSunReturn(baked.pixels, heights, sun, texel, stop)) {
            return;
        }
        baked.sunReturnMs = std::chrono::duration<f64, std::milli>(
                                std::chrono::steady_clock::now() - t1)
                                .count();
        baked.bakeMs = std::chrono::duration<f64, std::milli>(
                           std::chrono::steady_clock::now() - t0)
                           .count();
    });
}

} // namespace render
