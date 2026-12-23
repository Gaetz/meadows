#pragma once

#include <cmath>
#include <unordered_map>

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

// Baked-terrain base data. Headless data structs shared by the terrain
// height code (engine/render/landscape/TerrainNoise) and the world layer
// (world/terrain/TerrainRegions) that builds them from TerrainRegionForm
// records + `.trg` assets — same split as HeightPatches, and the same
// reason: world/ must not depend on engine/render/ (§2.10). Namespace kept
// as `render` for the same no-churn rationale as HeightPatches.
//
// A region is an ABSOLUTE height grid (meters) replacing the procedural
// base inside its rectangle; outside, the procedural base continues and
// the two blend over `edgeBlend` meters inside the rim. Sculpt deltas
// (HeightPatches) stay a separate layer applied on top — the three layers
// are never flattened together.

namespace render {

// The single default sea level (meters). Every pipeline-stage param
// struct and TerrainParams defaults to it; TileBake re-propagates the
// authoritative MacroParams::seaLevel into each stage at bake time, so
// a per-struct override never silently drifts.
constexpr f32 kDefaultSeaLevel = 21.0f;

struct TerrainRegion {
    f32 originX { 0.0f }; // world meters, min corner of the covered rect
    f32 originZ { 0.0f };
    f32 texelSize { 2.0f };   // meters per height texel
    f32 edgeBlend { 256.0f }; // meters of procedural<->baked blend inside
                              // the rim; 0 = hard edge (tests only)
    u32 width { 0 };  // height samples per row (x fastest)
    u32 height { 0 }; // rows along +Z
    vector<f32> heights; // meters, width * height, row-major

    // Coarse mask channels, all maskWidth x maskHeight (typically wider
    // texels than `heights`); empty until the generator fills them.
    // detailAmp scales the runtime detail noise; the others feed splat,
    // scatter and water systems.
    u32 maskWidth { 0 };
    u32 maskHeight { 0 };
    vector<u8> detailAmp; // 0..255 -> 0..1 multiplier
    vector<u8> flow;      // log-scaled drainage
    vector<u8> wetness;
    vector<u8> beach;
    vector<u8> biome; // biome palette index, nearest-sampled
    // Bare-rock exposure on steep eroded faces (strata-banded, scree
    // subtracted) — drives the cliff material. May be empty (older or
    // debug bakes): sample with a 0 fallback.
    vector<u8> rockExposure;

    // Legacy solved-water fields (the purged option-D per-tile solve):
    // no writer, no reader — kept only so the TRG3 format and older
    // cache files stay readable. New bakes ship dims 0.
    u32 waterWidth { 0 };
    u32 waterHeight { 0 };
    f32 waterTexel { 8.0f };
    vector<f32> waterSurface; // meters, absolute; 0 where dry
    vector<u16> waterDepth;   // 1/32 m
    vector<i8> waterVelX;     // 0.1 m/s, depth-averaged current
    vector<i8> waterVelZ;
    vector<u8> waterFlux;

    // Runtime detail-noise character inside this region (from
    // TerrainRegionForm). Zero amplitude = the grid is exact (debug bakes
    // of the procedural terrain, which already contains its own detail).
    f32 detailAmplitude { 0.0f };
    f32 detailWavelength { 60.0f };
    i32 detailOctaves { 3 };

    f32 spanX() const { return static_cast<f32>(width - 1) * texelSize; }
    f32 spanZ() const { return static_cast<f32>(height - 1) * texelSize; }

    bool contains(f32 x, f32 z) const {
        return width >= 2 && height >= 2 && x >= originX && z >= originZ &&
               x <= originX + spanX() && z <= originZ + spanZ();
    }
};

struct TerrainBase {
    // Ascending order is the blend order. Regions are SHARED-IMMUTABLE:
    // a published region's buffers are never mutated in place (sculpt
    // rides HeightPatches; a re-bake replaces the handle), so copying a
    // TerrainBase on publish copies handles, not the ~18 MB of buffers
    // per region (docs/archive/chantiers/CPU-PERF.md).
    vector<sptr<const TerrainRegion>> regions;

