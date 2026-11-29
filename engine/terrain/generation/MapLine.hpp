#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"
#include "engine/terrain/generation/MapLineTypes.hpp"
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

// The line segment `cellCross` of grid line `lineIndex` (the identity
// MapGrid.hpp gives a border segment: x = lineIndex * mapSize for a
// vertical line, along z in [cellCross, cellCross + 1) * mapSize).
// `texel` = the routing texel of the line window; 0 = the maps' own
// (TileBakeParams::hydroTexelResolved).
MapLine computeMapLine(const TileBakeParams& params,
                       const ContinentGround& continent, f32 mapSize,
                       i32 lineIndex, i32 cellCross, bool vertical,
                       f32 texel = 0.0f);

// The same line read on any ground (the fine ground of the maps it
// separates): `groundAt` is sampled on a window `depth` deep on each
// side of the line and past each end of the segment, at `texel`.
MapLine computeMapLineOn(const TileBakeParams& params,
                         const std::function<f32(f32, f32)>& groundAt,
                         f32 mapSize, i32 lineIndex, i32 cellCross,
                         bool vertical, f32 texel, f32 depth);

// The four lines of map (mapX, mapZ): west, east, north (low z), south —
// read at the continent's own texel.
vector<MapLine> computeMapLines(const TileBakeParams& params,
                                const ContinentGround& continent,
                                f32 mapSize, i32 mapX, i32 mapZ);

// The stamps of a map's gates. `fineAt` samples the map's fine ground
// (before any water); it is read ON the lines only, where the two
// neighbours' fine grounds agree, so both build the same stamps. A
// gate sits in the talweg nearest its crossing and imposes the lower
// of the line's water level and the talweg's own.
vector<GateStamp> buildGateStamps(const TileBakeParams& params,
                                  const vector<MapLine>& lines,
                                  const std::function<f32(f32, f32)>& fineAt);

} // namespace render::terraingen
