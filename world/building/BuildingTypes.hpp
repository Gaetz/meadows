#pragma once

#include "data/forms/BuildingForms.hpp"
#include "engine/building/Building.hpp"

// The data -> engine seam of the building generator (docs/BATI.md): a
// reflected BuildingTypeForm record becomes the plain building::BuildingType
// the generator draws from.

namespace world {

building::BuildingType toBuildingType(const data::BuildingTypeForm& form);

} // namespace world