    // Optional accelerator over the per-sample region scan: world-lattice
    // cell -> ASCENDING indices of the regions whose rect intersects it.
    // Ascending is load-bearing — the overlap-band float accumulation in
    // terrain::height() must visit regions in the same order as the
    // linear scan to stay bit-identical. Empty map = linear scan (tests
    // and tools that assemble a bare TerrainBase stay correct unchanged);
    // producers call buildIndex() after regions are final — a published
    // TerrainBase is immutable, so the index never goes stale.
    std::unordered_map<u64, vector<u32>> cellIndex;
    static constexpr f32 kIndexCell = 4096.0f;

    static u64 cellKey(i32 cx, i32 cz) {
        return (static_cast<u64>(static_cast<u32>(cx)) << 32) |
               static_cast<u64>(static_cast<u32>(cz));
    }

    void buildIndex() {
        cellIndex.clear();
        for (u32 i = 0; i < static_cast<u32>(regions.size()); ++i) {
            const TerrainRegion& r = *regions[i];
            if (r.width < 2 || r.height < 2) {
                continue; // contains() is always false for these
            }
            const i32 cx0 =
                static_cast<i32>(std::floor(r.originX / kIndexCell));
            const i32 cx1 = static_cast<i32>(
                std::floor((r.originX + r.spanX()) / kIndexCell));
            const i32 cz0 =
                static_cast<i32>(std::floor(r.originZ / kIndexCell));
            const i32 cz1 = static_cast<i32>(
                std::floor((r.originZ + r.spanZ()) / kIndexCell));
            for (i32 cz = cz0; cz <= cz1; ++cz) {
                for (i32 cx = cx0; cx <= cx1; ++cx) {
                    // push_back over ascending i keeps buckets sorted.
                    cellIndex[cellKey(cx, cz)].push_back(i);
                }
            }
        }
    }

    // The candidate regions for (x, z) when the index is built, else
    // null (caller falls back to the linear scan). A missing bucket
    // returns a static empty list — no region covers that cell.
    const vector<u32>* bucketAt(f32 x, f32 z) const {
        if (cellIndex.empty()) {
            return nullptr;
        }
        static const vector<u32> kEmpty;
        const auto it = cellIndex.find(
            cellKey(static_cast<i32>(std::floor(x / kIndexCell)),
                    static_cast<i32>(std::floor(z / kIndexCell))));
        return it != cellIndex.end() ? &it->second : &kEmpty;
    }

