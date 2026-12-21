#pragma once

#include <glm/glm.hpp>

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"
#include "engine/dungeon/MeshExtract.hpp"

// The BUILT backend of stage D4 (docs/DUNGEON-GEN.md §8): the same density
// field as the rock, read as masonry. Where surface nets follow the
// isosurface — right for rock, mush on a wall — this samples the field on a
// lattice of cells and raises a flat face wherever air meets solid: walls
// plumb, floors level, corners square. A sloped floor comes out as a flight
// of steps one cell high.
//
// The seam contract is surface nets': the lattice is GLOBAL, a face belongs
// to the chunk holding the centre of the AIR cell it bounds, so two chunks
// never emit the same face and the masonry runs unbroken across them.

namespace dungeon {

struct BlockParams {
    // The lattice. Height finer than width: a step is one cell high, and a
    // walker takes steps, not ledges.
    f32 cellXZ { 0.5f };
    f32 cellY { 0.25f };
    // How far a corner is pushed off its lattice point, m: nothing built
    // long ago is true. A function of position alone, so every face
    // sharing a corner moves it the same way and the mesh stays closed.
    f32 wear { 0.05f };
    u32 seed { 1337 };
    // Material layers by what a face is (two DungeonLayers in the uv: the
    // face's own and its patch).
    Vec2 wallLayers { 16.0f, 18.0f };
    Vec2 footLayers { 18.0f, 16.0f }; // the lowest meter of a wall
    Vec2 floorLayers { 17.0f, 6.0f };
    Vec2 ceilingLayers { 16.0f, 18.0f };
};

// The faces of the field's air inside [chunkMin, chunkMax). Vertices in
// WORLD coordinates, normals toward the air; colour.r is left at 1 for the
// shading stage, g and b carry where patches gather and how damp it is.
render::MeshData extractBlockMesh(const DensityFn& density,
                                  const Vec3& chunkMin, const Vec3& chunkMax,
                                  const BlockParams& params);

} // namespace dungeon
