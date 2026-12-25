#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/TileBake.hpp"

// The fine re-leveling of a map's hydrology (phase B of the two-phase
// map bake, TileBake.hpp): extractMapHydrology routes lakes and
// courses on the window ground, then hands the result to
// relevelMapHydrology, which REBUILDS every course profile from the
// fine pre-carve ground — the routing surface is a chain of flat
// pools at spill levels and the window overstates incised floors, so
// a clamp-only seat turned every descent into stairs with lips whose
// side-water drains away. The passes run in a fixed order (see
// MapHydrology.cpp, kRelevelPasses) and never move a point's position
// after the retrace: any post-smoothing displacement re-creates
// crenellation (measured, docs/PAYSAGE.md).

namespace render::terraingen {

// The hydrology window's ground sampler: the FINAL (phase-A) slice
// ground where a slice covers the point (the slice holding it DEEPEST
// inside wins — the outer kFineErosionHalo ring is edge-effect
// territory), blended to the stage-1 over ~192 m past the map rect so
// the flood sees no step along the coverage edge. Where a `ring` slice
// covers a point past the rect, the ground there is that slice's (the
// neighbour's own fine ground, MapLine.hpp): the two maps a line
// separates then place their water on the same ground on both sides of
// it. Pure: reads only the referenced inputs, which must outlive the
// sampler. It never reads another map's bake: a map is a function of the
// seed and the params alone, whatever was baked before it (docs/PAYSAGE.md
// §1.1).
struct MapGroundSampler {
    const TileStage1& mapS1;
    const vector<const FinalizeResult*>& groundSlices;
    f32 mapMinX; // map rect origin (world)
    f32 mapMinZ;
    f32 mapSize; // map rect side (world)
    const vector<LineSlice>* ring { nullptr };

    // The ring slice covering (x, z), or null.
    const LineSlice* ringSliceAt(f32 x, f32 z) const;

    f32 at(f32 x, f32 z) const;
};

// Activity counters of the corrective passes, logged by
// extractMapHydrology: the measure that decides which correction
// survives a routing change.
struct HydroRelevelStats {
    size_t recenterMoved { 0 }; // points shifted by the re-center
    size_t retracedRuns { 0 };  // buried runs the corridor replaced
    f64 fillShift { 0.0 };      // |profile fill - routed surface|, m
    size_t poolLakes { 0 };     // discovered pools emitted as lakes
    size_t bedLakes { 0 };      // lakes that were only a course's own bed
    size_t gorgeRuns { 0 };     // buried runs the gorge cut grounded
    f64 gorgeKm { 0.0 };        // their length, km
    f32 gorgeDeepest { 0.0f };  // the deepest burial cut, m
    size_t seated { 0 };        // points lowered onto their bed (seat pass)
    f64 seatDrop { 0.0 };       // the height they lost, m (sum)
    f32 seatDeepest { 0.0f };   // the largest single drop, m
    size_t seatHeld { 0 };      // points a downstream sill keeps > 6 m over their seat
    size_t valleyFitted { 0 };  // points whose ribbon narrowed to its valley
    f64 valleyShrink { 0.0 };   // half-width those points lost, m (sum)
    f64 valleyShift { 0.0 };    // |lateral re-seat| of the fitted points, m (sum)
    size_t valleyWidened { 0 }; // points whose ribbon grew over its wet floor
    f64 valleyGrow { 0.0 };     // half-width those points gained, m (sum)
    size_t valleyWide { 0 };    // points whose wet floor was wider than the ribbon
    size_t valleyLakeFixed { 0 }; // points held fixed under a lake level
    size_t joinedEarly { 0 };   // tributaries cut back to where they come alongside
    f64 joinedEarlyM { 0.0 };   // course length removed, m (sum)
    size_t joinPockets { 0 };   // removed runs whose floor lies under its lips
};

// True when a lake lies in the bed of one course: nine tenths of its water
// at least within the course's half-width of its axis. Such a lake is the
// course read twice — a hollow of its bed, often one cell wide. It is not
// published: the ribbon gives way to any lake on its axis, and this one
// leaves most of the channel dry.
bool lakeLiesInBed(const Lake& lake, const vector<River>& rivers);

// Runs the re-leveling passes on `out` (courses, lakes, pierceDelta
// and ground are edited in place). `hydrology` is params.hydrology
// with seaLevel resolved; `preGround` is the window ground BEFORE the
// outlet piercing (the gorge cut writes its notches relative to it);
// `lap(name)` is called once after each pass group, in order, with
// the phase names the hydrology log line carries.
HydroRelevelStats relevelMapHydrology(
    const TileBakeParams& params, const HydrologyParams& hydrology,
    const MapGroundSampler& ground, const vector<f32>& preGround,
    MapHydrology& out, const std::function<void(const char*)>& lap);

} // namespace render::terraingen
