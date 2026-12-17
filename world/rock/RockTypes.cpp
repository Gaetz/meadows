#include "world/rock/RockTypes.hpp"

#include <algorithm>

#include "data/forms/FormQuery.hpp"

namespace world {

rock::RockType toRockType(const data::RockTypeForm& form) {
    rock::RockType type;
    type.radiusMin = form.radiusMin;
    type.radiusMax = form.radiusMax;
    type.elongationMin = form.elongationMin;
    type.elongationMax = form.elongationMax;
    type.heightMin = form.heightMin;
    type.heightMax = form.heightMax;
    type.rootDepth = form.rootDepth;
    type.dipMin = form.dipMin;
    type.dipMax = form.dipMax;
    type.bedsMin = form.bedsMin;
    type.bedsMax = form.bedsMax;
    type.bedVariation = form.bedVariation;
    type.setbackMin = form.setbackMin;
    type.setbackMax = form.setbackMax;
    type.scarpBias = form.scarpBias;
    type.overhang = form.overhang;
    type.splitChance = form.splitChance;
    type.jointJitterDeg = form.jointJitterDeg;
    type.jointLeanDeg = form.jointLeanDeg;
    type.corners = form.corners;
    type.wearCutsMin = form.wearCutsMin;
    type.wearCutsMax = form.wearCutsMax;
    type.wearMin = form.wearMin;
    type.wearMax = form.wearMax;
    type.hullFacetsMin = form.hullFacetsMin;
    type.hullFacetsMax = form.hullFacetsMax;
    type.hullTightnessMin = form.hullTightnessMin;
    type.hullTightnessMax = form.hullTightnessMax;
    return type;
}

RockFamily rockFamilyOf(const data::RockTypeForm& form) {
    const i32 last = static_cast<i32>(RockFamily::Count) - 1;
    return static_cast<RockFamily>(glm::clamp(form.family, 0, last));
}

vector<const data::RockTypeForm*> rockTypesOf(const data::FormDatabase& forms,
                                              RockFamily family) {
    vector<const data::RockTypeForm*> out;
    data::forEach<data::RockTypeForm>(
        forms, [&](const data::RockTypeForm& form) {
            if (rockFamilyOf(form) == family) {
                out.push_back(&form);
            }
        });
    // det-ok: stable, by editor id — never by load order.
    std::stable_sort(
        out.begin(), out.end(),
        [](const data::RockTypeForm* a, const data::RockTypeForm* b) {
            return a->editorId < b->editorId;
        });
    return out;
}

} // namespace world
