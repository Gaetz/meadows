#include "data/forms/GrassForms.hpp"

#include "data/forms/FormTypeRegistry.hpp"

namespace data {

void registerGrassFormTypes(FormTypeRegistry& registry) {
    registry.registerFormType<GrassSpeciesForm>();
}

} // namespace data
