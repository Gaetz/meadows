#pragma once

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"
#include "engine/terrain/generation/TileBake.hpp"

// The LINE between two maps as a world object (docs/BATI.md, seam
// journal): what crosses a map line is decided above the maps, once,
// from data both neighbours share — never by one map's own bake, never
// by reading the other's. A map refines its inside; it does not move a
// crossing.
//
// A line is read on the CONTINENT ground (the ground every map's
// stage-1 is cut from, node for node), one map deep on each side: the
// hydrology of a square window of two map sizes centred on the line's
// middle. Its result is the line's boundary condition for both maps:
//   - a GATE where a course crosses the line (a place, a water level,
//     a width, the true drainage);
//   - a LAKE stretch where a basin floods the line (a water level);
//   - natural ground everywhere else.
// Pure in (params, continent, mapSize, line identity): the two maps a
// line separates compute the same MapLine by construction.

namespace render::terraingen {

struct LineGate {
    f32 along { 0.0f }; // world coordinate along the line
    f32 x { 0.0f };     // the crossing, world
    f32 z { 0.0f };
    f32 surface { 0.0f };   // the course's routing surface at the crossing
    f32 halfWidth { 0.0f }; // by the width law, master drainage applied
    f32 area { 0.0f };      // m² of drainage at the crossing
    u32 tier { 0 };         // 0 ruisseau, 1 rivière, 2 fleuve
    f32 bed { 0.0f };       // the line window's ground under the crossing
    f32 pierce { 0.0f };    // what the line's own piercing cut there (<= 0)
};

// A stretch of the line under a lake.
struct LineLake {
    f32 from { 0.0f }; // world coordinates along the line
    f32 to { 0.0f };
    f32 level { 0.0f };
};

struct MapLine {
    bool vertical { false }; // x = lineAt (else z = lineAt)
    f32 lineAt { 0.0f };
    f32 alongMin { 0.0f }; // the segment [alongMin, alongMin + length)
    f32 length { 0.0f };
    vector<LineGate> gates; // by `along`
    vector<LineLake> lakes; // by `from`
    // Window nodes the continent ground does not cover (read as sea).
    u32 offContinent { 0 };
};

// The line segment `cellCross` of grid line `lineIndex` (the identity
// MapGrid.hpp gives a border segment: x = lineIndex * mapSize for a
// vertical line, along z in [cellCross, cellCross + 1) * mapSize).
// `texel` = the routing texel of the line window; 0 = the maps' own
// (TileBakeParams::hydroTexelResolved).
MapLine computeMapLine(const TileBakeParams& params,
                       const ContinentGround& continent, f32 mapSize,
                       i32 lineIndex, i32 cellCross, bool vertical,
                       f32 texel = 0.0f);

} // namespace render::terraingen
