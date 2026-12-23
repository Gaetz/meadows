#include "engine/terrain/TerrainNoise.hpp"

#include <cmath>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"

#include "engine/terrain/Noise.hpp"
#include "engine/terrain/PathField.hpp"
#include "engine/terrain/SandboxTerrain.hpp"

namespace render {

namespace {

// The primitives live in engine/terrain/Noise.hpp (headless, shared with
// the terrain generator); these aliases keep the composition below
// readable.
using noise::fbm;
using noise::ridgedFbm;
using noise::smoothstep01;
constexpr auto valueNoise = noise::value;

f32 smoothstepf(f32 low, f32 high, f32 x) {
    return smoothstep01(low, high, x);
}

// The procedural fallback outside baked regions (and their blend
// partner in edge bands): the analytic sandbox macro when a sandbox
// identity is set, else the legacy demo noise — bit-identical to the
// pre-baked-terrain behavior in that case.
f32 proceduralBase(const render::TerrainParams& params, f32 x, f32 z) {
    if (params.sandbox) {
        // The one fallback-ground implementation (overview inside its
        // coverage, else analytic + border shaping) — shared with the
        // spawn probe and the headless diagnostics.
        return render::sandboxFallbackHeight(*params.sandbox, x, z);
    }
    const f32 hills = (fbm(params.seed, x, z, 1.0f / params.hillWavelength,
                           params.octaves, params.lacunarity, params.gain) *
                           2.0f -
                       1.0f) *
                      params.hillAmplitude;

    const f32 mask = smoothstepf(
        params.mountainMaskLow, params.mountainMaskHigh,
        fbm(params.seed ^ 0x51ed270bu, x, z, 1.0f / params.mountainWavelength,
            3, params.lacunarity, params.gain));
    const f32 mountains =
        ridgedFbm(params.seed ^ 0xc2b2ae35u, x, z,
                  2.0f / params.mountainWavelength, 4, params.lacunarity,
                  params.gain) *
        params.mountainAmplitude;

    return hills + mask * mountains;
}

// Runtime detail on top of a baked macro grid: frequencies below the grid's
// Nyquist so bake and detail never fight. Zero-amplitude regions (debug
// bakes of the procedural terrain) skip it entirely.
f32 detailNoise(const render::TerrainParams& params,
                const render::TerrainRegion& region, f32 x, f32 z) {
    if (region.detailAmplitude <= 0.0f || region.detailOctaves <= 0) {
        return 0.0f;
    }
    const f32 amp = region.detailAmplitude *
                    render::terrain::maskSample(region, region.detailAmp, x,
                                                z, 1.0f);
    return (fbm(params.seed ^ 0x7f4a7c15u, x, z,
                1.0f / region.detailWavelength, region.detailOctaves,
                params.lacunarity, params.gain) *
                2.0f -
            1.0f) *
           amp;
}

} // namespace

namespace terrain {

f32 noise01(u32 seed, f32 x, f32 z) {
    return valueNoise(seed, x, z);
}

bool onPath(const TerrainParams& params, f32 x, f32 z, f32 clearance) {
    if (!params.paths) {
        return false;
    }
    const PathField::Sample s = params.paths->sample(x, z);
    // A run's faded end is hardly a path yet: props may stand there.
    return s.distance < clearance && s.strength > 0.25f;
}

f32 pathBenchSlope(const TerrainParams& params, f32 x, f32 z) {
    return params.paths ? params.paths->sample(x, z).benchSlope() : 0.0f;
}

bool underLocalWater(const TerrainParams& params, f32 x, f32 z, f32 h,
                     f32 margin) {
    return params.water &&
           waterDepthAt(*params.water, x, z, h - margin) > 0.0f;
}

bool underLocalWater(const TerrainParams& params,
                     const WaterBodiesSubset& subset, f32 x, f32 z, f32 h,
                     f32 margin) {
    return params.water &&
           waterDepthAt(*params.water, subset, x, z, h - margin) > 0.0f;
}

f32 rockExposureAt(const TerrainParams& params, f32 x, f32 z) {
    const TerrainRegion* region =
        params.base ? params.base->regionAt(x, z) : nullptr;
    if (!region || region->rockExposure.empty()) {
        return 0.0f;
    }
    return maskSample(*region, region->rockExposure, x, z, 0.0f);
}

namespace {

// The snow/sand border wander — the CPU mirror of terrain_weights.glsl's
// borderWander (same murmur finalizer, same lattice, same -0.31 bias).
// Material-set independent by design: the old grass-albedo green tap
// broke the calibration when cooked photo tiles replaced the procedural
// ones.
f32 wanderLattice(i32 x, i32 y) {
    const u32 h = core::hashU32(static_cast<u32>(x) * 0x9e3779b9u ^
                                static_cast<u32>(y) * 0x85ebca6bu);
    return static_cast<f32>(h) * (1.0f / 4294967295.0f);
}

f32 wanderValue01(f32 px, f32 py) {
    const f32 fx = std::floor(px);
    const f32 fy = std::floor(py);
    const f32 tx = px - fx;
    const f32 ty = py - fy;
    const f32 ux = tx * tx * (3.0f - 2.0f * tx);
    const f32 uy = ty * ty * (3.0f - 2.0f * ty);
    const i32 x0 = static_cast<i32>(fx);
    const i32 y0 = static_cast<i32>(fy);
    const f32 v00 = wanderLattice(x0, y0);
    const f32 v10 = wanderLattice(x0 + 1, y0);
    const f32 v01 = wanderLattice(x0, y0 + 1);
    const f32 v11 = wanderLattice(x0 + 1, y0 + 1);
    return glm::mix(glm::mix(v00, v10, ux), glm::mix(v01, v11, ux), uy);
}

f32 borderWander(f32 px, f32 py) {
    return -0.31f + (wanderValue01(px, py) - 0.5f) * 0.2f;
}

// NB: the grass->snow transition look (snowPatch01, frost/snow
// deposition) is shader-only (terrain.frag) — it never moves the
// WEIGHTS, so the scatter follows the plain weight ramp and no CPU
// mirror is needed.

// terrain_zones.glsl mirror — see GrassZone in the header.
constexpr f32 kGrassZoneSize = 3.0f;

// THE weight rule, in one place — shaders/terrain_weights.glsl mirrors it
// bit-for-bit and every CPU consumer (GI/minimap, scatter, footsteps) goes
// through it. Neutral inputs reproduce the shader exactly; the biome-aware
// caller feeds rockShift/snowLineOffset (via snowLine)/sandiness/beach/
// grassPresence. The hybrid-C seam: region shading extends these INPUTS
// and a future painted override composes on the RESULT — neither rewrites
// the rule.
struct WeightRuleInputs {
    f32 slope { 0.0f };
    f32 height { 0.0f };
    f32 wander { 0.0f };       // shader-visible altitude perturbation
    f32 rockExposure { 0.0f };
    f32 snowLine { 0.0f };     // biome offset already applied by the caller
    f32 seaLevel { 0.0f };
    f32 rockShift { 0.0f };    // 0.1 * biome.rockiness
    f32 sandiness { 0.0f };
    f32 beach { 0.0f };        // baked coast mask forces sand
    f32 grassPresence { 1.0f };
};

// terrain_weights.glsl screeFactor, mirrored bit-for-bit.
f32 screeFactor(f32 slope, f32 rockExposure, f32 wander) {
    const f32 band =
        glm::smoothstep(0.07f, 0.14f, slope + wander * 0.03f) *
        (1.0f - glm::smoothstep(0.16f, 0.26f, slope));
    return band * (0.35f + 0.65f * rockExposure);
}

MaterialWeights materialWeightsCore(const WeightRuleInputs& in) {
    MaterialWeights weights;
    weights.cliff =
        glm::smoothstep(0.30f, 0.55f, in.slope) * in.rockExposure;
    weights.rock =
        glm::smoothstep(0.18f - in.rockShift, 0.35f - in.rockShift,
                        in.slope) *
        (1.0f - weights.cliff);
    // Weight-level snow = the HIGH handoff only (terrain_weights.glsl
    // lockstep): the visible grass->snow transition below it is the
    // deposition overlay in terrain.frag — snow composited over the
    // grass the way snow lies on rock.
    weights.snow = glm::smoothstep(in.snowLine - 20.0f,
                                   in.snowLine + 80.0f,
                                   in.height + in.wander * 26.0f) *
                   (1.0f - glm::smoothstep(0.25f, 0.45f, in.slope));
    weights.sand =
        (1.0f - glm::smoothstep(in.seaLevel + 1.0f + 6.0f * in.sandiness,
                                in.seaLevel + 8.0f + 24.0f * in.sandiness,
                                in.height + in.wander * 5.0f)) *
        (1.0f - weights.rock - weights.cliff);
    weights.sand = glm::max(weights.sand,
                            in.beach * (1.0f - weights.rock - weights.cliff));
    weights.sand = glm::max(
        weights.sand,
        screeFactor(in.slope, in.rockExposure, in.wander) *
            glm::max(1.0f - weights.rock - weights.cliff - weights.snow,
                     0.0f));
    weights.grass = glm::max(1.0f - weights.rock - weights.snow -
                                 weights.sand - weights.cliff,
                             0.0f) *
                    in.grassPresence;
    return weights;
}

} // namespace

MaterialWeights materialWeights(const TerrainParams& params, f32 height,
                                const Vec3& normal) {
    // No (x, z) here, so no exposure mask: cliff stays 0 and the
    // steepest faces read as rock — fine for the GI/minimap consumers.
    return materialWeightsCore({ .slope = 1.0f - normal.y,
                                 .height = height,
                                 .snowLine = params.snowLine,
                                 .seaLevel = params.seaLevel });
}

const BiomeParams& biomeAt(const TerrainParams& params, f32 x, f32 z) {
    static const BiomeParams kNeutral {};
    if (!params.biomes || params.biomes->table.empty()) {
        return kNeutral;
    }
    u8 index = 0;
    const TerrainRegion* region =
        params.base ? params.base->regionAt(x, z) : nullptr;
    if (region && !region->biome.empty() && region->maskWidth >= 2 &&
        region->maskHeight >= 2) {
        // Nearest texel of the region's biome channel (ids don't blend).
        const Vec2 uv = maskTexelOf(*region, x, z);
        const u32 cx = static_cast<u32>(glm::clamp(
            uv.x + 0.5f, 0.0f, static_cast<f32>(region->maskWidth - 1)));
        const u32 cz = static_cast<u32>(glm::clamp(
            uv.y + 0.5f, 0.0f, static_cast<f32>(region->maskHeight - 1)));
        index = region->biome[static_cast<size_t>(cz) *
                                  region->maskWidth +
                              cx];
    } else {
        index = params.biomes->paintedIndexAt(x, z);
    }
    const size_t clamped =
        glm::min<size_t>(index, params.biomes->table.size() - 1);
    return params.biomes->table[clamped];
}

GrassZone grassZoneAt(f32 x, f32 z) {
    // Hex-tiling mirror (terrain_zones.glsl hexGrass): the dominant
    // triangle-lattice vertex — same skew, same hash, same sharpening —
    // so species/clutter biases follow what the ground shows.
    const f32 qx = x / kGrassZoneSize;
    const f32 qy = z / kGrassZoneSize;
    const f32 sx = qx - qy * 0.57735027f;
    const f32 sy = qy * 1.15470054f;
    const i32 baseX = static_cast<i32>(std::floor(sx));
    const i32 baseY = static_cast<i32>(std::floor(sy));
    const f32 fx = sx - static_cast<f32>(baseX);
    const f32 fy = sy - static_cast<f32>(baseY);
    i32 vx[3];
    i32 vy[3];
    f32 w[3];
    if (fx + fy < 1.0f) {
        vx[0] = baseX;
        vy[0] = baseY;
        vx[1] = baseX + 1;
        vy[1] = baseY;
        vx[2] = baseX;
        vy[2] = baseY + 1;
        w[0] = 1.0f - fx - fy;
        w[1] = fx;
        w[2] = fy;
    } else {
        vx[0] = baseX + 1;
        vy[0] = baseY + 1;
        vx[1] = baseX;
        vy[1] = baseY + 1;
        vx[2] = baseX + 1;
        vy[2] = baseY;
        w[0] = fx + fy - 1.0f;
        w[1] = 1.0f - fx;
        w[2] = 1.0f - fy;
    }
    f32 sum = 0.0f;
    for (f32& wi : w) {
        wi = dmath::pow(wi, 6.0f); // kHexSharpness
        sum += wi;
    }
    u32 dom = 0;
    u32 second = 1;
    if (w[1] > w[dom]) {
        dom = 1;
        second = 0;
    }
    if (w[2] > w[dom]) {
        second = dom;
        dom = 2;
    } else if (w[2] > w[second]) {
        second = 2;
    }
    const auto variantOf = [](i32 ix, i32 iy) {
        return core::hashU32(static_cast<u32>(ix) * 0x9e3779b9u ^
                             static_cast<u32>(iy) * 0x85ebca6bu) &
               3u;
    };
    GrassZone zone;
    zone.variantA = variantOf(vx[dom], vy[dom]);
    zone.variantB = variantOf(vx[second], vy[second]);
    zone.blendA = sum > 0.0f ? w[dom] / sum : 1.0f;
    return zone;
}

namespace {

// Attribute-blended biome resolution over the baked region mask: the id
// channel stays hard (ids never blend) but the ATTRIBUTES blend —
// bilinear across the four surrounding mask texels, so a biome border is
// a one-texel attribute ramp instead of a razor step. Falls back to the
// nearest/painted path off baked regions (scenario mode stays nearest).
BiomeParams biomeBlended(const TerrainParams& params, f32 x, f32 z) {
    const TerrainRegion* region =
        params.base ? params.base->regionAt(x, z) : nullptr;
    if (!params.biomes || params.biomes->table.empty() || !region ||
        region->biome.empty() || region->maskWidth < 2 ||
        region->maskHeight < 2) {
        return biomeAt(params, x, z);
    }
    const Vec2 uv = maskTexelOf(*region, x, z);
    const f32 fx =
        glm::clamp(uv.x, 0.0f, static_cast<f32>(region->maskWidth - 1));
    const f32 fz =
        glm::clamp(uv.y, 0.0f, static_cast<f32>(region->maskHeight - 1));
    const u32 c0 = glm::min(static_cast<u32>(fx), region->maskWidth - 2);
    const u32 r0 = glm::min(static_cast<u32>(fz), region->maskHeight - 2);
    const f32 tx = fx - static_cast<f32>(c0);
    const f32 tz = fz - static_cast<f32>(r0);
    const f32 w[4] = { (1.0f - tx) * (1.0f - tz), tx * (1.0f - tz),
                       (1.0f - tx) * tz, tx * tz };
    const size_t base =
        static_cast<size_t>(r0) * region->maskWidth + c0;
    const size_t ids[4] = { base, base + 1, base + region->maskWidth,
                            base + region->maskWidth + 1 };
    BiomeParams blend;
    blend.grassPresence = 0.0f;
    blend.detailAmplitudeScale = 0.0f;
    blend.forestDensity = 0.0f;
    for (u32 i = 0; i < 4; ++i) {
        const size_t clamped = glm::min<size_t>(
            region->biome[ids[i]], params.biomes->table.size() - 1);
        const BiomeParams& b = params.biomes->table[clamped];
        blend.snowLineOffset += w[i] * b.snowLineOffset;
        blend.rockiness += w[i] * b.rockiness;
        blend.sandiness += w[i] * b.sandiness;
        blend.grassPresence += w[i] * b.grassPresence;
        blend.detailAmplitudeScale += w[i] * b.detailAmplitudeScale;
        blend.temperature += w[i] * b.temperature;
        blend.wetness += w[i] * b.wetness;
        blend.forestDensity += w[i] * b.forestDensity;
    }
    return blend;
}

// The snow line's own geography: a slow seeded wander (±80 m over
// ~2.8 km, two incommensurate octaves of the wander lattice — lattice
// noise, cheap enough for the scatter/footstep hot path where fbm is
// banned). Riding through regionFieldsAt keeps the shade-map bake and
// every CPU weight mirror in lockstep by construction. This field, not
// the per-biome offsets, carries the BIG snow-line variation — the
// palette offsets are character accents on top (landscape.toml).
f32 snowLineWander(u32 seed, f32 x, f32 z) {
    const f32 ox =
        static_cast<f32>(core::hashU32(seed ^ 0x51a9cbe3u) & 0xffffu);
    const f32 oz =
        static_cast<f32>(core::hashU32(seed ^ 0x9d2c5681u) & 0xffffu);
    const f32 n =
        0.65f * wanderValue01((x + ox) * (1.0f / 2800.0f),
                              (z + oz) * (1.0f / 2800.0f)) +
        0.35f * wanderValue01((x - oz) * (1.0f / 950.0f),
                              (z + ox) * (1.0f / 950.0f));
    return (n - 0.5f) * 160.0f;
}

} // namespace

f32 beddingAt(const TerrainParams& params, f32 x, f32 z) {
    // A slow vector field: its direction has no seam where an angle
    // would wrap.
    const f32 ox =
        static_cast<f32>(core::hashU32(params.seed ^ 0x2f6b8d17u) & 0xffffu);
    const f32 oz =
        static_cast<f32>(core::hashU32(params.seed ^ 0xb5c18e3du) & 0xffffu);
    constexpr f32 kScale = 1.0f / 1500.0f;
    const f32 u = wanderValue01((x + ox) * kScale, (z + oz) * kScale) - 0.5f;
    const f32 v = wanderValue01((x - oz) * kScale, (z + ox) * kScale) - 0.5f;
    return u == 0.0f && v == 0.0f ? 0.0f : dmath::atan2(v, u);
}

RegionFields regionFieldsAt(const TerrainParams& params, f32 x, f32 z) {
    const TerrainRegion* region =
        params.base ? params.base->regionAt(x, z) : nullptr;
    RegionFields fields;
    const bool baked = params.biomes && !params.biomes->table.empty() &&
                       region && !region->biome.empty();
    if (baked) {
        // Cross-averaged attribute blend (±32 m on top of the bilinear
        // texel ramp): EVERY biome attribute ramps over ~60-80 m along
        // the border contour — wide enough for the wander terms and the
        // deposition overlay to dress. A nearest id with razor steps
        // painted hard borders (the bug-neige rectangles).
        const BiomeParams c = biomeBlended(params, x, z);
        const BiomeParams e = biomeBlended(params, x + 32.0f, z);
        const BiomeParams o = biomeBlended(params, x - 32.0f, z);
        const BiomeParams s = biomeBlended(params, x, z + 32.0f);
        const BiomeParams n = biomeBlended(params, x, z - 32.0f);
        const auto avg = [](f32 cv, f32 ev, f32 ov, f32 sv, f32 nv) {
            return (cv * 2.0f + ev + ov + sv + nv) * (1.0f / 6.0f);
        };
        fields.rockiness =
            avg(c.rockiness, e.rockiness, o.rockiness, s.rockiness,
                n.rockiness);
        fields.snowLineOffset =
            avg(c.snowLineOffset, e.snowLineOffset, o.snowLineOffset,
                s.snowLineOffset, n.snowLineOffset);
        fields.sandiness = avg(c.sandiness, e.sandiness, o.sandiness,
                               s.sandiness, n.sandiness);
        fields.grassPresence =
            avg(c.grassPresence, e.grassPresence, o.grassPresence,
                s.grassPresence, n.grassPresence);
        fields.temperature =
            avg(c.temperature, e.temperature, o.temperature,
                s.temperature, n.temperature);
        fields.biomeWetness =
            avg(c.wetness, e.wetness, o.wetness, s.wetness, n.wetness);
        fields.forestDensity =
            avg(c.forestDensity, e.forestDensity, o.forestDensity,
                s.forestDensity, n.forestDensity);
        fields.snowLineOffset += snowLineWander(params.seed, x, z);
    } else {
        const BiomeParams& biome = biomeAt(params, x, z);
        fields.rockiness = biome.rockiness;
        fields.snowLineOffset = biome.snowLineOffset;
        fields.sandiness = biome.sandiness;
        fields.grassPresence = biome.grassPresence;
        fields.temperature = biome.temperature;
        fields.biomeWetness = biome.wetness;
        fields.forestDensity = biome.forestDensity;
    }
    if (region) {
        fields.wetness = maskSample(*region, region->wetness, x, z, 0.0f);
        // The baked beach mask forces sand where the coast pass decided
        // so, whatever the altitude rules say.
        fields.beach = maskSample(*region, region->beach, x, z, 0.0f);
    }
    return fields;
}

f32 grassPresenceCeiling(const TerrainParams& params, f32 minX, f32 minZ,
                         f32 maxX, f32 maxZ) {
    if (!params.biomes || params.biomes->table.empty()) {
        return 1.0f; // the neutral biome everywhere
    }
    const BiomeSet& set = *params.biomes;
    f32 tableMax = 0.0f;
    for (const BiomeParams& b : set.table) {
        tableMax = glm::max(tableMax, b.grassPresence);
    }
    if (!params.base || !set.indices.empty()) {
        return tableMax; // painted map or no baked regions: any id
    }
    // The cross of regionFieldsAt reaches 32 m past every sample.
    constexpr f32 kCross = 32.0f;
    const f32 gMinX = minX - kCross;
    const f32 gMinZ = minZ - kCross;
    const f32 gMaxX = maxX + kCross;
    const f32 gMaxZ = maxZ + kCross;
    f32 ceiling = 0.0f;
    bool covered = false; // some region holds the WHOLE grown rect
    const auto visit = [&](const TerrainRegion& r) {
        if (r.width < 2 || r.height < 2 || r.originX > gMaxX ||
            r.originX + r.spanX() < gMinX || r.originZ > gMaxZ ||
            r.originZ + r.spanZ() < gMinZ) {
            return;
        }
        if (r.contains(gMinX, gMinZ) && r.contains(gMaxX, gMaxZ)) {
            covered = true;
        }
        if (r.biome.empty() || r.maskWidth < 2 || r.maskHeight < 2) {
            ceiling = tableMax; // biomeAt falls back to the painted id
            return;
        }
        const Vec2 uv0 = maskTexelOf(r, gMinX, gMinZ);
        const Vec2 uv1 = maskTexelOf(r, gMaxX, gMaxZ);
        const i32 w = static_cast<i32>(r.maskWidth);
        const i32 h = static_cast<i32>(r.maskHeight);
        const i32 c0 = glm::clamp(
            static_cast<i32>(std::floor(uv0.x)) - 1, 0, w - 1);
        const i32 c1 =
            glm::clamp(static_cast<i32>(std::ceil(uv1.x)) + 1, 0, w - 1);
        const i32 r0 = glm::clamp(
            static_cast<i32>(std::floor(uv0.y)) - 1, 0, h - 1);
        const i32 r1 =
            glm::clamp(static_cast<i32>(std::ceil(uv1.y)) + 1, 0, h - 1);
        for (i32 row = r0; row <= r1; ++row) {
            for (i32 col = c0; col <= c1; ++col) {
                const size_t id = glm::min<size_t>(
                    r.biome[static_cast<size_t>(row) * r.maskWidth +
                            static_cast<size_t>(col)],
                    set.table.size() - 1);
                ceiling = glm::max(ceiling, set.table[id].grassPresence);
            }
        }
    };
    const TerrainBase& base = *params.base;
    if (base.cellIndex.empty()) {
        for (const auto& region : base.regions) {
            visit(*region);
        }
    } else {
        const i32 cx0 = static_cast<i32>(
            std::floor(gMinX / TerrainBase::kIndexCell));
        const i32 cx1 = static_cast<i32>(
            std::floor(gMaxX / TerrainBase::kIndexCell));
        const i32 cz0 = static_cast<i32>(
            std::floor(gMinZ / TerrainBase::kIndexCell));
        const i32 cz1 = static_cast<i32>(
            std::floor(gMaxZ / TerrainBase::kIndexCell));
        for (i32 cz = cz0; cz <= cz1; ++cz) {
            for (i32 cx = cx0; cx <= cx1; ++cx) {
                const auto it = base.cellIndex.find(TerrainBase::cellKey(cx, cz));
                if (it == base.cellIndex.end()) {
                    continue;
                }
                for (const u32 i : it->second) {
                    visit(*base.regions[i]);
                }
            }
        }
    }
    // A point off every region reads the painted (neutral) id.
    return covered ? ceiling : tableMax;
}

RegionShading regionShadingAt(const TerrainParams& params, f32 x, f32 z) {
    RegionShading shading;
    shading.fields = regionFieldsAt(params, x, z);
    // Macro tint: biome climate resolved to a color multiplier, modulated
    // by a ~700 m aridity drift so plains breathe between lush and parched
    // instead of tracing biome borders — the repetition killer of the
    // texturing brief (low-frequency COLOR variation). Ground and grass
    // and GI all consume this one tint; the strength knob lives shader-
    // side (uSplatDetailInfo.y), the map stores the full-strength color.
    // The fbm is why this stays OFF the scatter/footstep hot path
    // (regionFieldsAt) — bakes and sparse corner lattices only.
    const f32 drift = fbm(params.seed ^ 0x7e4a1c3du, x, z, 1.0f / 700.0f,
                          3, 2.0f, 0.5f);
    const f32 aridity = glm::clamp(0.5f + 0.35f * shading.fields.temperature +
                                       (drift - 0.5f) * 0.8f -
                                       0.4f * shading.fields.biomeWetness,
                                   0.0f, 1.0f);
    const Vec3 lush { 0.92f, 1.02f, 0.94f };
    const Vec3 parched { 1.08f, 1.00f, 0.82f };
    Vec3 tint = glm::mix(lush, parched, aridity);
    // Cold climates pale toward blue-gray; moisture (river/lake bands)
    // darkens the ground — the "wet earth" cue near water.
    tint = glm::mix(tint, Vec3 { 0.96f, 0.99f, 1.05f },
                    glm::clamp(-shading.fields.temperature, 0.0f, 1.0f) *
                        0.5f);
    tint *= 1.0f - 0.18f * shading.fields.wetness;
    shading.tint = tint;
    return shading;
}

MaterialWeights materialWeightsAt(const TerrainParams& params, f32 x,
                                  f32 z, f32 height, const Vec3& normal) {
    return materialWeightsAt(params, x, z, height, normal,
                             regionFieldsAt(params, x, z));
}

MaterialWeights materialWeightsAt(const TerrainParams& params, f32 x,
                                  f32 z, f32 height, const Vec3& normal,
                                  const RegionFields& fields) {
    return materialWeightsCore(
        { .slope = 1.0f - normal.y,
          .height = height,
          .rockExposure = rockExposureAt(params, x, z),
          .snowLine = params.snowLine + fields.snowLineOffset,
          .seaLevel = params.seaLevel,
          .rockShift = 0.1f * fields.rockiness,
          .sandiness = fields.sandiness,
          .beach = fields.beach,
          .grassPresence = fields.grassPresence });
}

MaterialWeights materialWeightsShaded(const TerrainParams& params, f32 x,
                                      f32 z, f32 splatUvScale) {
    // Keep in LOCKSTEP with terrain.frag: uv = xz * scale; wander =
    // splat green at uv * 0.06 - 0.67 (tile mean green 0.36 linear plus
    // the -0.31 bias the snow/sand lines are tuned against); the
    // snow/sand altitudes shift by wander * 26 / * 5 before the same
    // smoothsteps.
    const f32 h = height(params, x, z);
    const Vec3 n = normal(params, x, z);
    const f32 wander = borderWander(x * splatUvScale * 0.06f,
                                    z * splatUvScale * 0.06f);
    // Region fields (biome rules, beach) mirror the shader's shade-map
    // taps: the step keeps sounding like the ground LOOKS. grassPresence
    // stays scatter-only (the shader renormalizes it away).
    const RegionFields fields = regionFieldsAt(params, x, z);
    return materialWeightsCore(
        { .slope = 1.0f - n.y,
          .height = h,
          .wander = wander,
          .rockExposure = rockExposureAt(params, x, z),
          .snowLine = params.snowLine + fields.snowLineOffset,
          .seaLevel = params.seaLevel,
          .rockShift = 0.1f * fields.rockiness,
          .sandiness = fields.sandiness,
          .beach = fields.beach });
}

// Bilinear sample of the authored delta grid covering (x, z); 0 where no
// chunk is authored. Edge samples are shared between neighbours, so the
// blend is seamless across chunk borders.
f32 authoredDelta(const HeightPatches& patches, f32 x, f32 z) {
    const f32 size = patches.chunkSize;
    const i32 cx = static_cast<i32>(std::floor(x / size));
    const i32 cz = static_cast<i32>(std::floor(z / size));
    const auto it = patches.chunks.find(HeightPatches::keyOf(cx, cz));
    if (it == patches.chunks.end() || it->second.samples < 2) {
        return 0.0f;
    }
    const HeightPatch& patch = it->second;
    const f32 n1 = static_cast<f32>(patch.samples - 1);
    const f32 u = (x - static_cast<f32>(cx) * size) / size * n1;
    const f32 v = (z - static_cast<f32>(cz) * size) / size * n1;
    const u32 u0 = glm::min(static_cast<u32>(u), patch.samples - 2);
    const u32 v0 = glm::min(static_cast<u32>(v), patch.samples - 2);
    const f32 tu = u - static_cast<f32>(u0);
    const f32 tv = v - static_cast<f32>(v0);
    const auto at = [&](u32 col, u32 row) {
        return patch.deltas[row * patch.samples + col];
    };
    const f32 a = at(u0, v0) + (at(u0 + 1, v0) - at(u0, v0)) * tu;
    const f32 b = at(u0, v0 + 1) + (at(u0 + 1, v0 + 1) - at(u0, v0 + 1)) * tu;
    return a + (b - a) * tv;
}

bool handShaped(const TerrainParams& params, f32 x, f32 z) {
    constexpr f32 kReshaped = 1.0f; // metres off the ground's own; hand-tuned
    return params.patches &&
           std::abs(authoredDelta(*params.patches, x, z)) >= kReshaped;
}

f32 height(const TerrainParams& params, f32 x, f32 z) {
    // Baked regions blend by edge weight — overlapping sandbox tiles
    // merge inside their shared margin ring; where total coverage fades,
    // the procedural fallback blends back in. Fully-covered samples never
    // pay the procedural evaluation.
    f32 wSum = 0.0f;
    f32 hSum = 0.0f;
    if (params.base) {
        const auto blend = [&](const TerrainRegion& region) {
            if (!region.contains(x, z)) {
                return;
            }
            const f32 w = edgeWeight(region, x, z);
            if (w <= 0.0f) {
                return;
            }
            hSum += w * (baseHeight(region, x, z) +
                         detailNoise(params, region, x, z));
            wSum += w;
        };
        // Indexed path visits the SAME regions in the SAME ascending
        // order as the scan (TerrainBase::cellIndex contract) — the
        // accumulation is bit-identical.
        if (const vector<u32>* bucket = params.base->bucketAt(x, z)) {
            for (const u32 i : *bucket) {
                blend(*params.base->regions[i]);
            }
        } else {
            for (const sptr<const TerrainRegion>& region :
                 params.base->regions) {
                blend(*region);
            }
        }
    }
    f32 base;
    if (wSum >= 1.0f) {
        base = hSum / wSum;
    } else if (wSum > 0.0f) {
        base = glm::mix(proceduralBase(params, x, z), hSum / wSum, wSum);
    } else {
        base = proceduralBase(params, x, z);
    }
    return params.patches ? base + authoredDelta(*params.patches, x, z)
                          : base;
}

TerrainRegion bakeProceduralRegion(const TerrainParams& params, f32 originX,
                                   f32 originZ, f32 sizeMeters,
                                   f32 texelSize) {
    TerrainRegion region;
    region.originX = originX;
    region.originZ = originZ;
    region.texelSize = texelSize;
    const u32 n =
        static_cast<u32>(std::lround(sizeMeters / texelSize)) + 1u;
    region.width = n;
    region.height = n;
    region.heights.resize(static_cast<size_t>(n) * n);
    for (u32 row = 0; row < n; ++row) {
        const f32 z = originZ + static_cast<f32>(row) * texelSize;
        for (u32 col = 0; col < n; ++col) {
            const f32 x = originX + static_cast<f32>(col) * texelSize;
            region.heights[static_cast<size_t>(row) * n + col] =
                proceduralBase(params, x, z);
        }
    }
    return region;
}

namespace {

constexpr f32 kMeshWetMargin = 0.2f;  // exact ground this far under = wet
constexpr f32 kMeshUnderWater = 0.3f; // a clamped vertex sits this far under

// The carved-bed rule: over the flow mask, the min over the support.
f32 flowMin(const TerrainParams& params, f32 x, f32 z, f32 spacing, f32 h) {
    if (!params.base) {
        return h;
    }
    const TerrainRegion* region = params.base->regionAt(x, z);
    if (!region || region->flow.empty()) {
        return h;
    }
    if (maskSample(*region, region->flow, x, z, 0.0f) < 0.5f) {
        return h;
    }
    const f32 r = spacing * 0.5f;
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dz == 0) {
                continue;
            }
            h = glm::min(h, height(params, x + static_cast<f32>(dx) * r,
                                   z + static_cast<f32>(dz) * r));
        }
    }
    return h;
}

