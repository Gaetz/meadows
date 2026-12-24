#include "data/forms/TreeForms.hpp"

#include "data/forms/FormTypeRegistry.hpp"

namespace data {

void registerTreeFormTypes(FormTypeRegistry& registry) {
    registry.registerFormType<TreeSpeciesForm>();
}

} // namespace data
