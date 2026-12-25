#pragma once

#include <functional>

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"

// The MASONED CLIFF (docs/PAYSAGE.md): a steep face of the ground rebuilt
// as fitted blocks of rock. Space is cut into broad PILLARS by joints that
// run the height of the rock, and each pillar into a few tall blocks by
// the bedding planes — at a different height from one pillar to the next,
// so no ledge runs the length of the cliff. What one pillar holds is a
// BUTTRESS: its blocks stand the same distance off the ground, turned the
// same way, so the cliff reads as a few large masses with gullies between
// them. A cell is split only where the ground bends too much for one
// front, and the pieces stay in the buttress's surface: joints, not steps.
// Every cell the steep ground runs through becomes one block: a convex
// solid whose front follows the ground there, standing a little proud of
// it — by more or less from block to block, which gives the steps and the
// ledges. The blocks leave no gap: the ground behind them is covered.
// Where the ground is gentle there is no block, so ramps and passes stay
// bare. On a hillside short of a wall the rock comes out in CRAGS, patches of
// blocks with the bare slope between them.
// Pure and deterministic; headless.
//
// Local frame, as a rock's (Rock.hpp): x along the STRIKE, the beds dip
// down toward +z, y up. The ground is given in that frame.

namespace rock {

// How a block breaks up for the eye near it (CliffForm::fractured): tall
// scales about `width` across, parted by joints that run up the face, set
// back by up to `depth`, all in metres. The beds, about `bed` thick, show in
// few of them: courses that ran on would read as masonry.
struct CliffFracture {
    f32 bed { 2.6f };
    f32 width { 4.6f };
    f32 depth { 1.2f }; // 0 = the blocks stay whole
    f32 massive { 0.4f }; // the share of the rock that hardly broke
    f32 turn { 0.1f }; // a stone's face turned off its bed's, rise over run
    f32 bevel { 0.09f };

    bool operator==(const CliffFracture&) const = default;
};

struct CliffParams {
    u32 seed { 1 };
    // The rectangle of ground rebuilt, half extents round the origin, m.
    f32 halfAlong { 45.0f };  // along x
    f32 halfAcross { 32.0f }; // along z
    // The world height of the local origin: what must not change from
    // one bake to the next (the ledges' heights) is counted from the
    // world's zero.
    f32 baseHeight { 0.0f };
    f32 dipDeg { 4.0f };
    // The largest cell: a pillar this wide (`blockLength`), cut into
    // blocks this tall (`bedThickness`). A cell splits up to `levels`
    // times, each time with `splitChance` — or because the ground bends
    // too much inside it for one flat front. A split always cuts the
    // width; it cuts the height with `bedSplitChance` only.
    f32 bedThickness { 55.0f };
    f32 blockLength { 68.0f };
    i32 levels { 2 };
    f32 splitChance { 0.0f };
    f32 bedSplitChance { 0.3f };
    // Blocks only where the ground is steeper than this (1 - normal.y).
    f32 slopeMin { 0.357f };
    // What a steep piece of ground is part of is read at large
    // (CliffGround::broad), for a hillside is often made of steps: masoned
    // one by one they are shelves, not a cliff.
    // A WALL is steeper than `wallSlope` over some 25 m. It is masoned all
    // over, and a pillar of it goes up in one piece as far as
    // `wallThickness`, not `bedThickness`: a wall is read by what runs up it.
    f32 wallSlope { 0.42f };
    f32 wallThickness { 120.0f };
    // A HILLSIDE is steeper than `hillSlope` over some 90 m without being a
    // wall. Its rock comes out in CRAGS: patches about `cragSize` metres
    // across, on `cragShare` of it, whose blocks stand on all that is
    // steeper than `cragFloor` and so bridge its steps; between them it is
    // bare (1 = no bare slope anywhere).
    // What is neither, a scarp in gentle country, is masoned from `slopeMin`.
    f32 hillSlope { 0.19f };
    f32 cragFloor { 0.2f };
    f32 cragSize { 100.0f };
    f32 cragShare { 0.45f };
    // How far a buttress stands off the ground, m: one value in this
    // range for each. It is also how deep the gullies between two run.
    f32 reliefMin { 3.5f };
    f32 reliefMax { 10.0f };
    // A block wider than `ribWidth` metres is parted into RIBS about that
    // wide, from top to bottom: each stands back by its own share, `ribDepth`
    // at most, of the block's stand-off, faces a little its own way and ends
    // at its own height (0 = whole fronts).
    f32 ribWidth { 11.0f };
    f32 ribDepth { 0.65f };
    // The most of its stand-off a buttress loses from one bed to the
    // next: the ledges that run across it (0 = none).
    f32 bedStep { 0.3f };
    // How far a front is stood upright whatever the ground's slope: 0 =
    // it leans as the ground does, 1 = a vertical wall. The more upright, the
    // deeper the flat top each block carries: a slope of them is paved.
    f32 upright { 0.35f };
    // The same on ground steeper than `wallSlope`, where a front that
    // leans with its ground keeps a buttress's blocks in one surface.
    f32 wallUpright { 0.15f };
    f32 facetTiltDeg { 7.0f }; // a front's turn off the ground's own facing
    // A front is folded into this many more facets, each turned by up
    // to `facetBendDeg` off the last: a face that bows instead of one
    // flat plane. A fold never cuts deeper than the block's relief.
    i32 frontFacets { 3 };
    f32 facetBendDeg { 14.0f };
    // The edges that run up a pillar are rounded by a narrow face this
    // far inside the edge, m (0 = sharp).
    f32 bevel { 0.25f };
    // The crown: the edge round a block's top is rounded this far
    // inside, m, so what lies on the top runs over the shoulder instead
    // of stopping on a line (0 = sharp).
    f32 crownBevel { 0.6f };
    // How far the weather has worn the shoulder of each rib, where its front
    // meets its top: rounded in a few facets, each rib by its own amount and
    // its own way round, so no crest runs straight along a cliff (0 = as the
    // blocks were cut, 1 = the most).
    f32 crownWear { 0.6f };
    // The pillar's section: the chance each front edge is cut off from
    // top to bottom, leaving a five- or six-sided column, and the most
    // of the width one cut takes.
    f32 edgeCutChance { 0.75f };
    f32 edgeCutShare { 0.3f };
    // The most a block's top is lowered under its cell's, m: pillars of
    // uneven height.
    f32 topDrop { 6.0f };
    // Weathering: this many corners struck off each block's front, each
    // to this share of the block's size.
    i32 wearCuts { 1 };
    f32 wear { 0.12f };
    CliffFracture fracture;
    f32 sampleStep { 1.5f }; // the ground is read every so many metres

