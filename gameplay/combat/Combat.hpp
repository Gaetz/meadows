#pragma once

#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/ability/GameplayAbility.hpp"
#include "gameplay/ability/GameplayTags.hpp"

// Combat (§4, §6): expressed entirely through abilities + effects (damage is an
// effect on Health). This layer adds only the derived life state and a thin
// attack helper. Requires the `State.Dead` tag to be registered.

namespace gameplay {

struct CombatState;

// THE life-state derive (docs/STATS.md §4), idempotent. Health 0 knocks
// out — `State.Downed` — it does not kill; `State.Dead` is granted only
// by killActor and then sticks while health stays 0. Health back above 0
// stands the actor up: drops Dead, Downed and Stabilized, and with
// `combat` also clears its unconscious clocks and `dead` flag. With
// `combat`, the flag follows the tag both ways: a health-0 actor whose
// `combat->dead` is set (re)gets State.Dead instead of falling
// unconscious — how a corpse loads dead (owned tags are not saved) — and
// a State.Dead granted without the component in reach sets the flag.
// Without State.Dead registered, nothing is derived.
void updateLifeState(AbilitySystem& system, const GameplayTagRegistry& registry,
                     CombatState* combat = nullptr);

// The actual death: grants State.Dead, drops Downed / Stabilized, and
// with `combat` sets its `dead` flag and clears the unconscious clocks
// (without it, the next updateLifeState with the component does).
// Health must already be 0 (a finishing hit, the death clock, the death
// buildup, killOutright).
void killActor(AbilitySystem& system, const GameplayTagRegistry& registry,
               CombatState* combat);
inline void killActor(AbilitySystem& system,
                      const GameplayTagRegistry& registry,
                      CombatState& combat) {
    killActor(system, registry, &combat);
}

// Out of the fight: State.Downed or State.Dead held.
bool downedOrDead(const AbilitySystem& system,
                  const GameplayTagRegistry& registry);

// An attack = activate an ability from caster onto target, then refresh the
// target's life state (targetBuildup: see tryActivate); one that lands on
// an unconscious target finishes him. Returns whether the ability
// activated.
bool performAttack(const AbilityForm& ability,
                   AttributeSet& casterSet, AbilitySystem& casterSystem,
                   AttributeSet& targetSet, AbilitySystem& targetSystem,
                   StatusBuildup* targetBuildup, const AbilityContext& ctx);

} // namespace gameplay
