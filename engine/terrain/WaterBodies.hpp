#pragma once

#include <functional>
#include <optional>

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"
#include "engine/terrain/TerrainBase.hpp" // render::kDefaultSeaLevel

// Local water bodies: the sea plus altitude lakes (flat surfaces at their
// own level) and rivers (polyline ribbons with a monotone-downhill
// surface). Headless home (HeightPatches rationale): gameplay queries
// swim/wading through the pure functions below, the render side draws the
// same data. Built from WaterBodyForm/RiverForm records
// (world/terrain/WaterBodiesBuilder) and from sandbox tile bakes.

namespace render {

namespace terrain {
// Shared across the water stack (sim, queries, navigator) — the
// dry-surface sentinel and the height callback (§2.10: the sim samples
// ground through this, never through the renderer).
constexpr f32 kWaterInfoDry = -1.0e6f; // surface sentinel: no water
using HeightFn = std::function<f32(f32, f32)>;
// Water material presets: 16 slots, slot 0 = default water. The mesher
// clamps every materialIndex to it and the renderer's UBO mirrors it
// (WaterMaterialsUbo; GLSL side via the frame constants preamble).
constexpr u32 kMaxWaterMaterials = 16;
} // namespace terrain

// A water shading preset (WaterMaterialForm's flecs/Forms-free mirror):
// index 0 is ALWAYS default water — the default-constructed values are
// the hardcoded shader constants, bit-identical. Gameplay may read
// viscosity/temperature-ish traits from here later (mud slows swims).
struct WaterMaterialParams {
    Vec3 tint { 0.10f, 0.30f, 0.34f };
    f32 tintStrength { 0.0f };
    Vec3 deepColor { 0.008f, 0.045f, 0.055f };
    Vec3 absorption { 0.42f, 0.16f, 0.12f };
    Vec3 foamColor { 0.75f, 0.82f, 0.85f };
    f32 foamGain { 1.0f };
    Vec3 emissiveColor { 0.0f, 0.0f, 0.0f };
    f32 emissiveStrength { 0.0f };
    f32 flowSpeedScale { 1.0f };
    f32 viscosity { 0.0f };
    f32 waveScale { 1.0f };
};

struct LakeSurface {
    f32 level { 0.0f }; // water surface, meters
    // Footprint bounds; the terrain basin clips the shoreline via the
    // depth test, exactly like the sea plane does.
    f32 minX { 0.0f };
    f32 minZ { 0.0f };
    f32 maxX { 0.0f };
    f32 maxZ { 0.0f };
    Vec3 tint { 0.10f, 0.30f, 0.34f };
    f32 chop { 0.5f };
    u32 materialIndex { 0 }; // into WaterBodies::materials (0 = water)
    // Bbox-local basin mask (1 = water). Empty = the whole bbox counts
    // (hand-authored rectangular ponds); generated lakes always carry it
    // — a bbox rectangle at lake level floats over anything lower inside
    // the bounds.
    u32 maskWidth { 0 };
    u32 maskHeight { 0 };
    f32 maskTexel { 8.0f };
    vector<u8> mask;