    bool operator==(const CliffParams&) const = default;
};

// The ground, over the local (x, z). Only `height` is required.
struct CliffGround {
    std::function<f32(f32 x, f32 z)> height;
    // The ground's unit normal; without it, read off the heights.
    std::function<Vec3(f32 x, f32 z)> normal;
    // False where the ground is not this bake's to rebuild (another
    // piece of the world does it): not read at all.
    std::function<bool(f32 x, f32 z)> covers;
    // How steep the ground is at large (1 - normal.y): x over some 25 m, y
    // over some 90 m. Without it, read off the heights.
    std::function<Vec2(f32 x, f32 z)> broad;
    // The crags' field at a point, 0..1 evenly spread: the rock comes out
    // where it is under a share. Of the world, so a crag runs on from one
    // bake to the next; without it, one of the bake's own.
    std::function<f32(f32 x, f32 z)> crag;
    // True where no block may stand however steep the ground (a path,
    // water): read, but as gentle ground.
    std::function<bool(f32 x, f32 z)> bare;
    // True on the way itself — the heart of the bare ground, without
    // the margin a block's front keeps off it; read even where `covers`
    // is false. A finished block that stands over it is cut open there,
    // a trench along the way with rock left either side and under it.
    // Without it no block is cut.
    std::function<bool(f32 x, f32 z)> core;
};

// A lighter FORM of the same blocks, for a distance. A block is carved
// once; a form carves it again by the same cuts, less those too shallow to
// be seen from there. So every form stands in the same place, and no
// surface of it lies further than `leastCut` outside the full blocks.
struct CliffForm {
    bool bevels { false };
    f32 leastCut { 0.0f }; // m: a cut that would take less is left out
    // Only the faces that can be seen from afar are kept: neither one
    // that lies wholly this deep in the ground (m), nor one inside
    // another block, nor an underside. 0 = every face.
    f32 buried { 0.0f };
    // Broken up into stones (CliffFracture), none outside the block; the
    // bevels are then the stones'.
    bool fractured { false };
    // Of these only the tall scales, not what each breaks into: the same
    // rock seen from further off.
    bool scalesOnly { false };
};

// The blocks as they were carved, kept to make another form of them later
// (cliffForm) without reading the ground again. Immutable: any thread.
struct CliffMasonry;

struct CliffMesh {
    // Vertex colour is a near-white tint per block and the uv is zero:
    // the caller stamps its own material flags. Open where the blocks
    // sink into the ground.
    render::MeshData mesh;
    vector<render::MeshData> forms; // one per CliffForm asked for
    u32 blocks { 0 };
    // Each block's size, m: across its face, up it, and how steep the
    // ground it stands on is (1 - normal.y). For the bench and the tests.
    vector<Vec3> sizes;
    sptr<const CliffMasonry> masonry; // null = no block
};

CliffMesh bakeCliff(const CliffParams& params, const CliffGround& ground,
                    const vector<CliffForm>& forms = {});

// One more form of blocks already carved, the same as bakeCliff would have
// made. `height` is the ground they were carved on.
render::MeshData cliffForm(const CliffMasonry& masonry, const CliffForm& form,
                           const std::function<f32(f32 x, f32 z)>& height);

} // namespace rock