// The lowest WET water surface within the square +-reach of (x, z):
// a lake sheet sampled every half reach (a rim cell between two
// samples still has one within reach), a ribbon at the closest point
// of each segment — each counted only where the exact ground lies
// under the surface. 1e30 = none.
f32 lowestWetSurface(const TerrainParams& params, const MeshWater& water,
                     f32 x, f32 z, f32 reach) {
    f32 lowest = 1.0e30f;
    const WaterBodies& bodies = *params.water;
    for (const u32 li : water.lakes) {
        const LakeSurface& lake = bodies.lakes[li];
        if (lake.level >= lowest || x + reach < lake.minX ||
            x - reach > lake.maxX || z + reach < lake.minZ ||
            z - reach > lake.maxZ) {
            continue;
        }
        const f32 step = reach * 0.5f;
        bool wet = false;
        for (i32 dz = -2; dz <= 2 && !wet; ++dz) {
            for (i32 dx = -2; dx <= 2 && !wet; ++dx) {
                const f32 sx = x + static_cast<f32>(dx) * step;
                const f32 sz = z + static_cast<f32>(dz) * step;
                wet = lake.covers(sx, sz) &&
                      height(params, sx, sz) <= lake.level - kMeshWetMargin;
            }
        }
        if (wet) {
            lowest = lake.level;
        }
    }
    const Vec2 p { x, z };
    for (const MeshWater::Segment& s : water.segments) {
        const Vec2 ab = s.b - s.a;
        const f32 len2 = glm::dot(ab, ab);
        const f32 t = len2 > 1.0e-6f
                          ? glm::clamp(glm::dot(p - s.a, ab) / len2, 0.0f, 1.0f)
                          : 0.0f;
        const f32 surface = glm::mix(s.surfaceA, s.surfaceB, t);
        if (surface >= lowest) {
            continue;
        }
        const Vec2 c = s.a + ab * t;
        if (glm::length(p - c) > reach + s.halfWidth) {
            continue;
        }
        if (height(params, c.x, c.y) <= surface - kMeshWetMargin) {
            lowest = surface;
        }
    }
    return lowest;
}

} // namespace

