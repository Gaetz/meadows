#pragma once

#include "engine/core/Defines.hpp"

namespace building {

// The layers of the building material arrays, in the order of
// game/data/base/buildings/materials.toml (the cook manifest) — mirrored
// by shaders/building_layers.glsl. A generated vertex carries two of
// them in its uv: the surface's own material and the one it is patched
// with (shaders/building.frag).
enum BuildingLayer : u32 {
    Layer_WallRubble = 0,
    Layer_WallRough,
    Layer_WallMossy,
    Layer_WallBlocks,
    Layer_Plaster,
    Layer_PlasterWorn,
    Layer_RoofTiles,
    Layer_RoofTilesMossy,
    Layer_RoofTilesNew,
    Layer_RoofSlates,
    Layer_RoofThatch,
    Layer_PlanksDark,
    Layer_Planks,
    Layer_PlanksPatch,
    Layer_Timber,
    Layer_Moss,
    Layer_Count,
};

// A vertex whose first layer is this draws as dark glass, no texture.
inline constexpr f32 kGlassLayer = -1.0f;

} // namespace building
