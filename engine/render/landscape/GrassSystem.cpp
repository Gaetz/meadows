#include "engine/render/landscape/GrassSystem.hpp"

#include "engine/render/landscape/CliffDressing.hpp"

#include <chrono>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/landscape/GrassSpecies.hpp"
#include "engine/render/landscape/SplatTextures.hpp"
#include "engine/render/landscape/VegetationSystem.hpp" // forestMask
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/terrain/PathField.hpp"
#include "engine/rhi/CommandBuffer.hpp"
#include "engine/rhi/Device.hpp"
#include "engine/render/PipelinePresets.hpp"

namespace render {

namespace {

constexpr const char* kGrassShader = "grass";

// BotW-style patch layout: grass gathers in dense clumps with bare meadow
// between them. Two noise scales — broad patches and small clump detail —
// thresholded into a [0,1] density mask (0 = bare, 1 = heart of a patch).
// Every knob lives in GrassScatterTuning (render panel, "Grass").
f32 patchMask(u32 seed, const GrassScatterTuning& tuning, f32 x, f32 z) {
    const f32 broad = terrain::noise01(seed ^ 0x1f123bb5u,
                                       x / tuning.patchBroadScale,
                                       z / tuning.patchBroadScale);
    const f32 detail = terrain::noise01(seed ^ 0x9d2c5680u,
                                        x / tuning.patchDetailScale,
                                        z / tuning.patchDetailScale);
    return glm::smoothstep(tuning.patchThresholdLo, tuning.patchThresholdHi,
                           broad * 0.72f + detail * 0.28f);
}

// hashU32 / HashRng live in engine/core/Hash.hpp (shared scatter hash family).
using core::hashU32;
using core::HashRng;

// Lanes carry whole numbers under 2^24, which a float holds exactly
// (GrassSystem::Instance::packed); grass.vert takes them apart.
f32 packAlbedo(const Vec3& color) {
    const auto byte = [](f32 v) {
        return static_cast<u32>(glm::clamp(v, 0.0f, 1.0f) * 255.0f);
    };
    return static_cast<f32>(byte(color.r) | (byte(color.g) << 8) |
                            (byte(color.b) << 16));
}

u32 quantized(f32 value01, u32 steps) {
    return glm::min(static_cast<u32>(glm::clamp(value01, 0.0f, 1.0f) *
                                     static_cast<f32>(steps)),
                    steps - 1);
}

// The tuft's meshes: blades of a few straight segments, their sides at +-1 and
// their taper left to grass.vert, then a rosette the shader turns into an ear,
// a plume, a flower or a cattail. Vertex: x, y = side and height along the
// blade (rosette: a point of the unit circle), z = the blade's number (rim
// vertex's parity), w = 0 blade, 1 rosette's rim, 2 its heart.
struct TuftMesh {
    u32 firstIndex { 0 };
    u32 indexCount { 0 };
    u32 blades { 0 };
    // Used while the cell's nearest point is closer than this (m).
    f32 until { 0.0f };
};
struct TuftMeshes {
    vector<Vec4> vertices;
    vector<u16> indices;
    // Nearest first. grass.vert has shrunk the blades the next mesh lacks
    // by the distance it takes over at: nothing pops.
    TuftMesh tall[4];
    TuftMesh turf[2];

    TuftMeshes() {
        tall[0] = add(7, 4, 10, 16.0f);
        tall[1] = add(4, 3, 6, 40.0f);
        tall[2] = add(2, 2, 0, 75.0f);
        // A blade is a few pixels tall there: its curve no longer shows.
        tall[3] = add(1, 1, 0, 1.0e9f);
        turf[0] = add(20, 2, 6, 10.0f);
        turf[1] = add(6, 1, 0, 1.0e9f);
    }

private:
    TuftMesh add(u32 blades, u32 segments, u32 rim, f32 until) {
        TuftMesh mesh;
        mesh.firstIndex = static_cast<u32>(indices.size());
        mesh.blades = blades;
        mesh.until = until;
        const auto triangle = [&](u32 a, u32 b, u32 c) {
            for (const u32 v : { a, b, c }) {
                indices.push_back(static_cast<u16>(v));
            }
        };
        for (u32 blade = 0; blade < blades; ++blade) {
            const u32 base = static_cast<u32>(vertices.size());
            const f32 id = static_cast<f32>(blade);
            for (u32 s = 0; s < segments; ++s) {
                const f32 up = static_cast<f32>(s) / static_cast<f32>(segments);
                vertices.push_back({ -1.0f, up, id, 0.0f });
                vertices.push_back({ 1.0f, up, id, 0.0f });
            }
            vertices.push_back({ 0.0f, 1.0f, id, 0.0f });
            for (u32 s = 0; s + 1 < segments; ++s) {
                const u32 at = base + s * 2;
                triangle(at, at + 1, at + 2);
                triangle(at + 1, at + 3, at + 2);
            }
            const u32 top = base + (segments - 1) * 2;
            triangle(top, top + 1, top + 2);
        }
        if (rim > 0) {
            const u32 heart = static_cast<u32>(vertices.size());
            vertices.push_back({ 0.0f, 0.0f, 0.0f, 2.0f });
            for (u32 i = 0; i < rim; ++i) {
                const f32 a = core::kTau * static_cast<f32>(i) /
                              static_cast<f32>(rim);
                // det-ok: a mesh of the GPU, no part of the world
                vertices.push_back({ std::cos(a), std::sin(a),
                                     static_cast<f32>(i & 1u), 1.0f });
                triangle(heart, heart + 1 + i, heart + 1 + (i + 1) % rim);
            }
        }
        mesh.indexCount = static_cast<u32>(indices.size()) - mesh.firstIndex;
        return mesh;
    }
};
// Of the far density, what is left where the tufts start to sink. Same
// constant in grass.vert. [cpp-tuning]
constexpr f32 kDistantShare = 0.4f;

const TuftMeshes& tuftMeshes() {
    static const TuftMeshes meshes;
    return meshes;
}

// ---------------------------------------------------------------------------
// scatterGrass pieces. The scatter is CELL-MAJOR: per-candidate noise
// evals on the fine blade grid would saturate every worker for seconds
// at boot. The masks vary over METERS, not centimeters — patch, material
// and normal are evaluated once per cell, and the terrain height on the
// cell-corner lattice (bilinear per blade — at or below the render
// mesh's own sampling error). Bare cells cost two noise evals total;
// only the cheap per-blade jitter runs per candidate.
// ---------------------------------------------------------------------------

// The chunk being scattered: world origin, candidate spacing, the cell
// lattice the per-cell masks are evaluated on, and the chunk-scoped
// water subset.
struct ChunkFrame {
    static constexpr u32 kCell = 4; // candidates per cell side (0.6 m cells)

