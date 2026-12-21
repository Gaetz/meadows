#include "data/forms/DungeonForms.hpp"

#include "data/forms/FormTypeRegistry.hpp"

namespace data {

void registerDungeonFormTypes(FormTypeRegistry& registry) {
    registry.registerFormType<DungeonThemeForm>();
    registry.registerFormType<DungeonSpawnForm>();
    registry.registerFormType<DungeonSetpieceForm>();
    registry.registerFormType<DungeonSetpieceFeatureForm>();
    registry.registerFormType<DungeonKitForm>();
}

} // namespace data
