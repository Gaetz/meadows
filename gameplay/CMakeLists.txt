# meadows-gameplay — the simplified GAS (§6) and the rest of the 2D gameplay
# systems: attributes, gameplay effects, abilities, tags, the AbilitySystem
# component, factions. Depends on the data model and the ECS; render-free (§4).
# The GAS public surface is kept deliberately tiny.
add_library(meadows-gameplay STATIC
    actors/ActorKit.cpp
    actors/CharacterForms.cpp
    actors/CharacterTick.cpp
    actors/FollowerForms.cpp
    actors/Followers.cpp
    actors/Riding.cpp
    actors/ScriptVars.cpp
    actors/Climbing.cpp
    actors/Swimming.cpp
    ai/AiForms.cpp
    ai/ScheduleSystem.cpp
    cue/GameplayCues.cpp
    interaction/Furniture.cpp
    interaction/FurnitureForms.cpp
    ability/GameplayTags.cpp
    ability/AbilitySystem.cpp
    ability/GameplayEffects.cpp
    ability/GameplayAbility.cpp
    combat/Combat.cpp
    combat/CombatAi.cpp
    combat/Defeat.cpp
    combat/MeleeStrike.cpp
    combat/MeleeSwing.cpp
    combat/PlayerAction.cpp
    combat/WeaponCarry.cpp
    combat/Projectile.cpp
    stats/CharacterStats.cpp
    stats/Skills.cpp
    stats/StatsTuning.cpp
    stats/Resonance.cpp
    stats/ResonanceDecays.cpp
    stats/Survival.cpp
    stats/Damage.cpp
    stats/LifeState.cpp
    stats/EquipmentStats.cpp
    stats/Rest.cpp
    stats/StatusBuildup.cpp
    stats/Injuries.cpp
    stats/Afflictions.cpp
    stats/Drugs.cpp
    stats/GameTime.cpp
    inventory/Inventory.cpp
    inventory/MadeItem.cpp
    inventory/Pickpocket.cpp
    faction/Factions.cpp
    event/EventBus.cpp
    condition/Condition.cpp
    save/SaveForms.cpp
    save/SaveState.cpp
)

target_link_libraries(meadows-gameplay PUBLIC meadows-data meadows-ecs)

meadows_set_warnings(meadows-gameplay)
target_precompile_headers(meadows-gameplay PRIVATE
        <algorithm> <cmath> <cstdio> <cstring> <functional> <memory>
        <optional> <string> <unordered_map> <vector> <glm/glm.hpp>
        <engine/core/Log.hpp> <engine/ecs/World.hpp>
        <data/forms/FormDatabase.hpp> <data/forms/FormTypeRegistry.hpp>
        <data/forms/FormQuery.hpp> <gameplay/ability/GameplayEffects.hpp>
        <gameplay/ability/AbilitySystem.hpp>)