    i32 cx { 0 };
    i32 cz { 0 };
    f32 originX { 0.0f };
    f32 originZ { 0.0f };
    f32 spacing { 0.0f };  // meters between candidates
    u32 perSide { 0 };     // candidates per chunk side (the fine grid)
    u32 cells { 0 };       // cells per chunk side
    f32 cellSize { 0.0f }; // meters
    // ±8 m slack covers the corner-lattice overshoot — bit-identical to
    // the full scan (WaterBodies.hpp).
    terrain::WaterBodiesSubset water;

    static ChunkFrame build(const TerrainParams& params, f32 spacing, i32 cx,
                            i32 cz) {
        ChunkFrame frame;
        frame.cx = cx;
        frame.cz = cz;
        frame.originX = static_cast<f32>(cx) * TerrainSystem::kChunkSize;
        frame.originZ = static_cast<f32>(cz) * TerrainSystem::kChunkSize;
        frame.spacing = glm::max(0.05f, spacing);
        frame.perSide =
            static_cast<u32>(TerrainSystem::kChunkSize / frame.spacing);
        frame.cells = (frame.perSide + kCell - 1) / kCell;
        frame.cellSize = frame.spacing * static_cast<f32>(kCell);
        if (params.water) {
            frame.water = terrain::waterBodiesInRect(
                *params.water, frame.originX - 8.0f, frame.originZ - 8.0f,
                frame.originX + TerrainSystem::kChunkSize + 8.0f,
                frame.originZ + TerrainSystem::kChunkSize + 8.0f);
        }
        return frame;
    }

    // World position of a cell's min corner and center.
    f32 cellMinX(u32 cgx) const {
        return originX + static_cast<f32>(cgx) * cellSize;
    }
    f32 cellMinZ(u32 cgz) const {
        return originZ + static_cast<f32>(cgz) * cellSize;
    }
    f32 cellCenterX(u32 cgx) const {
        return originX + (static_cast<f32>(cgx) + 0.5f) * cellSize;
    }
    f32 cellCenterZ(u32 cgz) const {
        return originZ + (static_cast<f32>(cgz) + 0.5f) * cellSize;
    }
};

// Per-corner terrain samples on the cell lattice — height and root
// albedo — read bilinearly per blade. The ground albedo rides the same
// lattice: the blotch field varies over meters, and per-candidate FBM
// evals are exactly what the cell-major layout exists to avoid. Each
// corner wraps its own uv — the tile is seamless, so interpolating the
// COLORS across a tile boundary stays continuous.
// LAZY: a corner is sampled the first time a cell that grows asks for
// it — a pure function of its world position, so the value is the one
// the eager lattice held, whatever the order; the corners of the cells
// outside every patch (half of a chunk, measured) are never paid.
struct CornerLattice {
    // What the climate does to the ground's colour, drifting over tens of
    // metres.
    struct Region {
        Vec3 tint { 1.0f };
        f32 sandiness { 0.0f };
        f32 snowLine { 0.0f }; // the biome's own (m)
    };
    u32 cells { 0 };
    const TerrainParams* params { nullptr };
    const GrassScatterTuning* tuning { nullptr };
    f32 originX { 0.0f };
    f32 originZ { 0.0f };
    f32 cellSize { 0.0f };
    // Coarse region sub-lattice (~8 m), built eagerly: a handful of evals.
    vector<Region> coarse;
    u32 coarseN { 0 };
    f32 coarseStep { 0.0f };
    mutable vector<f32> height; // (cells + 1)^2, row-major along z
    mutable vector<Vec3> albedo;
    mutable vector<f32> snow; // how much of it lies there
    mutable vector<u8> ready;
    mutable u64 evaluated { 0 }; // corners sampled (bench census)

    static Region regionOf(const TerrainParams& params, f32 wx, f32 wz) {
        const terrain::RegionShading shading =
            terrain::regionShadingAt(params, wx, wz);
        return { shading.tint, shading.fields.sandiness,
                 params.snowLine + shading.fields.snowLineOffset };
    }

    Region regionAt(f32 wx, f32 wz) const {
        if (!tuning->coarseTint) {
            return regionOf(*params, wx, wz);
        }
        const f32 u =
            glm::clamp((wx - originX) / coarseStep, 0.0f,
                       static_cast<f32>(coarseN - 1));
        const f32 v =
            glm::clamp((wz - originZ) / coarseStep, 0.0f,
                       static_cast<f32>(coarseN - 1));
        const u32 u0 = glm::min(static_cast<u32>(u), coarseN - 2);
        const u32 v0 = glm::min(static_cast<u32>(v), coarseN - 2);
        const f32 tu = u - static_cast<f32>(u0);
        const f32 tv = v - static_cast<f32>(v0);
        const auto blend = [](const Region& a, const Region& b, f32 k) {
            return Region { glm::mix(a.tint, b.tint, k),
                            glm::mix(a.sandiness, b.sandiness, k),
                            glm::mix(a.snowLine, b.snowLine, k) };
        };
        const auto at = [&](u32 col, u32 row) -> const Region& {
            return coarse[static_cast<size_t>(row) * coarseN + col];
        };
        return blend(blend(at(u0, v0), at(u0 + 1, v0), tu),
                     blend(at(u0, v0 + 1), at(u0 + 1, v0 + 1), tu), tv);
    }