MeshWater meshWaterInRect(const TerrainParams& params, f32 minX, f32 minZ,
                          f32 maxX, f32 maxZ) {
    MeshWater out;
    if (!params.water) {
        return out;
    }
    const WaterBodies& bodies = *params.water;
    for (u32 i = 0; i < static_cast<u32>(bodies.lakes.size()); ++i) {
        const LakeSurface& lake = bodies.lakes[i];
        if (lake.maxX >= minX && lake.minX <= maxX && lake.maxZ >= minZ &&
            lake.minZ <= maxZ) {
            out.lakes.push_back(i);
        }
    }
    for (const RiverSurface& river : bodies.rivers) {
        if (river.maxX < minX || river.minX > maxX || river.maxZ < minZ ||
            river.minZ > maxZ) {
            continue;
        }
        for (size_t i = 1; i < river.nodes.size(); ++i) {
            const RiverNode& a = river.nodes[i - 1];
            const RiverNode& b = river.nodes[i];
            const f32 hw = glm::max(a.halfWidth, b.halfWidth);
            if (glm::max(a.x, b.x) + hw < minX || glm::min(a.x, b.x) - hw > maxX ||
                glm::max(a.z, b.z) + hw < minZ || glm::min(a.z, b.z) - hw > maxZ) {
                continue;
            }
            out.segments.push_back({ { a.x, a.z },
                                     { b.x, b.z },
                                     a.surface,
                                     b.surface,
                                     hw });
        }
    }
    return out;
}

