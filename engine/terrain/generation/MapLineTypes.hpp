#pragma once

#include <cmath>

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/Hydrology.hpp"

// The data of a map line (MapLine.hpp holds the contract and the
// functions): split out so the map hydrology can carry gate stamps
// without a header cycle.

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
    // The natural lakes with water in the line's band, whole (level and
    // footprint on the line window's lattice).
    vector<Lake> basins;
    // Window nodes the continent ground does not cover (read as sea).
    u32 offContinent { 0 };
    // Slices a fine reading needed and was not given (read as continent).
    u32 missingSlices { 0 };
};

// One slice's fine ground (phase A, before any water) at the routing
// texel: its rect, both edges included. A slice's fine ground is the one
// its OWN map bakes, whoever computes it (the ring of game::bakeMap).
struct LineSlice {
    i32 tx { 0 };
    i32 tz { 0 };
    GridSpec spec;
    vector<f32> height;
};

// The cut a gate opens through the band of its line: a straight notch
// across the line, the same for the two maps the line separates (its
// place and level come from the line and from the fine ground ON the
// line, which both maps share). Inside the band nothing else may cut
// (the line lock), so the band is open exactly here.
struct GateStamp {
    f32 x { 0.0f }; // on the line, in the talweg
    f32 z { 0.0f };
    f32 dirX { 0.0f }; // unit, across the line
    f32 dirZ { 0.0f };
    f32 halfLength { 0.0f }; // of the notch, each side of the line
    f32 bed { 0.0f };        // the notch floor on its axis
    f32 bandHalf { 0.0f };   // half the notch floor's width
    // No cell loses more than this, fading at the flank slope past the
    // band (boundedCut): the notch opens a sill, it never carves the
    // wall a course runs along. 0 = no notch at all: the gate only
    // places the course (a gate near a segment's end).
    f32 maxCut { 0.0f };
    f32 surface { 0.0f };    // the water level the gate imposes
    f32 halfWidth { 0.0f };
    f32 area { 0.0f };
    u32 tier { 0 };
};

constexpr f32 kGateStampSide = 1.0f; // the notch's flank slope

// A ground under the stamp: lowered to the notch profile every carve
// uses (flanks rising past the band and past the notch's ends), the
// loss bounded by `maxCut`.
inline f32 gateStampApplied(const GateStamp& stamp, f32 x, f32 z,
                            f32 ground) {
    const f32 px = x - stamp.x;
    const f32 pz = z - stamp.z;
    const f32 t = std::abs(px * stamp.dirX + pz * stamp.dirZ);
    const f32 q = std::abs(px * stamp.dirZ - pz * stamp.dirX);
    const f32 lateral = glm::max(q - stamp.bandHalf, 0.0f) +
                        glm::max(t - stamp.halfLength, 0.0f);
    const f32 needed =
        ground - notchTarget(stamp.bed, glm::min(q, stamp.bandHalf), lateral,
                             kGateStampSide);
    return needed <= 0.0f
               ? ground
               : ground - boundedCut(needed, stamp.maxCut, lateral,
                                     kGateStampSide);
}

// How far from its gate a stamp can reach.
inline f32 gateStampReach(const GateStamp& stamp) {
    return glm::max(stamp.halfLength, stamp.bandHalf) +
           stamp.maxCut / kGateStampSide + 1.0f;
}

inline f32 gateStampsApplied(const vector<GateStamp>& stamps, f32 x, f32 z,
                             f32 ground) {
    f32 lowest = ground;
    for (const GateStamp& stamp : stamps) {
        lowest = glm::min(lowest, gateStampApplied(stamp, x, z, ground));
    }
    return lowest;
}

} // namespace render::terraingen