    // The ground's mean colour (display space), the climate's deposits on it
    // included: grassGround() of terrain_grass.glsl, its patch field at its
    // mean. Without them green blades stood on straw. Also how much snow lies
    // there.
    Vec3 groundColour(const Region& region, f32 h, u32 variant,
                      f32& snowCover) const {
        const auto cover = [](f32 lo, f32 hi, f32 v) {
            return glm::smoothstep(lo, hi, v);
        };
        const f32 level = h - region.snowLine;
        const f32 snowBand = cover(-90.0f, 60.0f, level);
        const f32 dry =
            cover(0.08f, 0.75f,
                  cover(0.10f, 0.42f, region.sandiness) * 1.05f - 0.22f);
        const Vec4& heath = tuning->heath;
        const f32 turf = cover(
            0.08f, 0.75f, cover(-heath.x, -heath.y, level) * 1.1f - 0.25f);
        const f32 meadow = cover(
            0.08f, 0.75f, cover(-heath.z, -heath.w, level) * 1.1f - 0.25f);
        const f32 frost = cover(0.05f, 0.6f, snowBand * 1.15f - 0.15f);
        snowCover = cover(0.4f, 0.95f, snowBand * 1.25f - 0.25f);
        const auto& stage = tuning->stageAlbedo;
        Vec3 colour = tuning->rootAlbedoBase[variant];
        colour = glm::mix(colour, stage[GrassGroundStage_Dry], dry);
        colour = glm::mix(colour, stage[GrassGroundStage_Turf], turf);
        colour = glm::mix(colour, stage[GrassGroundStage_Meadow], meadow);
        colour = glm::mix(colour, stage[GrassGroundStage_Frost], frost);
        return glm::mix(colour, stage[GrassGroundStage_Snow], snowCover);
    }

    void ensure(u32 gx, u32 gz) const {
        const u32 i = gz * (cells + 1) + gx;
        if (ready[i]) {
            return;
        }
        const f32 wx = originX + static_cast<f32>(gx) * cellSize;
        const f32 wz = originZ + static_cast<f32>(gz) * cellSize;
        height[i] = terrain::height(*params, wx, wz);
        const f32 su = wx * tuning->splatUvScale;
        const f32 sv = wz * tuning->splatUvScale;
        // Macro tint applies to the root color exactly as the terrain
        // shader applies it to the ground (same regionShadingAt, same
        // strength lerp) — meadow and terrain keep ONE color source.
        const Region region = regionAt(wx, wz);
        const Vec3 tint =
            glm::mix(Vec3 { 1.0f }, region.tint, tuning->tintStrength);
        albedo[i] = groundColour(region, height[i],
                                 terrain::grassZoneAt(wx, wz).variantA,
                                 snow[i]) *
                    grassBlotch(su - std::floor(su), sv - std::floor(sv)) *
                    tint;
        ready[i] = 1;
        ++evaluated;
    }

    // One cell's four corners in bilinear order: x0z0, x1z0, x0z1, x1z1.
    struct Corners {
        f32 h00, h10, h01, h11;
        Vec3 a00, a10, a01, a11;
        f32 snow;     // the cell's mean cover
        f32 snowLine; // m
    };
    Corners corners(u32 cgx, u32 cgz) const {
        ensure(cgx, cgz);
        ensure(cgx + 1, cgz);
        ensure(cgx, cgz + 1);
        ensure(cgx + 1, cgz + 1);
        const u32 i00 = cgz * (cells + 1) + cgx;
        const u32 i01 = (cgz + 1) * (cells + 1) + cgx;
        return { height[i00], height[i00 + 1], height[i01], height[i01 + 1],
                 albedo[i00], albedo[i00 + 1], albedo[i01], albedo[i01 + 1],
                 0.25f * (snow[i00] + snow[i00 + 1] + snow[i01] +
                          snow[i01 + 1]),
                 regionAt(originX + (static_cast<f32>(cgx) + 0.5f) * cellSize,
                          originZ + (static_cast<f32>(cgz) + 0.5f) * cellSize)
                     .snowLine };
    }

    static CornerLattice build(const TerrainParams& params,
                               const GrassScatterTuning& tuning,
                               const ChunkFrame& frame) {
        const u32 cells = frame.cells;
        CornerLattice lattice;
        lattice.cells = cells;
        lattice.params = &params;
        lattice.tuning = &tuning;
        lattice.originX = frame.originX;
        lattice.originZ = frame.originZ;
        lattice.cellSize = frame.cellSize;
        lattice.height.resize((cells + 1) * (cells + 1));
        lattice.albedo.resize((cells + 1) * (cells + 1));
        lattice.snow.resize((cells + 1) * (cells + 1));
        lattice.ready.assign((cells + 1) * (cells + 1), 0);

        // Coarse tint sub-lattice (~8 m): regionShadingAt drifts over
        // ~700 m — one eval per coarse point, bilerped to the corners,
        // instead of one per 0.6 m corner (GrassScatterTuning::coarseTint;
        // OFF = the exact per-corner reference).
        const f32 cornerSpan = static_cast<f32>(cells) * frame.cellSize;
        lattice.coarseN =
            glm::max(2u, static_cast<u32>(cornerSpan / 8.0f) + 2u);
        lattice.coarseStep =
            cornerSpan / static_cast<f32>(lattice.coarseN - 1);
        if (tuning.coarseTint) {
            const u32 n = lattice.coarseN;
            lattice.coarse.resize(static_cast<size_t>(n) * n);
            for (u32 gz = 0; gz < n; ++gz) {
                for (u32 gx = 0; gx < n; ++gx) {
                    lattice.coarse[static_cast<size_t>(gz) * n + gx] =
                        regionOf(params,
                                 frame.originX + static_cast<f32>(gx) *
                                                     lattice.coarseStep,
                                 frame.originZ + static_cast<f32>(gz) *
                                                     lattice.coarseStep);
                }
            }
        }
        return lattice;
    }
};

// How thick the tall grass stands on each ground variant (terrain_zones: v0
// grass, v1 worn path, v2 stones, v3 dirt): wear and stones thin it.
constexpr f32 kZoneGrowth[kGrassVariantCount] = { 1.0f, 0.6f, 0.75f, 0.6f };

// Species per Voronoi clump (jittered grid, ~2.4 m): neighboring tufts share
// a shade and mostly a species, so patches read as vegetation, not as noise
// (docs/PAYSAGE.md §1.7). Which species: the climate of the spot against
// each one's habitat (grassHabitat), times a colony field of its own, so one
// wins over several clumps at a time. Sites are resolved per tuft (nearest of
// the 3x3 neighbor sites — pure arithmetic), their mix once per chunk build.
class ClumpPicker {
public:
    static constexpr f32 kClumpSize = 2.4f;

