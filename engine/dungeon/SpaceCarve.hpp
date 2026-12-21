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
};

// Deterministic for (graph, params).
CarvePlan buildCarvePlan(const SpaceGraph& graph, const CarveParams& params);

} // namespace dungeon
