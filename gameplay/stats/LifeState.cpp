#include "gameplay/stats/LifeState.hpp"

#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/ability/Tags.hpp"
#include "gameplay/stats/Damage.hpp" // CombatState

namespace gameplay {

LifeState lifeState(const CombatState& combat) {
    return static_cast<LifeState>(combat.life);
}

void setLifeState(CombatState& combat, AbilitySystem& system,
                  const GameplayTagRegistry& registry, LifeState state) {
    if (lifeState(combat) != state) {
        combat.life = static_cast<i32>(state);
        combat.unconsciousHours = 0.0f;
        combat.wakeHours = 0.0f;
        combat.selfStabilizeRollHours = 0.0f;
    }
    syncStateTag(system, registry, tags::Dead, state == LifeState::Dead);
    syncStateTag(system, registry, tags::Downed, isDown(state));
    syncStateTag(system, registry, tags::Stabilized,
                 state == LifeState::Stabilized);
}

void updateLifeState(AbilitySystem& system, const GameplayTagRegistry& registry,
                     CombatState& combat) {
    LifeState state = lifeState(combat);
    if (currentValueOf(system, attr("health")) > 0.0f) {
        state = LifeState::Alive;
    } else if (state == LifeState::Alive) {
        state = LifeState::Unconscious;
    }
    setLifeState(combat, system, registry, state);
}

void killActor(AbilitySystem& system, const GameplayTagRegistry& registry,
               CombatState& combat) {
    setLifeState(combat, system, registry, LifeState::Dead);
}

} // namespace gameplay
