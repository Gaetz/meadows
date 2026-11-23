#pragma once

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/Finalize.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"

// The SETTLEMENT SITES (docs/PAYSAGE.md §7.10): a village is chosen on
// the ground and the water the map really has — after the erosion, the
// piercing and the routing — and its terraces are then cut into that
// ground. A site drawn BEFORE the erosion does not hold (measured: the
// erosion moves the ground by tens of meters and routes its courses
// elsewhere than the plan believed). A village stands on several
// levels: a stair of terraces fitted to the slope it leans on, or a
// stepped mound where the ground is level. Pure functions of the map's
// hydrology window: every slice cuts the same villages.

namespace render::terraingen {

struct Village {
    f32 x { 0.0f };
    f32 z { 0.0f };
    f32 theta { 0.0f };  // the stair rises along this axis (uphill)
    f32 radius { 0.0f }; // half-depth along the axis; wider across it
    u32 levels { 2 };
    // The terraces' heights (m, absolute), the lowest first: along the
    // axis for a stair, from the rim inward for a mound.
    f32 level[3] {};
    bool mound { false };
    u32 hash { 0 };
};

// The villages of a map: `window` / `ground` are the hydrology window
// and its final (pierced) ground, `hydro` the courses and lakes routed
// on it; the footprints stay inside the map rect (minX, minZ, size).
// params.villageSpacing = 0: none.
vector<Village> placeVillages(const GridSpec& window, const vector<f32>& ground,
                              const HydrologyResult& hydro, f32 seaLevel,
                              f32 minX, f32 minZ, f32 size,
                              const FinalizeParams& params, u32 seed);

// The terrace of a village under (x, z): 0 = the lowest, -1 = outside
// the footprint.
i32 villageTerraceAt(const Village& village, f32 x, f32 z);

// The village's ground at (x, z) — terraces, the banks between them,
// one ramp per bank — and how much of it replaces the natural ground
// there ([0,1]: 1 on the footprint, fading to 0 across the skirt).
f32 villageGroundAt(const Village& village, f32 x, f32 z, f32& weight);

// A path between two villages: the route a walker takes on the map's
// final ground (least cost: the grade of each step, the cliffs, the
// water by its tier, the fords), from one village's heart to the
// other's. `points` are (x, ground, z), ~16 m apart.
struct MapPath {
    u32 from { 0 }; // indices into the map's villages
    u32 to { 0 };
    u32 tier { 1 }; // 0 sentier, 1 chemin, 2 route
    f32 length { 0.0f };
    vector<Vec3> points;
};

// The paths of a map: its villages linked to their neighbours (two
// villages within params.villagePathReach with no third nearer to
// both), each link routed on the window's ground.
vector<MapPath> routeVillagePaths(const GridSpec& window,
                                  const vector<f32>& ground,
                                  const HydrologyResult& hydro, f32 seaLevel,
                                  const vector<Village>& villages,
                                  const FinalizeParams& params);

// Cuts the villages into a fine ground.
void stampVillages(const GridSpec& fine, vector<f32>& height,
                   const vector<Village>& villages);

} // namespace render::terraingen
