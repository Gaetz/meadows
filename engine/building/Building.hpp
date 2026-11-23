#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"

// The BUILDING generator (docs/BATI.md): a house is built square from its
// parameters, then AGED — a layer of slow position fields bends everything
// that was straight (a roof sagging between its gables, walls bellying
// out, openings gone askew), so nothing reads as new. Pure and
// deterministic: the same parameters give the same bytes. Headless — it
// knows meshes as plain CPU data, never a renderer.
//
// Local frame: x runs along the ridge, z across the house, y up; the
// origin sits on the ground at the middle of the footprint and the door
// opens on the -z façade.

namespace building {

struct BuildingParams {
    u32 seed { 1 };
    f32 length { 7.5f };        // m along the ridge, wall axis to wall axis
    f32 depth { 5.2f };         // m across, wall axis to wall axis
    f32 wallHeight { 2.6f };    // m, ground to eave
    f32 wallThickness { 0.55f };
    f32 roofPitchDeg { 47.0f };
    f32 roofOverhang { 0.5f };  // m beyond the walls, eaves and gables
    // 0 = built yesterday and square, 1 = centuries of settling. Scales
    // every deformation of the ageing layer.
    f32 age { 0.6f };
};

// Where things attach, in the building's local frame.
struct Anchor {
    enum class Kind : u8 { Door, Window, Hearth };
    Kind kind { Kind::Door };
    Vec3 position { 0.0f }; // a door: on the ground, just outside it
    f32 yaw { 0.0f };       // radians about +y, facing out of the wall
};

// One building, merged by material so it costs a handful of draws.
struct BuildingBake {
    render::MeshData walls;  // masonry: walls, gables, chimney
    render::MeshData roof;
    render::MeshData timber; // lintels, rafters, door, window frames
    vector<Anchor> anchors;
    Vec3 boundsMin { 0.0f };
    Vec3 boundsMax { 0.0f };
};

BuildingBake bakeBuilding(const BuildingParams& params);

} // namespace building