    bool covers(f32 x, f32 z) const {
        if (x < minX || x > maxX || z < minZ || z > maxZ) {
            return false;
        }
        if (mask.empty() || maskWidth == 0 || maskHeight == 0) {
            return true;
        }
        const u32 mx = glm::min(
            static_cast<u32>(glm::max((x - minX) / maskTexel + 0.5f,
                                      0.0f)),
            maskWidth - 1);
        const u32 mz = glm::min(
            static_cast<u32>(glm::max((z - minZ) / maskTexel + 0.5f,
                                      0.0f)),
            maskHeight - 1);
        return mask[static_cast<size_t>(mz) * maskWidth + mx] != 0;
    }
};

struct RiverNode {
    f32 x { 0.0f };
    f32 z { 0.0f };
    f32 surface { 0.0f };   // water level at this node (monotone downhill
                            // along the polyline — the bake's contract)
    f32 halfWidth { 0.0f }; // meters
    f32 area { 0.0f };      // m² of drainage at the node (E9)
};

struct RiverSurface {
    vector<RiverNode> nodes; // downstream order
    // Source dressing (F4): the head's typology (RiverHeadType) and
    // whether nodes.front() IS the course's true head (not a slice
    // cut or a lake resume).
    u32 headType { 0 };
    u8 headIsSource { 0 };
    Vec3 tint { 0.10f, 0.30f, 0.34f };
    f32 flowSpeed { 1.0f };
    // The course's character (0 ruisseau, 1 rivière, 2 fleuve): the
    // bake's classification carried by RiverForm so a mod's river stays
    // the obstacle it was baked as. Gameplay reads the tier HERE, never
    // back from the flow speed derived from it.
    u32 tier { 0 };
    u32 materialIndex { 0 }; // into WaterBodies::materials (0 = water)
    // Bounds incl. widths (kept for the point queries).
    f32 minX { 0.0f };
    f32 minZ { 0.0f };
    f32 maxX { 0.0f };
    f32 maxZ { 0.0f };
};

struct WaterBodies {
    f32 seaLevel { kDefaultSeaLevel };
    vector<LakeSurface> lakes;
    vector<RiverSurface> rivers;
    // Shading presets; empty behaves as { default water }. Body
    // materialIndex values point in here (clamped by consumers).
    vector<WaterMaterialParams> materials;
};

namespace terrain {

// The highest plausible water surface over (x, z) for a probe at probeY:
// the sea (when the probe is not far above it), a covering lake whose
// level is near/above the probe (a probe under a cliff below a lake's
// bbox does NOT count), or a river ribbon overlapping the point. nullopt
// = dry. The swim controller feeds the player position as probeY.
std::optional<f32> waterSurfaceAt(const WaterBodies& bodies, f32 x, f32 z,
                                  f32 probeY);

// Rect-scoped subset: ASCENDING indices of the bodies whose bounds
// intersect the rect. The subset overloads below visit only those, in
// the same relative order — bit-identical to the full scan for any
// point INSIDE the rect, because an excluded body's own bounds test
// rejects every such point anyway. Built once per chunk by the
// scatter/grass bakes, which otherwise pay every resident body's bounds
// test (and river segment walk) per candidate (docs/archive/chantiers/CPU-PERF.md).
// The rivers come with their SEGMENT RUNS: segment i (nodes i, i+1)
// joins a run when its bounds grown by 1.4 x the larger half-width of
// its ends intersect the rect. A point inside the rect lies farther
// than 1.4 x the local half-width from every other segment, which the
// ribbon test rejects anyway — so walking the runs, ascending, visits
// exactly the segments the full walk would keep, in the same order:
// bit-identical, and a candidate no longer walks the whole course
// (139-784 nodes per published course, measured: the water test was
// 70 % of a chunk's scatter).
struct WaterBodiesSubset {
    vector<u32> lakes;
    vector<u32> rivers;
    struct SegmentRun {
        u32 river { 0 };
        u32 first { 0 }; // segments [first, end)
        u32 end { 0 };
    };
    vector<SegmentRun> runs; // ascending by river, then by segment
};
WaterBodiesSubset waterBodiesInRect(const WaterBodies& bodies, f32 minX,
                                    f32 minZ, f32 maxX, f32 maxZ);
std::optional<f32> waterSurfaceAt(const WaterBodies& bodies,
                                  const WaterBodiesSubset& subset, f32 x,
                                  f32 z, f32 probeY);
f32 waterDepthAt(const WaterBodies& bodies,
                 const WaterBodiesSubset& subset, f32 x, f32 z,
                 f32 terrainY);

// One river's contribution to the current at (x, z): flow in m/s (XZ),
// a bank-distance weight in [0,1] (0 at the bank, 1 mid-channel) and
// the local surface level. weight == 0 = the point is off this river.
// NOTE: the shader-side ribbon profile (water_surface.glsl, baked
// ribbons beyond the sim window) mirrors this projection/profile — a
// change here must be mirrored there, or the felt current and the
// rendered current drift.
struct RiverFlowSample {
    Vec2 flow { 0.0f, 0.0f };
    f32 weight { 0.0f };
    f32 surface { 0.0f };
};
RiverFlowSample riverFlowSample(const RiverSurface& river, f32 x, f32 z);

// XZ current at a point (m/s): overlapping rivers blend by bank
// distance; lakes and the sea are still (zero). Zero when dry. Same
// plausibility gating as waterSurfaceAt.
Vec2 waterFlowAt(const WaterBodies& bodies, f32 x, f32 z, f32 probeY);

// Vertical water column over terrain at height terrainY (0 = dry) — the
// pool-depth/foam bake and wading effects.
f32 waterDepthAt(const WaterBodies& bodies, f32 x, f32 z, f32 terrainY);

} // namespace terrain

} // namespace render
