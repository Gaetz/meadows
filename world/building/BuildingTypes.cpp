#include "world/building/BuildingTypes.hpp"

namespace world {

building::BuildingType toBuildingType(const data::BuildingTypeForm& form) {
    building::BuildingType type;
    type.lengthMin = form.lengthMin;
    type.lengthMax = form.lengthMax;
    type.depthMin = form.depthMin;
    type.depthMax = form.depthMax;
    type.wallHeightMin = form.wallHeightMin;
    type.wallHeightMax = form.wallHeightMax;
    type.wallThickness = form.wallThickness;
    type.roofPitchMin = form.roofPitchMin;
    type.roofPitchMax = form.roofPitchMax;
    type.roofOverhang = form.roofOverhang;
    type.plinthHeight = form.plinthHeight;
    type.storeysMax = form.storeysMax;
    type.storeyChance = form.storeyChance;
    type.wingsMax = form.wingsMax;
    type.groundWalls = form.groundWalls;
    type.upperWalls = form.upperWalls;
    type.woodenGables = form.woodenGables;
    type.roofCover = form.roofCover;
    type.chimney = form.chimney;
    type.dressings = form.dressings;
    type.windows = form.windows;
    type.loftChance = form.loftChance;
    type.loftHeightMin = form.loftHeightMin;
    type.loftHeightMax = form.loftHeightMax;
    type.barnShareMin = form.barnShareMin;
    type.barnShareMax = form.barnShareMax;
    type.cartDoorWidth = form.cartDoorWidth;
    type.cartDoorHeight = form.cartDoorHeight;
    type.yardChance = form.yardChance;
    type.yardDepthMin = form.yardDepthMin;
    type.yardDepthMax = form.yardDepthMax;
    type.hipStart = form.hipStart;
    type.hipEnd = form.hipEnd;
    type.hipChance = form.hipChance;
    type.cornerRadiusMin = form.cornerRadiusMin;
    type.cornerRadiusMax = form.cornerRadiusMax;
    type.roofBulgeMin = form.roofBulgeMin;
    type.roofBulgeMax = form.roofBulgeMax;
    type.eyebrows = form.eyebrows;
    type.catslideChance = form.catslideChance;
    type.gableRowMin = form.gableRowMin;
    type.gableRowMax = form.gableRowMax;
    type.role = form.role;
    type.frequency = form.frequency;
    return type;
}

} // namespace world
