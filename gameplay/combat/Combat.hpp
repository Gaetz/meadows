#pragma once

#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/ability/GameplayAbility.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/stats/LifeState.hpp"

// Combat (§4, §6): expressed entirely through abilities + effects (damage is an
// effect on Health). This layer adds only a thin attack helper; the life
// state it refreshes lives in gameplay/stats/LifeState.

namespace gameplay {

// An attack = activate an ability from caster onto target, then refresh the
// target's life state (targetBuildup: see tryActivate); one that lands on
// a target down on the ground finishes him. Returns whether the ability
// activated.
bool performAttack(const AbilityForm& ability,
                   AttributeSet& casterSet, AbilitySystem& casterSystem,
                   AttributeSet& targetSet, AbilitySystem& targetSystem,
                   CombatState& targetCombat, StatusBuildup* targetBuildup,
                   const AbilityContext& ctx);

} // namespace gameplay
