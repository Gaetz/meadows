#pragma once

#include "data/forms/FormDatabase.hpp"
#include "engine/render/landscape/GrassSpecies.hpp"

namespace world {

// GrassSpeciesForm records -> the engine's immutable flora, in the records'
// own order (sibling of buildBiomeSet).
sptr<const render::GrassFlora> buildGrassFlora(const data::FormDatabase& forms);

} // namespace world
