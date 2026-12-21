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
// `layers` are two DungeonLayers (the piece's stone and what it is patched
// with); `seed` varies the wear.
struct KitLook {
    Vec2 layers { 19.0f, 16.0f };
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
// A block the rock itself shed (engine/rock).
render::MeshData boulderMesh(f32 radius, const KitLook& look);

// A barrel vault over a passage `width` wide and `height` to the crown,
// `depth` long: it springs from the walls, nothing of it in the way.
render::MeshData vaultMesh(f32 width, f32 height, f32 depth, const KitLook& look);
// A length of narrow track along z: iron rails on sleepers of the look's
// layers.
render::MeshData railsMesh(f32 length, const KitLook& look);
// A mine cart: plank body in the look's layers, iron wheels.
render::MeshData cartMesh(const KitLook& look);
// Small things left or grown, a few to a piece; `seed` picks which.
render::MeshData urnMesh(const KitLook& look);
render::MeshData bonesMesh(const KitLook& look);
render::MeshData mushroomsMesh(const KitLook& look);
// Hangs DOWN from its origin (stood on a roof, not a floor).
render::MeshData iciclesMesh(const KitLook& look);
// The drums of a column where they fell, and its capital.
render::MeshData drumsMesh(f32 radius, const KitLook& look);

// The leaf that closes a doorway `width` x `height` clear, at its measure:
// boards strapped with iron, a grille of iron bars, or a slab of stone
// stood across it. `arch`: its head follows the round of an arch of that
// opening. Origin at its foot, +z the way it faces.
enum class DoorStyle : u8 { Planks, Grille, Slab, Count };
struct DoorParams {
    DoorStyle style { DoorStyle::Planks };
    f32 width { 1.7f };
    f32 height { 2.4f };
    bool arch { false };
    Vec2 layers { 21.0f, 22.0f };
};
render::MeshData doorMesh(const DoorParams& params, u32 seed);

// What stands on the ground OUTSIDE over the way in: the doorway and
// what it leads under. Origin at the door's foot, +z out of the dungeon;
// sunk below y = 0 so that sloping ground still meets it.
struct EntranceParams {
    bool arch { false };       // an arch, else a lintel on jambs
    f32 width { 1.7f };        // the doorway, clear
    f32 height { 2.4f };
    f32 mound { 4.5f };        // radius of what it leads under; 0: nothing
    bool rock { true };        // a block of rock, else a round heap
    Vec2 frameLayers { 18.0f, 15.0f };
    Vec2 moundLayers { 0.0f, 15.0f };
    // The leaf in the doorway, here and at the foot of the way out inside.
    DoorStyle door { DoorStyle::Planks };
    Vec2 doorLayers { 21.0f, 22.0f };

    DoorParams doorParams() const {
        return { door, width, height, arch, doorLayers };
    }
};
render::MeshData entranceMesh(const EntranceParams& params, u32 seed);

// Stands the kit of `params.kit` in the baked dungeon: pieces into
// result.pieces, one Piece anchor per standing.
void placeKit(DungeonBakeResult& result, const DungeonParams& params,
              const class DensityField& field, core::Rng& rng);

} // namespace dungeon