    struct Clump {
        i32 dominant { -1 }; // -1 = nothing of this tier lives here
        f32 shade { 1.0f };
        Vec2 center {};
        // Running sums of the species' shares, up to 1.
        array<f32, kGrassSpeciesCount> upTo {};
    };

    ClumpPicker(const TerrainParams& terrainParams, const GrassFlora& plants,
                GrassTier kind)
        : params(terrainParams), flora(plants), tier(kind) {}

    // The clump owning (x, z), its mix resolved on first visit from the
    // climate the caller sampled at the cell.
    const Clump& pick(f32 x, f32 z, const GrassClimate& climate) {
        const i32 bx = static_cast<i32>(std::floor(x / kClumpSize));
        const i32 bz = static_cast<i32>(std::floor(z / kClumpSize));
        i32 bestX = bx;
        i32 bestZ = bz;
        Vec2 bestSite {};
        f32 bestD = 1e9f;
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
                const Vec2 candidate = site(bx + dx, bz + dz);
                const f32 d = (candidate.x - x) * (candidate.x - x) +
                              (candidate.y - z) * (candidate.y - z);
                if (d < bestD) {
                    bestD = d;
                    bestX = bx + dx;
                    bestZ = bz + dz;
                    bestSite = candidate;
                }
            }
        }
        const u64 key =
            (static_cast<u64>(static_cast<u32>(bestX)) << 32) |
            static_cast<u32>(bestZ);
        const auto it = clumps.find(key);
        if (it != clumps.end()) {
            return it->second;
        }
        return clumps.emplace(key, resolve(key, bestSite, climate))
            .first->second;
    }

private:
    // Jittered site of the clump grid cell (gx, gz), in world meters.
    Vec2 site(i32 gx, i32 gz) const {
        const u32 h = hashU32(params.seed ^ 0x51c7a3b9u ^
                              hashU32(static_cast<u32>(gx) * 0x9e3779b9u ^
                                      static_cast<u32>(gz) * 0x85ebca6bu));
        const f32 jx = static_cast<f32>(h & 0xffffu) * (1.0f / 65535.0f);
        const f32 jz = static_cast<f32>(h >> 16) * (1.0f / 65535.0f);
        return Vec2 { (static_cast<f32>(gx) + 0.15f + 0.7f * jx) *
                          kClumpSize,
                      (static_cast<f32>(gz) + 0.15f + 0.7f * jz) *
                          kClumpSize };
    }

    Clump resolve(u64 key, const Vec2& center,
                  GrassClimate climate) const {
        climate.forest = forestAt(params, center.x, center.y);
        Clump info;
        info.center = center;
        info.shade = static_cast<f32>(hashU32(
                         static_cast<u32>(key) ^
                         static_cast<u32>(key >> 32))) *
                     (1.0f / 4294967295.0f);
        f32 total = 0.0f;
        f32 best = 0.0f;
        for (size_t s = 0; s < flora.species.size(); ++s) {
            const GrassSpeciesParams& species = flora.species[s];
            f32 share = 0.0f;
            if (species.tier == tier) {
                share = grassHabitat(species, climate);
            }
            if (share > 0.0f) {
                const f32 inv = 1.0f / glm::max(species.patch, 1.0f);
                const f32 colony = glm::smoothstep(
                    0.35f, 0.72f,
                    terrain::noise01(
                        params.seed ^ (0x0a17u + 0x1111u *
                                                     static_cast<u32>(s)),
                        center.x * inv, center.y * inv));
                share *= 0.12f + colony;
            }
            total += share;
            info.upTo[s] = total;
            if (share > best) {
                best = share;
                info.dominant = static_cast<i32>(s);
            }
        }
        for (f32& sum : info.upTo) {
            sum = total > 0.0f ? sum / total : 0.0f;
        }
        return info;
    }

    const TerrainParams& params;
    const GrassFlora& flora;
    GrassTier tier;
    std::unordered_map<u64, Clump> clumps;
};

// What one cell's candidates share, resolved once per cell.
struct CellGround {
    f32 acceptP { 0.0f };   // per-candidate acceptance probability
    f32 height { 1.0f };    // of the species' own: rims and stony fringes
                            // grow lower
    bool nearPath { false };
    Vec3 normal { 0.0f, 1.0f, 0.0f };
    GrassClimate climate; // the forest is the clump's to ask
    CornerLattice::Corners corners {};
};

