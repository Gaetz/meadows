#include "data/forms/BuildingForms.hpp"

#include "data/forms/FormTypeRegistry.hpp"

namespace data {

void registerBuildingFormTypes(FormTypeRegistry& registry) {
    registry.registerFormType<BuildingTypeForm>();
}

} // namespace data
