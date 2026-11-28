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
    f32 wallHeight { 2.8f };    // m, ground to eave
    f32 wallThickness { 0.55f };
    f32 roofPitchDeg { 47.0f };
    // m beyond the walls, eaves and gables. Below 0 the roof sits BACK on
    // its walls and leaves their tops bare: a ledge all round.
    f32 roofOverhang { 0.5f };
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
    // What the ground floor's walls are: 0 masonry (the seed draws
    // which), 1 a timber frame with its infill, 2 boards, 3 bare stone,
    // 4 rendered. Wooden walls are thin, carry no dressed stone and shed
    // no rubble.
    i32 groundWalls { 0 };
    // The roof's cover: 0 tiles, 1 slates, 2 thatch, 3 boards — or -1 to
    // let the seed draw. 4 = stone, the walls carried on over the room.
    i32 roofCover { -1 };
    bool chimney { true };
    // The share of the windows the plan would cut that are cut at all: a
    // barn has few, a hut one.
    f32 windows { 1.0f };
    // The share of the main body's length, from the end away from the
    // chimney, that is a BARN: no window there, a cart door on the
    // façade. 0 = a dwelling throughout, 1 = a barn and nothing else;
    // between the two, a farm with its house and its barn under one roof.
    f32 barnShare { 0.0f };
    f32 cartDoorWidth { 2.6f };
    f32 cartDoorHeight { 2.8f }; // never higher than the wall allows
    // A yard in front of the façade, enclosed by a low dry-stone wall
    // with a gateway: how far it reaches, m (0 = none).
    f32 yardDepth { 0.0f };
    // The roof's two ends, the -x one then the +x (chimney) one: 0 = a
    // gable, 1 = hipped from the eave, between the two a half-hip — the
    // share of the gable's height the hip takes.
    f32 hipStart { 0.0f };
    f32 hipEnd { 0.0f };
    // The plan's corners, rounded to this radius, m (0 = square). As much
    // as half the depth gives a house with apse ends; on a square plan, a
    // round house. A rounded house is hipped at both ends and has one
    // storey.
    f32 cornerRadius { 0.0f };
    // The profile of the roof's slopes, as a share of its rise: above 0
    // they swell into a dome, below 0 they hollow.
    f32 roofBulge { 0.0f };
    // The eave lifts in a wave over every window of the long walls, the
    // windows standing up into it.
    bool eyebrows { false };
    // The back slope runs on down over a low aisle, far below the front
    // eave. One storey, gabled ends.
    bool catslide { false };
    // 2 to 5: the building is that many narrow cells side by side, each
    // under its own roof, its gable to the front. `length` is then the
    // width of the whole row and `depth` how far back a cell runs.
    i32 gableRow { 0 };
};

// A TYPE of building (a stone house, a hut, a farm, a barn): the ranges a
// seed draws one building's parameters from. Plain data — the reflected,
// moddable record is data::BuildingTypeForm, mapped onto this by
// world::toBuildingType.
struct BuildingType {
    f32 lengthMin { 6.5f }, lengthMax { 9.0f };
    f32 depthMin { 4.8f }, depthMax { 5.6f };
    f32 wallHeightMin { 2.7f }, wallHeightMax { 3.0f };
    f32 wallThickness { 0.55f };
    f32 roofPitchMin { 44.0f }, roofPitchMax { 50.0f };
    f32 roofOverhang { 0.5f };
    f32 plinthHeight { 0.42f };
    // Each storey over the first is added with this chance, up to the max.
    i32 storeysMax { 1 };
    f32 storeyChance { 0.0f };
    i32 wingsMax { 2 }; // volumes built on: 0..wingsMax, by the seed
    i32 groundWalls { 0 };
    i32 upperWalls { -1 };
    i32 woodenGables { -1 };
    i32 roofCover { -1 };
    bool chimney { true };
    bool dressings { true };
    f32 windows { 1.0f };
    f32 loftChance { 0.0f };
    f32 loftHeightMin { 0.6f }, loftHeightMax { 2.4f };
    f32 barnShareMin { 0.0f }, barnShareMax { 0.0f };
    f32 cartDoorWidth { 2.6f };
    f32 cartDoorHeight { 2.8f };
    f32 yardChance { 0.0f };
    f32 yardDepthMin { 5.0f }, yardDepthMax { 8.0f };
    // Each end of the roof is hipped by this share with hipChance.
    f32 hipStart { 0.0f }, hipEnd { 0.0f };
    f32 hipChance { 1.0f };
    f32 cornerRadiusMin { 0.0f }, cornerRadiusMax { 0.0f };
    f32 roofBulgeMin { 0.0f }, roofBulgeMax { 0.0f };
    bool eyebrows { false };
    f32 catslideChance { 0.0f };
    i32 gableRowMin { 0 }, gableRowMax { 0 };
    // Its place in a village: 0 a dwelling, 1 a farm, 2 an outbuilding —
    // and how often a village picks it among the kinds of its role.
    i32 role { 0 };
    f32 frequency { 1.0f };
};

// One building of a type: every draw comes from the seed, so the same
// type and seed always give the same building.
BuildingParams paramsFor(const BuildingType& type, u32 seed, f32 age,
                         f32 ruin);

// The ground one building of a type covers, everything built onto it and
// its yard included: its x extent, then m from its origin to the front
// of the lot (-z) and to its back.
struct LotExtent {
    f32 minX { 0.0f };
    f32 maxX { 0.0f };
    f32 front { 0.0f };
    f32 back { 0.0f };
};
LotExtent lotExtentOf(const BuildingType& type, u32 seed);

// Where things attach, in the building's local frame.
struct Anchor {
    enum class Kind : u8 { Door, Window, Hearth };
    Kind kind { Kind::Door };
    Vec3 position { 0.0f }; // a door: on the ground, just outside it
    f32 yaw { 0.0f };       // radians about +y, facing out of the wall
    f32 height { 0.0f };    // a door: what it clears, threshold to head
    f32 thickness { 0.0f }; // a door: the wall it goes through
};

// One room: the floor a volume encloses, inside its walls.
struct Room {
    u32 storey { 0 };     // 0 = on the ground
    Vec3 centre { 0.0f }; // on its floor
    f32 halfX { 0.0f };
    f32 halfZ { 0.0f };
    f32 height { 0.0f };  // to the eave
    f32 cornerRadius { 0.0f }; // of its plan: 0 = square corners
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

// The whole building as ONE mesh (its parts share a vertex format and a
// shader): what a placed building draws and collides with.
render::MeshData mergedMesh(const BuildingBake& bake);

// What a building lacks to be stood in as a place of its own, the same
// mesh seen from inside: a floor over every room on the ground, and the
// underside of its roof (a roof is drawn from above only). Same vertex
// format and shader as the building, solid like it.
render::MeshData interiorFit(const BuildingBake& bake);

} // namespace building
