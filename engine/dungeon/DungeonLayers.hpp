#pragma once

#include "engine/core/Defines.hpp"

namespace dungeon {

// The layers of the dungeon material arrays, in the order of
// game/data/base/dungeons/materials.toml (the cook manifest). A rock vertex
// carries two of them in its uv — the surface's own material and the one it
// is patched with — and three baked channels in its colour (occlusion,
// where the patches gather, how damp): the building shader's vertex
// contract, on another set of arrays.
enum DungeonLayer : u32 {
    Layer_RockFace = 0,
    Layer_RockFractured,
    Layer_RockDark,
    Layer_RockDarkRough,
    Layer_Rubble,
    Layer_Gravel,
    Layer_Earth,
    Layer_EarthStony,
    Layer_Mud,
    Layer_SnowPacked,
    Layer_SnowCrust,
    Layer_Ice,
    Layer_Calcite,
    Layer_OreRock,
    Layer_Boulders,
    Layer_Moss, // the shader's damp deposit: keeps index 15
    // What was built or left: the kit's and the masonry's.
    Layer_Brick,
    Layer_Flagstone,
    Layer_Megalith,
    Layer_Sandstone,
    Layer_Iron,
    Layer_Planks,    // sawn, put up not long ago
    Layer_TimberOld, // rough, generations old
    Layer_Roots,
    Layer_Count,
};

// Which layers the rock of one dungeon wears.
struct ShadeParams {
    u32 wall { Layer_RockFace };
    u32 wallPatch { Layer_RockFractured };
    u32 floor { Layer_Rubble };
    u32 floorPatch { Layer_Gravel };
    f32 damp { 0.5f }; // 0..1, how wet the place is away from any water
};

} // namespace dungeon