// Resolves one cell's shared ground, or nothing when the cell grows nothing
// of that tier (outside a patch for the tall one, under local water, solid
// rock without crevices, under the snow).
std::optional<CellGround> sampleCell(const TerrainParams& params,
                                     const GrassScatterTuning& tuning,
                                     const ChunkFrame& frame,
                                     const CornerLattice& lattice,
                                     const CliffTops* cliffs,
                                     GrassTier tier, u32 cgx, u32 cgz,
                                     GrassTiming* timing) {
    const f32 cellX = frame.cellCenterX(cgx);
    const f32 cellZ = frame.cellCenterZ(cgz);
    // Near-BINARY presence: even moderately inside the mask the clump is
    // at FULL density; only the rim thins, and grows lower, so a patch
    // rises out of the turf instead of standing on it like a hedge.
    const f32 patch = patchMask(params.seed, tuning, cellX, cellZ);
    const f32 presence =
        glm::smoothstep(tuning.presenceLo, tuning.presenceHi, patch);
    const bool tall = tier == GrassTier::Tall;
    if (tall && presence < 0.02f) {
        return std::nullopt;
    }
    if (timing) {
        ++timing->cellsInPatch;
    }
    CellGround cell;
    cell.corners = lattice.corners(cgx, cgz);
    CornerLattice::Corners& c = cell.corners;
    // On a block the ledge is the ground; in one, nothing grows.
    f32 soil = 1.0f;
    if (cliffs != nullptr &&
        cliffs->topAt(cellX, cellZ) > 0.5f * CliffTops::kNone) {
        const auto ledge = cliffs->ledgeAt(cellX, cellZ);
        if (ledge) {
            const f32 half = 0.5f * frame.cellSize;
            const f32 dx = -ledge->normal.x / ledge->normal.y * half;
            const f32 dz = -ledge->normal.z / ledge->normal.y * half;
            c.h00 = ledge->y - dx - dz;
            c.h10 = ledge->y + dx - dz;
            c.h01 = ledge->y - dx + dz;
            c.h11 = ledge->y + dx + dz;
            // The thin soil of a ledge: patches, as the stone shows them.
            soil = glm::smoothstep(
                0.30f, 0.60f,
                terrain::noise01(params.seed ^ 0x2be1a9c3u, cellX / 7.0f,
                                 cellZ / 7.0f));
        } else {
            return std::nullopt;
        }
    } else if (cliffs != nullptr) {
        // Little grows through the stones of a talus.
        soil = 1.0f - 0.85f * cliffs->talusAt(params, cellX, cellZ,
                                              0.25f * (c.h00 + c.h10 + c.h01 +
                                                       c.h11));
    }
    // Cell normal from its corners — grass shading barely perturbs it,
    // lattice precision is plenty.
    cell.normal = glm::normalize(
        Vec3 { -(c.h10 - c.h00 + c.h11 - c.h01) / (2.0f * frame.cellSize),
               1.0f,
               -(c.h01 - c.h00 + c.h11 - c.h10) / (2.0f * frame.cellSize) });
    const f32 hMid = 0.25f * (c.h00 + c.h10 + c.h01 + c.h11);
    // Density RAMP, not a cutoff: the splat's grass/rock blend zone is ALSO
    // the blade rarefaction zone (docs/PAYSAGE.md §1.7). materialCutoff keeps
    // its meaning as the full-density threshold; tufts thin AND shrink below
    // it. Where the ramp dies on solid rock, sparse low tufts grow in the
    // crevices instead.
    const terrain::RegionFields fields =
        terrain::regionFieldsAt(params, cellX, cellZ);
    // The rule's slope, not the shading normal: a path's bench reads
    // the hillside it was cut in.
    Vec3 ruleNormal = cell.normal;
    ruleNormal.y = glm::min(
        ruleNormal.y, 1.0f - terrain::pathBenchSlope(params, cellX, cellZ));
    const terrain::MaterialWeights weights = terrain::materialWeightsAt(
        params, cellX, cellZ, hMid, ruleNormal, fields);
    if (terrain::underLocalWater(params, frame.water, cellX, cellZ, hMid,
                                 0.1f)) {
        return std::nullopt;
    }
    const f32 matRamp = glm::smoothstep(tuning.materialCutoff - 0.37f,
                                        tuning.materialCutoff, weights.grass);
    cell.climate = { .temperature = fields.temperature,
                     .wetness = fields.biomeWetness,
                     .altitude = hMid - c.snowLine };
    const f32 zone = kZoneGrowth[glm::min<u32>(
        terrain::grassZoneAt(cellX, cellZ).variantA, kGrassVariantCount - 1)];
    if (tall) {
        cell.acceptP = presence * matRamp * zone;
        cell.height = (0.55f + 0.45f * matRamp) *
                      glm::mix(0.5f, 1.0f,
                               glm::smoothstep(0.0f, 0.55f, patch));
        if (matRamp < 0.02f) {
            const f32 rocky = weights.rock + weights.cliff;
            if (rocky < 0.45f) {
                return std::nullopt;
            }
            cell.acceptP = 0.05f * rocky;
            cell.height = 0.4f;
        }
    } else {
        // Under the tall grass a little less of it is enough.
        cell.acceptP = matRamp * (1.0f - 0.15f * presence);
        cell.height = 0.6f + 0.4f * matRamp;
    }
    cell.acceptP *= (1.0f - c.snow) * soil;
    cell.height *= 0.6f + 0.4f * soil;
    if (cell.acceptP < 0.01f) {
        return std::nullopt;
    }
    cell.nearPath =
        params.paths &&
        params.paths->sample(cellX, cellZ).distance < 8.0f;
    return cell;
}

// One cell's candidate loop: jittered position, acceptance, species, then
// what makes this tuft not the next one. Each candidate owns a HashRng seeded
// from the chunk, the tier and its index on the fine grid, so its draws never
// depend on what grew around it; the draw ORDER is part of the scatter's
// determinism contract.
void scatterCell(const TerrainParams& params, const ChunkFrame& frame,
                 const GrassFlora& flora, GrassTier tier,
                 const CellGround& cell, ClumpPicker& clumps, u32 cgx,
                 u32 cgz, vector<GrassSystem::Instance>& out) {
    const CornerLattice::Corners& c = cell.corners;
    const f32 cellMinX = frame.cellMinX(cgx);
    const f32 cellMinZ = frame.cellMinZ(cgz);
    const u32 salt = tier == GrassTier::Tall ? 0x6b79a3f1u : 0x2d51c4e9u;
    for (u32 sz = 0; sz < ChunkFrame::kCell; ++sz) {
        for (u32 sx = 0; sx < ChunkFrame::kCell; ++sx) {
            const u32 gx = cgx * ChunkFrame::kCell + sx;
            const u32 gz = cgz * ChunkFrame::kCell + sz;
            if (gx >= frame.perSide || gz >= frame.perSide) {
                continue;
            }
            HashRng rng { hashU32(params.seed ^ salt) ^
                          hashU32(static_cast<u32>(frame.cx * 73856093 ^
                                                   frame.cz * 19349663) ^
                                  (gz * frame.perSide + gx)) };
            const f32 x = frame.originX +
                          (static_cast<f32>(gx) + rng.next()) * frame.spacing;
            const f32 z = frame.originZ +
                          (static_cast<f32>(gz) + rng.next()) * frame.spacing;
            if (rng.next() >= cell.acceptP) {
                continue;
            }
            const f32 fx = (x - cellMinX) / frame.cellSize;
            const f32 fz = (z - cellMinZ) / frame.cellSize;
            const f32 h = glm::mix(glm::mix(c.h00, c.h10, fx),
                                   glm::mix(c.h01, c.h11, fx), fz);
            const Vec3 rootAlbedo = glm::mix(glm::mix(c.a00, c.a10, fx),
                                             glm::mix(c.a01, c.a11, fx), fz);
            const ClumpPicker::Clump& clump = clumps.pick(x, z, cell.climate);
            if (clump.dominant < 0) {
                continue;
            }
            // Mostly the clump's own plant, the rest whatever else is at
            // home there: a meadow is a mix.
            constexpr f32 kDominance = 0.6f;
            u32 kind = static_cast<u32>(clump.dominant);
            const f32 own = rng.next();
            const f32 draw = rng.next();
            if (own >= kDominance) {
                kind = 0;
                while (kind + 1 < flora.species.size() &&
                       draw >= clump.upTo[kind]) {
                    ++kind;
                }
            }
            const GrassSpeciesParams& species = flora.species[kind];
            const f32 height =
                species.height * cell.height *
                (1.0f - species.heightVariety * rng.next());
            const bool bears = species.head != GrassHead::None &&
                               rng.next() < species.headShare;
            const u32 key = quantized(rng.next(), 4096);
            const u32 jitter = quantized(rng.next(), 4096);
            const u32 lean = quantized(rng.next(), 256);
            const u32 normalX = quantized(cell.normal.x * 0.5f + 0.5f, 4096);
            const u32 normalZ = quantized(cell.normal.z * 0.5f + 0.5f, 4096);
            const u32 traits =
                kind | (bears ? 1u << 4 : 0u) |
                (cell.nearPath ? 1u << 5 : 0u) |
                (tier == GrassTier::Turf ? 1u << 6 : 0u) |
                (quantized(clump.shade, 256) << 7) | (lean << 15);
            out.push_back({
                .root = { x, h, z, height },
                .packed = { packAlbedo(rootAlbedo),
                            static_cast<f32>(normalX | (normalZ << 12)),
                            static_cast<f32>(key | (jitter << 12)),
                            static_cast<f32>(traits) },
            });
        }
    }
}

