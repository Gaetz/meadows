#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Rng.hpp"
#include "engine/dungeon/DensityField.hpp"
#include "engine/dungeon/DungeonBake.hpp"

// The stages bakeDungeon chains, one file each. Internal to the dungeon
// library: callers go through bakeDungeon.

namespace dungeon {

// What the rock wears, per vertex (engine/dungeon/DungeonLayers.hpp): its
// two material layers in the uv — floor or wall by the normal — and in the
// colour its occlusion (probed in the field itself, never rays against
// triangles), where the patches gather, how damp it is (wetter down at the
// water of a flooded void).
void shadeMesh(render::MeshData& mesh, const DensityField& field,
               const SpaceGraph& space, const ShadeParams& shade, u32 seed);

// Walkability as a GENERATION INVARIANT, checked on the baked nav grid
// before the expensive mesh pass:
//   - every station is reachable from the entrance, falls allowed;
//   - every link is walkable along its OWN line (a detour elsewhere does
//     not excuse a blocked tunnel or a broken bridge), both ways unless it
//     is a one-way;
//   - wherever the player can end up, falls included, a way back to the
//     entrance exists.
// A failing embedding is re-rolled.
bool navValidates(const SpaceGraph& space, const NavGrid& grid,
                  const Vec3& entrancePos);

// How many of the layout's sight lines are clear: a straight line of air
// from the eye to the thing shown.
u32 clearSights(const SpaceGraph& space, const DensityField& field);

// The mission semantics made concrete: barriers and levers, the prize,
// resources, hostiles by intensity, set pieces, patrol points, water. Every
// anchor stands on a floor the nav grid baked.
void populateAnchors(DungeonBakeResult& result, const DungeonParams& params,
                     core::Rng& rng, const DensityField& field);

// Torch anchors on the walls of lit tunnels and at the mouth of every
// station that opens on a void.
void placeTorches(DungeonBakeResult& result, const DungeonParams& params,
                  const DensityField& field);

} // namespace dungeon
