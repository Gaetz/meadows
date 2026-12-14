#include "gameplay/combat/Combat.hpp"

namespace gameplay {

bool performAttack(const AbilityForm& ability,
                   AttributeSet& casterSet, AbilitySystem& casterSystem,
                   AttributeSet& targetSet, AbilitySystem& targetSystem,
                   CombatState& targetCombat, StatusBuildup* targetBuildup,
                   const AbilityContext& ctx) {
    const bool wasDown = isDown(lifeState(targetCombat));
    const bool activated = tryActivate(ability, casterSet, casterSystem,
                                       targetSet, targetSystem, targetBuildup,
                                       ctx);
    if (activated && wasDown) {
        killActor(targetSystem, ctx.tags, targetCombat); // finishing (§4)
    } else if (activated) {
        updateLifeState(targetSystem, ctx.tags, targetCombat);
    }
    return activated;
}

} // namespace gameplay