// The low 12 bits of a tuft's third lane (grass.vert reads the same).
u32 keepKey(const GrassSystem::Instance& instance) {
    return static_cast<u32>(instance.packed.z) & 4095u;
}
u32 traitsOf(const GrassSystem::Instance& instance) {
    return static_cast<u32>(instance.packed.w);
}
bool isTurf(const GrassSystem::Instance& instance) {
    return (traitsOf(instance) >> 6) & 1u;
}

} // namespace

vector<GrassSystem::Instance> scatterGrass(const TerrainParams& params,
                                           const GrassScatterTuning& tuning,
                                           i32 cx, i32 cz,
                                           GrassTiming* timing,
                                           const CliffTops* cliffs) {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<f64, std::milli>(b - a).count();
    };
    vector<GrassSystem::Instance> result;
    if (!tuning.flora || tuning.flora->species.empty()) {
        return result;
    }
    const GrassFlora& flora = *tuning.flora;
    for (const GrassTier tier : { GrassTier::Tall, GrassTier::Turf }) {
        const auto t0 = timing ? Clock::now() : Clock::time_point {};
        const ChunkFrame frame = ChunkFrame::build(
            params,
            tier == GrassTier::Tall ? tuning.spacing : tuning.turfSpacing, cx,
            cz);
        const CornerLattice lattice =
            CornerLattice::build(params, tuning, frame);
        ClumpPicker clumps { params, flora, tier };
        if (timing) {
            timing->latticeMs += ms(t0, Clock::now());
            timing->cells += static_cast<u64>(frame.cells) * frame.cells;
        }
        result.reserve(result.size() + frame.perSide * frame.perSide / 2);
        for (u32 cgz = 0; cgz < frame.cells; ++cgz) {
            for (u32 cgx = 0; cgx < frame.cells; ++cgx) {
                const auto tc = timing ? Clock::now() : Clock::time_point {};
                const std::optional<CellGround> cell =
                    sampleCell(params, tuning, frame, lattice, cliffs,
                               tier, cgx, cgz, timing);
                const auto tb = timing ? Clock::now() : Clock::time_point {};
                if (timing) {
                    timing->cellsMs += ms(tc, tb);
                }
                if (!cell) {
                    continue;
                }
                const size_t before = result.size();
                scatterCell(params, frame, flora, tier, *cell, clumps, cgx,
                            cgz, result);
                if (timing) {
                    ++timing->cellsGrown;
                    timing->candidates +=
                        ChunkFrame::kCell * ChunkFrame::kCell;
                    timing->blades += result.size() - before;
                    timing->bladesMs += ms(tb, Clock::now());
                }
            }
        }
        if (timing) {
            timing->corners += lattice.evaluated;
        }
    }
    const auto ts = timing ? Clock::now() : Clock::time_point {};
    // Sort by the density-LOD keep key (uniform random per tuft):
    // grass.vert clips the tufts whose key exceeds the metric
    // density curve, so a PREFIX of this buffer is EXACTLY the set the
    // shader keeps. draw() cuts the prefix with the same curve — the
    // vertex shader never even sees the tail it would have clipped.
    std::stable_sort(result.begin(), result.end(),
              [](const GrassSystem::Instance& a,
                 const GrassSystem::Instance& b) {
                  return keepKey(a) < keepKey(b);
              });
    if (timing) {
        timing->sortMs += ms(ts, Clock::now());
    }
    return result;
}

void GrassSystem::create(rhi::Device& device, ShaderLibrary& shaders,
                         core::JobSystem& jobSystem) {
    streamer.create(jobSystem, "grassScatter");

    const TuftMeshes& meshes = tuftMeshes();
    tuftVertexBuffer = { device, device.createBuffer(
        { .usage = rhi::BufferUsage::Vertex,
          .size = meshes.vertices.size() * sizeof(Vec4) },
        meshes.vertices.data()) };
    tuftIndexBuffer = { device, device.createBuffer(
        { .usage = rhi::BufferUsage::Index,
          .size = meshes.indices.size() * sizeof(u16) },
        meshes.indices.data()) };

    shaders.load(kGrassShader, { render::kFrameUbo },
                 { { "uShadowMap", 1 }, { "uFireScorch", 10 } });
    refreshPipeline(device, shaders);
}

