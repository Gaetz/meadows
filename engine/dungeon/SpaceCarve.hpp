#pragma once

#include "engine/core/Defines.hpp"
#include "engine/dungeon/CarvePlan.hpp"
#include "engine/dungeon/SpaceGraph.hpp"

// The space graph turned into geometry (docs/DUNGEON-GEN.md §8): every
// station, void, tunnel and bridge as shapes of a CarvePlan. The one place
// that knows how a graph element is dug — the field, the mesh and the nav
// only ever see the plan.

namespace dungeon {

struct CarveParams {
    u32 seed { 1337 };
    f32 tunnelRadius { 2.2f };
    f32 roomHeight { 7.5f };      // vertical diameter of a station's pocket
    f32 noiseAmplitude { 0.9f };  // meters of wall wobble, stations and tunnels
    f32 noiseWavelength { 7.0f }; // meters per noise cell
    // Lateral midpoint offset per tunnel hop: straight lattice tunnels read
    // man-made, a bent midpoint reads dug. Keep under the tunnel radius so
    // the nominal centerline stays inside the air.
    f32 corridorWobble { 2.0f };
    f32 voidNoise { 2.2f };   // meters of wall wobble on a void
    f32 bridgeRadius { 2.0f }; // half-width of a bridge deck, about
    i32 chamberPillars { 3 };  // rock columns tried per chamber
    // Concretions, 0..1: stalagmites on the floors of stations, stalactites
    // under their roofs and under the roofs of the voids. 0 = bare rock.
    f32 concretions { 0.0f };
    // BUILT: the place was made, not worn. Stations are square rooms,
    // level tunnels square corridors of corridorWidth x corridorHeight, a
    // chamber's columns stand in ranks; nothing is noised. Set the noise
    // amplitudes and the tunnel bends to zero with it.
    bool built { false };
    f32 corridorWidth { 2.6f };
    f32 corridorHeight { 3.0f };
    // Benches of rock stepping up one wall of a chamber: what an
    // extraction chamber leaves. 0 = none.
    i32 chamberBenches { 0 };
};

// Deterministic for (graph, params).
CarvePlan buildCarvePlan(const SpaceGraph& graph, const CarveParams& params);

} // namespace dungeon