f32 meshHeight(const TerrainParams& params, f32 x, f32 z, f32 spacing,
               const MeshWater* water) {
    f32 h = height(params, x, z);
    if (spacing <= 2.5f) {
        return h;
    }
    h = flowMin(params, x, z, spacing, h);
    if (water && !water->empty() && params.water) {
        const f32 lowest = lowestWetSurface(params, *water, x, z, spacing);
        if (lowest < 1.0e29f) {
            h = glm::min(h, lowest - kMeshUnderWater);
        }
    }
    return h;
}

f32 meshHeight(const TerrainParams& params, f32 x, f32 z, f32 spacing) {
    if (spacing <= 2.5f || !params.water) {
        return meshHeight(params, x, z, spacing, nullptr);
    }
    const MeshWater water = meshWaterInRect(params, x - spacing, z - spacing,
                                            x + spacing, z + spacing);
    return meshHeight(params, x, z, spacing, &water);
}

bool contentTouchedSince(const TerrainParams& params, u64 seenStamp,
                         f32 minX, f32 minZ, f32 maxX, f32 maxZ) {
    if (params.contentStamp <= seenStamp) {
        return false;
    }
    if (seenStamp + 1 < params.contentEvents.completeFrom) {
        return true; // ring overflowed past what the consumer saw
    }
    for (const TerrainParams::ContentEvents::Event& e :
         params.contentEvents.ring) {
        if (e.stamp > seenStamp && e.maxX >= minX && e.minX <= maxX &&
            e.maxZ >= minZ && e.minZ <= maxZ) {
            return true;
        }
    }
    return false;
}