void GrassSystem::destroy(rhi::Device& device) {
    (void)device; // Unique handles free through their device
    streamer.invalidateAll([](Chunk&) {});
    instances = 0;
    pipeline.reset();
    tuftIndexBuffer.reset();
    tuftVertexBuffer.reset();
}

void GrassSystem::regenerate(rhi::Device& device) {
    (void)device; // the erases free the instance buffers
    streamer.invalidateAll([](Chunk&) {});
    instances = 0;
}

void GrassSystem::invalidateChunks(rhi::Device& /*device*/,
                                   const vector<u64>& keys) {
    for (const u64 key : keys) {
        const auto it = streamer.chunks.find(key);
        if (it == streamer.chunks.end()) {
            continue;
        }
        if (!it->second.resident) {
            // Build in flight against the OLD terrain: the pump drops
            // the landing payload and the ring re-requests.
            it->second.stale = true;
            continue;
        }
        instances -= it->second.instanceCount;
        // update() re-requests + re-scatters with new heights (the erase
        // frees the instance buffer).
        streamer.chunks.erase(it);
    }
}

u32 GrassSystem::cellOf(const Instance& instance, i32 cx, i32 cz) {
    const bool turf = isTurf(instance);
    const u32 side = turf ? kTurfCells : kCells;
    const f32 perCell = TerrainSystem::kChunkSize / static_cast<f32>(side);
    const auto along = [&](f32 at, i32 chunk) {
        const f32 from = static_cast<f32>(chunk) * TerrainSystem::kChunkSize;
        return static_cast<u32>(
            glm::clamp(static_cast<i32>(std::floor((at - from) / perCell)), 0,
                       static_cast<i32>(side) - 1));
    };
    const u32 cell =
        along(instance.root.z, cz) * side + along(instance.root.x, cx);
    return turf ? cell + kCells * kCells : cell;
}

void GrassSystem::sortByCell(vector<Instance>& blades, i32 cx, i32 cz) {
    // det-ok: stable, and the tufts arrive in a total order (the key)
    std::stable_sort(blades.begin(), blades.end(),
                     [cx, cz](const Instance& a, const Instance& b) {
                         return cellOf(a, cx, cz) < cellOf(b, cx, cz);
                     });
}

void GrassSystem::update(rhi::Device& device, const TerrainParams& params,
                         const Vec3& cameraPos, bool holdRequests,
                         const CliffsAt& cliffTops) {
    frameIndices = 0; // the frame's draw() sums into these
    frameBlades = 0;
    // Budgeted uploads (the ring mechanics live in core::ChunkStreamer;
    // this lambda is the grass-specific accept + GPU upload).
    streamer.pump(streamer.kUploadCountCap, streamer.kUploadMsBudget,
                  [&](u64 key, auto& built) {
        const auto it = streamer.chunks.find(key);
        if (it == streamer.chunks.end() ||
            (it->second.resident && !it->second.growing)) {
            return false;
        }
        if (it->second.stale) {
            // Scattered against terrain/water that changed mid-flight:
            // drop the payload, the ring re-requests with fresh params.
            streamer.chunks.erase(it);
            return false;
        }
        Chunk& chunk = it->second;
        const vector<Instance>& blades = built.payload.blades;
        if (chunk.resident) {
            instances -= chunk.instanceCount;
            chunk.cells.clear();
        }
        chunk.growing = false;
        chunk.cliffs = built.payload.cliffs;
        chunk.instanceCount = static_cast<u32>(blades.size());
        if (chunk.instanceCount > 0) {
            chunk.instanceBuffer = { device, device.createBuffer(
                { .usage = rhi::BufferUsage::Vertex,
                  .size = blades.size() * sizeof(Instance) },
                blades.data()) };
            // The payload arrives cell by cell, key-sorted inside each
            // (sortByCell).
            const i32 cx = core::chunkKeyCx(key);
            const i32 cz = core::chunkKeyCz(key);
            chunk.cells.clear();
            u32 inCell = ~0u; // none yet
            for (u32 k = 0; k < chunk.instanceCount; ++k) {
                const Instance& instance = blades[k];
                const Vec3 root { instance.root };
                const u32 cell = cellOf(instance, cx, cz);
                if (cell != inCell) {
                    inCell = cell;
                    chunk.cells.push_back({ .first = k,
                                            .turf = isTurf(instance),
                                            .lo = root,
                                            .hi = root });
                }
                Cell& into = chunk.cells.back();
                ++into.count;
                into.lo = glm::min(into.lo, root);
                into.hi = glm::max(into.hi, root);
                into.tallest = glm::max(into.tallest, instance.root.w);
                // grass.vert keeps a tuft while its key passes under the
                // density: the first step whose density passes it.
                const f32 need = static_cast<f32>(keepKey(instance)) *
                                 (1.0f / 4096.0f) *
                                 static_cast<f32>(kDensitySteps);
                const u32 step = static_cast<u32>(std::ceil(need));
                ++into.kept[step];
            }
            for (Cell& cell : chunk.cells) {
                for (u32 j = 1; j <= kDensitySteps; ++j) {
                    cell.kept[j] += cell.kept[j - 1];
                }
                cell.kept[kDensitySteps] = cell.count;
            }
        }
        chunk.resident = true;
        instances += chunk.instanceCount;
        return true;
    });

    // Request missing chunks in the grass ring — nearest first, budgeted
    // (the rest is re-detected next frame; the state IS the queue).
    const i32 camCx = core::chunkCoordOf(cameraPos.x, TerrainSystem::kChunkSize);
    const i32 camCz = core::chunkCoordOf(cameraPos.z, TerrainSystem::kChunkSize);
    const auto grow = [&](i32 cx, i32 cz) {
        streamer.enqueueBuild(cx, cz, [params, tuning = scatterTuning, cx, cz,
                                       blocks = cliffTops(cx, cz)] {
            Grown grown { scatterGrass(params, tuning, cx, cz, nullptr,
                                       blocks.get()),
                          blocks };
            sortByCell(grown.blades, cx, cz);
            return grown;
        });
    };
    // Again round blocks that came or went since: one chunk a frame.
    for (auto& [key, chunk] : streamer.chunks) {
        const i32 cx = core::chunkKeyCx(key);
        const i32 cz = core::chunkKeyCz(key);
        if (!holdRequests && chunk.resident && !chunk.growing &&
            chunk.cliffs != cliffTops(cx, cz)) {
            chunk.growing = true;
            grow(cx, cz);
            break;
        }
    }
    if (!holdRequests) {
        streamer.requestMissing(
            camCx, camCz, kViewRadius,
            streamer.requestBudget(kMinRequestsPerFrame),
            [&](i32 cx, i32 cz, i32, i32) {
                return !streamer.chunks.contains(core::chunkKey(cx, cz));
            },
            [&](i32 cx, i32 cz, i32, i32) {
                streamer.chunks.emplace(core::chunkKey(cx, cz), Chunk {});
                grow(cx, cz);
            });
    }

    // Evict beyond hysteresis.
    streamer.evictFar(camCx, camCz, kEvictRadius, [&](Chunk& chunk) {
        // The erase frees the instance buffer.
        if (chunk.resident) {
            instances -= chunk.instanceCount;
        }
    });
}

