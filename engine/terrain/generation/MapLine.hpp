#pragma once

#include <atomic>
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
                         bool vertical, f32 texel, f32 depth,
                         const std::atomic<bool>* cancel = nullptr);

// --- The line read on the FINE ground. A line is read on the fine
// ground (phase A, before any water) of the slices that touch it: one
// slice deep on each side, one slice past each end of the segment; the
// continent ground beyond, blended over kFineErosionHalo. A slice's fine
// ground is the one its OWN map bakes, whoever computes it (the ring of
// game::bakeMap), so the two maps a line separates still read the same
// line by construction.

// One slice's fine ground on the lines' lattice (LineSlice,
// MapLineTypes.hpp).
LineSlice lineSliceOf(const TileBakeParams& params, i32 tx, i32 tz,
                      const FinalizeResult& ground);

// `slices` in any order; a slice the line needs and does not find reads
// as continent ground (counted in MapLine::missingSlices — the two
// neighbours would then disagree).
MapLine computeFineMapLine(const TileBakeParams& params,
                           const ContinentGround& continent,
                           const vector<LineSlice>& slices, f32 mapSize,
                           i32 tilesPerSide, i32 lineIndex, i32 cellCross,
                           bool vertical,
                           const std::atomic<bool>* cancel = nullptr);

// Are two readings of one line the same line (gates, lake stretches,
// basins)? `what` names the first difference.
bool sameMapLine(const MapLine& a, const MapLine& b, str& what);

// The four lines of map (mapX, mapZ): west, east, north (low z), south —
// read at the continent's own texel.
vector<MapLine> computeMapLines(const TileBakeParams& params,
                                const ContinentGround& continent,
                                f32 mapSize, i32 mapX, i32 mapZ);

// The stamps of a map's gates. `fineAt` samples the map's fine ground
// (before any water); it is read ON the lines only, where the two
// neighbours' fine grounds agree, so both build the same stamps. A
// gate sits in the talweg nearest its crossing and imposes the lower
// of the line's water level and the talweg's own. Near a segment's end
// a gate cuts no notch (the band of the crossing line belongs to maps
// that do not carry this line): it still places the course, on the
// natural talweg.
vector<GateStamp> buildGateStamps(const TileBakeParams& params,
                                  const vector<MapLine>& lines,
                                  const std::function<f32(f32, f32)>& fineAt);

// The basins of a map's lines, each once: a lake two lines both read
// (a corner) is kept from the reading with the lower level.
vector<Lake> lineBasins(const vector<MapLine>& lines);

// A line basin as the map (mapMinX, mapMinZ, mapSize) holds it on its
// hydrology `window`: the line's level, and a footprint on the window's
// lattice. In the band of the map's lines and past the map's rect the
// footprint is the line's own (what both neighbours publish); inside,
// it sheds the cells the map's ground lifts over the level. Empty mask
// when the basin has no water on the window.
Lake holdLineBasin(const TileBakeParams& params, const Lake& basin,
                   const GridSpec& window, const vector<f32>& ground,
                   f32 mapMinX, f32 mapMinZ, f32 mapSize);

} // namespace render::terraingen
