#pragma once

#include "engine/building/Building.hpp"
#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/VillageLots.hpp"

namespace data {
class FormDatabase;
}

// The buildings of a map's villages (docs/BATI.md), from the library of
// building types the plugins hold: the data -> engine seam of the village
// placement. One plan per map, shared by whoever shows it, paints its
// streets or reports on it.

namespace world {

struct VillageBuildingPlan {
    // The library's types, by editor id: a lot's `kind` indexes both.
    vector<str> typeNames;
    vector<building::BuildingType> types;
    render::terraingen::VillagePlan plan;
    vector<render::terraingen::VillageState> states; // one per village
};

VillageBuildingPlan planVillageBuildings(
    const data::FormDatabase& forms,
    const vector<render::terraingen::Village>& villages,
    const vector<render::terraingen::MapPath>& paths, f32 pathHalfWidth);

// The building that stands on a lot.
building::BuildingParams lotBuildingParams(const VillageBuildingPlan& plan,
                                           const render::terraingen::BuildingLot& lot);

} // namespace world
