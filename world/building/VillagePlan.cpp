#include "world/building/VillagePlan.hpp"

#include <algorithm>

#include "data/forms/BuildingForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "world/building/BuildingTypes.hpp"

namespace world {

VillageBuildingPlan planVillageBuildings(
    const data::FormDatabase& forms,
    const vector<render::terraingen::Village>& villages,
    const vector<render::terraingen::MapPath>& paths, f32 pathHalfWidth) {
    VillageBuildingPlan out;
    // By editor id: the kinds' order must not depend on the load order.
    vector<const data::BuildingTypeForm*> library;
    data::forEach<data::BuildingTypeForm>(
        forms, [&](const data::BuildingTypeForm& form) {
            library.push_back(&form);
        });
    std::stable_sort(library.begin(), library.end(),
              [](const data::BuildingTypeForm* a,
                 const data::BuildingTypeForm* b) {
                  return a->editorId < b->editorId;
              });
    vector<render::terraingen::LotKind> kinds;
    for (const data::BuildingTypeForm* form : library) {
        out.typeNames.push_back(form->editorId);
        out.types.push_back(toBuildingType(*form));
        kinds.push_back({ static_cast<u32>(glm::clamp(form->role, 0, 2)),
                          form->frequency });
    }
    out.states = render::terraingen::villageStates(villages);
    out.plan = render::terraingen::placeBuildings(
        villages, paths, kinds,
        [&](u32 kind, u32 seed) {
            const building::LotExtent extent =
                building::lotExtentOf(out.types[kind], seed);
            return render::terraingen::LotBox { extent.minX, extent.maxX,
                                                extent.front, extent.back };
        },
        pathHalfWidth);
    return out;
}

building::BuildingParams lotBuildingParams(
    const VillageBuildingPlan& plan,
    const render::terraingen::BuildingLot& lot) {
    return building::paramsFor(plan.types[lot.kind], lot.seed, lot.age,
                               lot.ruin);
}

} // namespace world
