#include "data/forms/AnimForms.hpp"

#include "data/forms/FormTypeRegistry.hpp"

namespace data {

void registerAnimFormTypes(FormTypeRegistry& registry) {
    registry.registerFormType<AnimClipForm>();
    registry.registerFormType<AnimEventForm>();
    registry.registerFormType<AnimGraphForm>();
    registry.registerFormType<AnimStateForm>();
    registry.registerFormType<AnimTransitionForm>();
    registry.registerFormType<AnimGaitForm>();
    registry.registerFormType<RetargetMapForm>();
    registry.registerFormType<RetargetBoneForm>();
    registry.registerFormType<FirstPersonAnimForm>();
    registry.registerFormType<FirstPersonAttackForm>();
}

} // namespace data