bool flowMaskTouches(const TerrainParams& params, f32 minX, f32 minZ,
                     f32 maxX, f32 maxZ) {
    if (!params.base) {
        return false;
    }
    for (const sptr<const TerrainRegion>& rp : params.base->regions) {
        const TerrainRegion& r = *rp;
        if (r.flow.empty() || r.maskWidth < 2 || r.maskHeight < 2 ||
            r.width < 2 || r.height < 2) {
            continue; // maskSample falls back to 0 — never >= 0.5
        }
        if (r.originX + r.spanX() < minX || r.originX > maxX ||
            r.originZ + r.spanZ() < minZ || r.originZ > maxZ) {
            continue;
        }
        // The mask texels a bilinear read inside the rect can touch:
        // maskSample's mapping, floors extended by +1, clamped.
        const auto lo = [](f32 v, u32 n) {
            return static_cast<u32>(glm::clamp(
                std::floor(v), 0.0f, static_cast<f32>(n - 1)));
        };
        const Vec2 lowUv = maskTexelOf(r, minX, minZ);
        const Vec2 highUv = maskTexelOf(r, maxX, maxZ);
        const u32 u0 = lo(lowUv.x, r.maskWidth);
        const u32 u1 = glm::min(lo(highUv.x, r.maskWidth) + 1, r.maskWidth - 1);
        const u32 v0 = lo(lowUv.y, r.maskHeight);
        const u32 v1 =
            glm::min(lo(highUv.y, r.maskHeight) + 1, r.maskHeight - 1);
        for (u32 mz = v0; mz <= v1; ++mz) {
            for (u32 mx = u0; mx <= u1; ++mx) {
                if (r.flow[static_cast<size_t>(mz) * r.maskWidth + mx] >=
                    128) { // byte 128/255 >= 0.5; 127/255 < 0.5
                    return true;
                }
            }
        }
    }
    return false;
}

Vec3 normal(const TerrainParams& params, f32 x, f32 z, f32 step) {
    const f32 hl = height(params, x - step, z);
    const f32 hr = height(params, x + step, z);
    const f32 hd = height(params, x, z - step);
    const f32 hu = height(params, x, z + step);
    return glm::normalize(Vec3 { hl - hr, 2.0f * step, hd - hu });
}

} // namespace terrain

} // namespace render
