#pragma once

#include "data/forms/RockForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "engine/rock/Rock.hpp"

// The data -> engine seam of the rock generator (docs/PAYSAGE.md): a
// reflected RockTypeForm record becomes the plain rock::RockType the
// generator draws from.

namespace world {

// The families a RockTypeForm::family names.
enum class RockFamily : u8 { Boulder, Pebble, Outcrop, Slab, Count };

rock::RockType toRockType(const data::RockTypeForm& form);
RockFamily rockFamilyOf(const data::RockTypeForm& form);

// The types of one family, in the order of their editor ids (slot
// assignment must not depend on load order).
vector<const data::RockTypeForm*> rockTypesOf(const data::FormDatabase& forms,
                                              RockFamily family);

} // namespace world
