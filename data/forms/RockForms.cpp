#include "data/forms/RockForms.hpp"

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"

namespace data {

namespace {
const core::Guid kRockLookGuid =
    *core::Guid::fromString("20c4e000-0000-4000-8000-00000000c0ff");
} // namespace

void registerRockFormTypes(FormTypeRegistry& registry) {
    registry.registerFormType<RockTypeForm>();
    registry.registerFormType<RockLookForm>();
}

const core::Guid& rockLookGuid() { return kRockLookGuid; }

RockLookForm resolveRockLook(const FormDatabase& forms) {
    return resolveSingleton<RockLookForm>(forms, kRockLookGuid);
}

} // namespace data