    const TerrainRegion* regionAt(f32 x, f32 z) const {
        if (const vector<u32>* bucket = bucketAt(x, z)) {
            for (const u32 i : *bucket) {
                if (regions[i]->contains(x, z)) {
                    return regions[i].get();
                }
            }
            return nullptr;
        }
        for (const sptr<const TerrainRegion>& region : regions) {
            if (region->contains(x, z)) {
                return region.get();
            }
        }
        return nullptr;
    }
};

namespace terrain {

inline f32 catmullRom(f32 p0, f32 p1, f32 p2, f32 p3, f32 t) {
    return p1 +
           0.5f * t *
               (p2 - p0 +
                t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 +
                     t * (3.0f * (p1 - p2) + p3 - p0)));
}

// Bicubic Catmull-Rom sample of the region's height grid, edge-clamped.
// Bicubic (not bilinear) is load-bearing: central-difference normals over
// a bilinear surface facet at every texel of the macro grid. Catmull-Rom
// passes through the samples and is C1 — enough, the detail noise on top
// masks the residual.
inline f32 baseHeight(const TerrainRegion& r, f32 x, f32 z) {
    const f32 u = (x - r.originX) / r.texelSize;
    const f32 v = (z - r.originZ) / r.texelSize;
    const f32 fu = std::floor(u);
    const f32 fv = std::floor(v);
    const i32 iu = static_cast<i32>(fu);
    const i32 iv = static_cast<i32>(fv);
    const f32 tu = u - fu;
    const f32 tv = v - fv;
    const auto at = [&](i32 cx, i32 cz) {
        cx = glm::clamp(cx, 0, static_cast<i32>(r.width) - 1);
        cz = glm::clamp(cz, 0, static_cast<i32>(r.height) - 1);
        return r.heights[static_cast<size_t>(cz) * r.width +
                         static_cast<size_t>(cx)];
    };
    f32 rows[4];
    for (i32 j = 0; j < 4; ++j) {
        const i32 cz = iv - 1 + j;
        rows[j] = catmullRom(at(iu - 1, cz), at(iu, cz), at(iu + 1, cz),
                             at(iu + 2, cz), tu);
    }
    return catmullRom(rows[0], rows[1], rows[2], rows[3], tv);
}

// 1 at edgeBlend meters (or more) inside the region rect, 0 on the rim —
// smoothstep between. mix(procedural, baked, edgeWeight) is exact at both
// ends, so the border is seam-free by construction.
inline f32 edgeWeight(const TerrainRegion& r, f32 x, f32 z) {
    const f32 dx = glm::min(x - r.originX, r.originX + r.spanX() - x);
    const f32 dz = glm::min(z - r.originZ, r.originZ + r.spanZ() - z);
    const f32 d = glm::min(dx, dz);
    if (r.edgeBlend <= 0.0f) {
        return d >= 0.0f ? 1.0f : 0.0f;
    }
    const f32 t = glm::clamp(d / r.edgeBlend, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// The mask grid's texel size (meters per texel, per axis): the mask
// spans the region with maskWidth x maskHeight samples, edge to edge.
// Requires maskWidth, maskHeight >= 2.
inline Vec2 maskTexelSize(const TerrainRegion& r) {
    return { r.spanX() / static_cast<f32>(r.maskWidth - 1),
             r.spanZ() / static_cast<f32>(r.maskHeight - 1) };
}

// A world point in continuous mask-texel coordinates, UNCLAMPED: the
// one mapping every mask reader (bilinear, nearest, footprint) builds on.
inline Vec2 maskTexelOf(const TerrainRegion& r, f32 x, f32 z) {
    const Vec2 texel = maskTexelSize(r);
    return { (x - r.originX) / texel.x, (z - r.originZ) / texel.y };
}

// Bilinear sample of a u8 mask channel in [0, 1]; `fallback` where the
// channel is not baked.
inline f32 maskSample(const TerrainRegion& r, const vector<u8>& channel,
                      f32 x, f32 z, f32 fallback) {
    if (channel.empty() || r.maskWidth < 2 || r.maskHeight < 2) {
        return fallback;
    }
    const Vec2 uv = maskTexelOf(r, x, z);
    const f32 u = glm::clamp(uv.x, 0.0f, static_cast<f32>(r.maskWidth - 1));
    const f32 v = glm::clamp(uv.y, 0.0f, static_cast<f32>(r.maskHeight - 1));
    const u32 u0 = glm::min(static_cast<u32>(u), r.maskWidth - 2);
    const u32 v0 = glm::min(static_cast<u32>(v), r.maskHeight - 2);
    const f32 tu = u - static_cast<f32>(u0);
    const f32 tv = v - static_cast<f32>(v0);
    const auto at = [&](u32 cx, u32 cz) {
        return static_cast<f32>(channel[static_cast<size_t>(cz) *
                                            r.maskWidth +
                                        cx]) *
               (1.0f / 255.0f);
    };
    const f32 a = at(u0, v0) + (at(u0 + 1, v0) - at(u0, v0)) * tu;
    const f32 b =
        at(u0, v0 + 1) + (at(u0 + 1, v0 + 1) - at(u0, v0 + 1)) * tu;
    return a + (b - a) * tv;
}


} // namespace terrain

} // namespace render
