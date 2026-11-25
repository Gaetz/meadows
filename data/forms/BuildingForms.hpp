#pragma once

#include "data/forms/Form.hpp"

// Building TYPES (docs/BATI.md): one record per kind of building the
// generator can draw — a stone house, a hut, a farm, a barn. A type holds
// the RANGES one building's parameters are drawn from by its seed; it
// mirrors building::BuildingType (world::toBuildingType maps it). Mods add
// types or retune these like any other record.

namespace data {

class FormTypeRegistry;

struct BuildingTypeForm : Form {
    // The main body, m: wall axis to wall axis, ground to eave.
    f32 lengthMin { 6.5f };
    f32 lengthMax { 9.0f };
    f32 depthMin { 4.8f };
    f32 depthMax { 5.6f };
    f32 wallHeightMin { 2.5f };
    f32 wallHeightMax { 2.8f };
    f32 wallThickness { 0.55f };
    f32 roofPitchMin { 44.0f }; // degrees
    f32 roofPitchMax { 50.0f };
    f32 roofOverhang { 0.5f };
    f32 plinthHeight { 0.42f };
    // Each storey over the first is added with storeyChance, up to
    // storeysMax; 0..wingsMax volumes are built on.
    i32 storeysMax { 1 };
    f32 storeyChance { 0.0f };
    i32 wingsMax { 2 };
    // Ground walls: 0 masonry, 1 timber frame, 2 boards, 3 bare
    // stone, 4 rendered. First upper
    // storey: -1 by the seed, 0 frame, 1 boards, 2 lime render. Gables
    // boarded: -1 by the seed, 0 no, 1 yes. Roof: -1 by the seed, 0 tiles,
    // 1 slates, 2 thatch, 3 boards, 4 stone.
    i32 groundWalls { 0 };
    i32 upperWalls { -1 };
    i32 woodenGables { -1 };
    i32 roofCover { -1 };
    bool chimney { true };
    bool dressings { true }; // quoins, jambs and sills of dressed stone
    f32 windows { 1.0f };    // the share of the planned windows that are cut
    // A wooden part under the roof (a loft, a hayloft): its chance and
    // the height of its walls, m.
    f32 loftChance { 0.0f };
    f32 loftHeightMin { 0.6f };
    f32 loftHeightMax { 2.4f };
    // The share of the length that is a barn (cart door, no window):
    // 0 = a dwelling, 1 = a barn, between = a farm under one roof.
    f32 barnShareMin { 0.0f };
    f32 barnShareMax { 0.0f };
    f32 cartDoorWidth { 2.6f };
    f32 cartDoorHeight { 2.8f };
    // A walled yard in front of the façade: its chance and its depth, m.
    f32 yardChance { 0.0f };
    f32 yardDepthMin { 5.0f };
    f32 yardDepthMax { 8.0f };
    // The roof's ends, the far one then the chimney's: 0 a gable, 1 hipped
    // from the eave, between the two a half-hip. Each is hipped with
    // hipChance.
    f32 hipStart { 0.0f };
    f32 hipEnd { 0.0f };
    f32 hipChance { 1.0f };
    // The plan's corners rounded to this radius, m: half the depth gives
    // apse ends, a square plan a round house.
    f32 cornerRadiusMin { 0.0f };
    f32 cornerRadiusMax { 0.0f };
    // The slopes' profile, a share of the rise: above 0 domed, below 0
    // hollow.
    f32 roofBulgeMin { 0.0f };
    f32 roofBulgeMax { 0.0f };
    bool eyebrows { false };      // the eave lifts over each window
    f32 catslideChance { 0.0f };  // the back slope carried down over an aisle
    // 2 to 5: a row of that many gable-fronted cells instead of one body.
    i32 gableRowMin { 0 };
    i32 gableRowMax { 0 };
    // Its place in a village: 0 a dwelling, 1 a farm, 2 an outbuilding;
    // and its weight when a village picks the kinds of that role (0 =
    // never built in a village).
    i32 role { 0 };
    f32 frequency { 1.0f };

    REFLECT_BEGIN(BuildingTypeForm, Form)
        REFLECT_FIELD_RANGE(lengthMin, 3.0f, 20.0f, 1)
        REFLECT_FIELD_RANGE(lengthMax, 3.0f, 20.0f, 1)
        REFLECT_FIELD_RANGE(depthMin, 2.8f, 11.0f, 1)
        REFLECT_FIELD_RANGE(depthMax, 2.8f, 11.0f, 1)
        REFLECT_FIELD_RANGE(wallHeightMin, 1.2f, 4.5f, 2)
        REFLECT_FIELD_RANGE(wallHeightMax, 1.2f, 4.5f, 2)
        REFLECT_FIELD_RANGE(wallThickness, 0.16f, 1.2f, 2)
        REFLECT_FIELD_RANGE(roofPitchMin, 20.0f, 68.0f, 0)
        REFLECT_FIELD_RANGE(roofPitchMax, 20.0f, 68.0f, 0)
        REFLECT_FIELD_RANGE(roofOverhang, -1.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(plinthHeight, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(storeysMax, 1.0f, 3.0f)
        REFLECT_FIELD_RANGE(storeyChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(wingsMax, 0.0f, 3.0f)
        REFLECT_FIELD_RANGE(groundWalls, 0.0f, 4.0f)
        REFLECT_FIELD_RANGE(upperWalls, -1.0f, 2.0f)
        REFLECT_FIELD_RANGE(woodenGables, -1.0f, 1.0f)
        REFLECT_FIELD_RANGE(roofCover, -1.0f, 4.0f)
        REFLECT_FIELD(chimney)
        REFLECT_FIELD(dressings)
        REFLECT_FIELD_RANGE(windows, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(loftChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(loftHeightMin, 0.4f, 4.0f, 1)
        REFLECT_FIELD_RANGE(loftHeightMax, 0.4f, 4.0f, 1)
        REFLECT_FIELD_RANGE(barnShareMin, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(barnShareMax, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cartDoorWidth, 1.5f, 4.0f, 1)
        REFLECT_FIELD_RANGE(cartDoorHeight, 1.8f, 4.0f, 1)
        REFLECT_FIELD_RANGE(yardChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(yardDepthMin, 2.0f, 15.0f, 1)
        REFLECT_FIELD_RANGE(yardDepthMax, 2.0f, 15.0f, 1)
        REFLECT_FIELD_RANGE(hipStart, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(hipEnd, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(hipChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cornerRadiusMin, 0.0f, 6.0f, 1)
        REFLECT_FIELD_RANGE(cornerRadiusMax, 0.0f, 6.0f, 1)
        REFLECT_FIELD_RANGE(roofBulgeMin, -0.15f, 0.25f, 2)
        REFLECT_FIELD_RANGE(roofBulgeMax, -0.15f, 0.25f, 2)
        REFLECT_FIELD(eyebrows)
        REFLECT_FIELD_RANGE(catslideChance, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(gableRowMin, 0.0f, 5.0f)
        REFLECT_FIELD_RANGE(gableRowMax, 0.0f, 5.0f)
        REFLECT_FIELD_RANGE(role, 0.0f, 2.0f)
        REFLECT_FIELD_RANGE(frequency, 0.0f, 4.0f, 2)
    REFLECT_END()
};

// Registers the building Form types. Call before loading buildings.toml.
void registerBuildingFormTypes(FormTypeRegistry& registry);

} // namespace data
