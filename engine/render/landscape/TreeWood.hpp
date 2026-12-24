#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"

namespace render {

// The wood of a grown plant: a tree of nodes, turned into welded tapered
// tubes. A parent always comes before its children; node 0 is the root.
struct WoodNode {
    Vec3 position { 0.0f };
    i32 parent { -1 };
    Vec3 direction { 0.0f, 1.0f, 0.0f }; // from the parent, unit
    u32 childCount { 0 };
    u8 order { 0 }; // +1 for each branch that leaves its bearer
    f32 radius { 0.0f };
};

struct WoodStyle {
    f32 segment { 0.28f }; // the growth step the nodes stand apart
    i32 tubeSides { 12 };
    f32 curvePreserve { 0.0f };
    i32 curveSubdiv { 0 };
    f32 pathJitter { 0.0f };
    f32 ringIrregularity { 0.0f };
    f32 sideMinFraction { 0.5f };
    f32 flareAmount { 0.6f };
    f32 flareHeight { 1.2f };
    i32 flareLobes { 4 };
    // Wood thinner than this is left out: far, mid, near.
    f32 thinnest[3] { 0.045f, 0.025f, 0.012f };
    f32 knotsAbove { 0.0f }; // a fork thinner than this gets no knot
    f32 runScale { 1.0f }; // how long a straight run may merge (x 1.1 m)
    Vec3 colour { 0.085f, 0.048f, 0.026f };
};

// `detail`: 0 far, 1 mid, 2 near, 3 the camera's own chunk. The same nodes
// at every level: the silhouettes agree.
void appendWood(MeshData& mesh, const vector<WoodNode>& nodes, u32 detail,
                const WoodStyle& style, u32 seed);

} // namespace render
