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
// A building is one MAIN body and whatever was built onto it since — a
// lower extension in line with it, a wing at right angles (an L, a T), a
// lean-to against a wall: several rooms of different sizes, each under
// its own roof, never a single box.
//
// Local frame: x runs along the main body's ridge, z across it, y up;
// the origin sits on the ground at the middle of the main body and its
// door opens on the -z façade.

namespace building {

struct BuildingParams {
    u32 seed { 1 };
    // The main body.
    f32 length { 7.5f };        // m along the ridge, wall axis to wall axis
    f32 depth { 5.2f };         // m across, wall axis to wall axis
    f32 wallHeight { 2.6f };    // m, ground to eave
    f32 wallThickness { 0.55f };
    f32 roofPitchDeg { 47.0f };
    f32 roofOverhang { 0.5f };  // m beyond the walls, eaves and gables
    // The plinth every volume stands on: a course of stone wider than
    // the wall, this high above the ground (each volume draws its own
    // around it), carried `foundationDepth` below it so a house set on a
    // slope shows its footing instead of a gap.
    f32 plinthHeight { 0.42f };
    f32 foundationDepth { 1.2f };
    // 0 = built yesterday and square, 1 = centuries of settling. Scales
    // every deformation of the ageing layer.
    f32 age { 0.6f };
    // 0 = whole, 1 = a trace of footings. In between, in this order: the
    // roof is holed, then gone to its rafters, the gables crumble, the
    // walls come down by courses, rubble gathers at their feet. Never
    // undone by more ruin: what fell at one value is down at every
    // higher one.
    f32 ruin { 0.0f };
    // Volumes built onto the main body: 0..3, or -1 to let the seed
    // draw how many and which.
    i32 wings { -1 };
    // Storeys of the main body: 1 to 3, or -1 to let the seed draw. Each
    // upper storey is lighter than the stone ground floor, jettied over
    // the façade and never quite in line with what carries it; the top
    // one of three is of wood.
    i32 storeys { -1 };
    // What the first upper storey's walls are: 0 a timber frame with
    // its infill, 1 boards, 2 a lime render — or -1 to let the seed draw.
    i32 upperWalls { -1 };
    // The wooden part under the roof: the height of its walls, m. It
    // stands on a floor of its own over whatever is below (a loft over
    // a house, a hayloft over a byre — raise it and the building is a
    // barn). 0 = none, below 0 = by the seed. With three storeys the
    // top one IS that wooden part, and this sets its height.
    f32 loftHeight { -1.0f };
    // The attic: gables boarded with wood above the eave, whatever the
    // walls under them are (1), not (0), or by the seed (-1).
    i32 woodenGables { -1 };
    // The longest edge of the fabric (walls, roof slopes, beams). The
    // bends of the ageing layer need a few cuts and no more: the
    // triangles go to the dressings, not to the flat of a wall.
    f32 meshStep { 3.0f };
    // Dressed stone where a mason puts it: quoins at the corners, jambs
    // and a sill around the openings.
    bool dressings { true };
};

// Where things attach, in the building's local frame.
struct Anchor {
    enum class Kind : u8 { Door, Window, Hearth };
    Kind kind { Kind::Door };
    Vec3 position { 0.0f }; // a door: on the ground, just outside it
    f32 yaw { 0.0f };       // radians about +y, facing out of the wall
};

// One room: the floor a volume encloses, inside its walls.
struct Room {
    u32 storey { 0 };     // 0 = on the ground
    Vec3 centre { 0.0f }; // on its floor
    f32 halfX { 0.0f };
    f32 halfZ { 0.0f };
    f32 height { 0.0f };  // to the eave
};

// One building, merged by material so it costs a handful of draws.
struct BuildingBake {
    render::MeshData walls;  // masonry: walls, gables, chimney, rubble
    render::MeshData roof;   // empty once the ruin has taken it
    render::MeshData timber; // lintels, rafters, door, window frames
    vector<Anchor> anchors;
    vector<Room> rooms; // the main body first
    Vec3 boundsMin { 0.0f };
    Vec3 boundsMax { 0.0f };
};

BuildingBake bakeBuilding(const BuildingParams& params);

} // namespace building