void GrassSystem::refreshPipeline(rhi::Device& device,
                                  ShaderLibrary& shaders) {
    pipeline.ensure(device, shaders, [&] {
        return device.createPipeline(
            { .shader = shaders.get(kGrassShader),
              .vertexBuffers =
                  { { .stride = sizeof(Vec4),
                      .attributes = { { .location = 0,
                                        .format = rhi::VertexFormat::F32x4,
                                        .offset = 0 } } },
                    { .stride = sizeof(Instance),
                      .stepMode = rhi::VertexStepMode::Instance,
                      .attributes =
                          { { .location = 1,
                              .format = rhi::VertexFormat::F32x4,
                              .offset = offsetof(Instance, root) },
                            { .location = 2,
                              .format = rhi::VertexFormat::F32x4,
                              .offset = offsetof(Instance, packed) } } } },
              // Pure geometry, opaque: depth-write on so blades sort
              // against the terrain and each other; visible from both
              // sides.
              .depth = render::kDepthOpaque,
              .cull = rhi::CullMode::None });
    });
}

void GrassSystem::draw(rhi::CommandBuffer& cmd,
                       rhi::BindGroupHandle frameBindGroup,
                       rhi::BindGroupHandle shadowBindGroup,
                       const Vec3& cameraPos, const Frustum* frustum) {
    cmd.setPipeline(pipeline);
    cmd.setBindGroup(0, frameBindGroup);
    if (shadowBindGroup.id != 0) {
        cmd.setBindGroup(2, shadowBindGroup);
    }
    cmd.setVertexBuffer(0, tuftVertexBuffer);
    cmd.setIndexBuffer(tuftIndexBuffer, rhi::IndexFormat::U16);
    vector<Draw>& draws = drawScratch;
    draws.clear();
    for (const auto& [key, chunk] : streamer.chunks) {
        if (!chunk.resident || chunk.instanceCount == 0) {
            continue;
        }
        for (const Cell& cell : chunk.cells) {
            // Distance to the cell's roots, the shader's metric (3D).
            const Vec3 off = glm::max(
                glm::max(cell.lo - cameraPos, cameraPos - cell.hi),
                Vec3 { 0.0f });
            const f32 nearest = glm::length(off);
            if (nearest > (cell.turf ? renderTuning.turfReach
                                     : renderTuning.fadeEnd)) {
                continue; // every blade fully sunk into the ground
            }
            // A blade rotates about its root, so its tip stays within its
            // length; the player's push adds at most 0.9 of it
            // (grass.vert), the rest covers the tuft's spread and heads.
            const f32 reach =
                renderTuning.heightScale * cell.tallest * 1.9f + 0.5f;
            if (frustum && !frustum->intersectsAabb(cell.lo - Vec3 { reach },
                                                    cell.hi + Vec3 { reach })) {
                continue;
            }
            // Density LOD prefix: the cell is SORTED by the keep key, so
            // its first N blades are the set grass.vert keeps at the
            // cell's NEAREST distance (density is monotonic in distance —
            // every blade of the cell is at least that far). Same curve
            // as the shader (both read the SAME tuning — grass.vert
            // through uGrassLodInfo), read one step up in `kept`.
            const f32 thin = glm::smoothstep(renderTuning.thinStart,
                                             renderTuning.thinEnd, nearest);
            const f32 sparse =
                glm::mix(1.0f, kDistantShare,
                         glm::smoothstep(renderTuning.thinEnd,
                                         glm::max(renderTuning.fadeStart,
                                                  renderTuning.thinEnd + 1.0f),
                                         nearest));
            // The margin covers the shader's own rounding of the curve.
            const f32 density =
                cell.turf
                    ? 1.0f
                    : glm::mix(1.0f, renderTuning.farDensity, thin) * sparse +
                          1e-3f;
            const u32 step = glm::min(
                kDensitySteps,
                1u + static_cast<u32>(glm::max(density, 0.0f) *
                                      static_cast<f32>(kDensitySteps)));
            const u32 count = cell.kept[step];
            if (count > 0) {
                draws.push_back({ nearest, &chunk, cell.first, count,
                                  cell.turf });
            }
        }
    }
    // Front-to-back: near blades fill the depth buffer first, so the
    // grass behind them early-z-rejects instead of shading over.
    // det-ok: a frame's draw order, not generated data
    std::sort(draws.begin(), draws.end(),
              [](const Draw& a, const Draw& b) {
                  return a.nearest < b.nearest;
              });
    const Chunk* bound = nullptr;
    for (const Draw& d : draws) {
        if (d.chunk != bound) {
            bound = d.chunk;
            cmd.setVertexBuffer(1, d.chunk->instanceBuffer);
        }
        const TuftMesh* mesh = d.turf ? tuftMeshes().turf : tuftMeshes().tall;
        while (d.nearest >= mesh->until) {
            ++mesh;
        }
        cmd.drawIndexed(mesh->indexCount, d.count, mesh->firstIndex, d.first);
        frameIndices += mesh->indexCount * d.count;
        frameBlades += d.count * mesh->blades;
    }
}

} // namespace render
