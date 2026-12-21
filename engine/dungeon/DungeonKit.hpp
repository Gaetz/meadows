#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Rng.hpp"
#include "engine/dungeon/DungeonBake.hpp"

// The dungeon KIT (docs/DUNGEON-GEN.md §8): what was built or left in a
// place, as pieces the bake makes to measure and stands in it — an arch at
// the width of its tunnel, a column at the height of its room — whether the
// place was dug by water or by masons. Every piece is a mesh of its own, so
// each one placed is an ordinary reference the level editor moves, turns or
// removes.
//
// Local frame of a piece: origin on the floor, y up, +z the way it faces
// (an arch is walked through along z; a wall piece backs onto -z).

namespace dungeon {

// One mesh builder each. Sizes are the caller's: the kit fits the place.
// `layers` are two material layers of the building library (the piece's
// stone and what it is patched with); `seed` varies the wear.
struct KitLook {
    Vec2 layers { 3.0f, 0.0f };
    u32 seed { 1 };
};

// A round arch on its jambs: clear opening `width` x `height` to the
// crown, `depth` along the passage.
render::MeshData archMesh(f32 width, f32 height, f32 depth, const KitLook& look);
// Two jambs and a lintel slab: the doorway of whoever had no arch.
render::MeshData lintelMesh(f32 width, f32 height, f32 depth,
                            const KitLook& look);
// A column: base, eight-sided shaft, capital, `height` floor to roof.
render::MeshData columnMesh(f32 height, f32 radius, const KitLook& look);
// A rough pier of stacked blocks.
render::MeshData pierMesh(f32 height, f32 width, const KitLook& look);
// A length of low dry-stone wall, `length` along x.
render::MeshData parapetMesh(f32 length, const KitLook& look);
render::MeshData sarcophagusMesh(const KitLook& look);
render::MeshData altarMesh(const KitLook& look);
// Fallen masonry: a few blocks where they came to rest.
render::MeshData rubbleMesh(const KitLook& look);
// A block the rock itself shed (engine/rock), wearing dungeon layers
// `layers` instead: it belongs to the cave's own rock.
render::MeshData boulderMesh(f32 radius, const KitLook& look);

// Stands the kit of `params.kit` in the baked dungeon: pieces into
// result.pieces, one Piece anchor per standing.
void placeKit(DungeonBakeResult& result, const DungeonParams& params,
              const class DensityField& field, core::Rng& rng);

} // namespace dungeon
