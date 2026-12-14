#pragma once

#include <iterator>
#include <string_view>

#include "engine/core/Defines.hpp"
#include "engine/reflect/Reflect.hpp"

// An actor's life state (docs/STATS.md §4), held by CombatState and saved
// with it. setLifeState is its only writer: it keeps the unconscious
// clocks and the State.Dead / State.Downed / State.Stabilized mirror tags
// in step (the tags are what data reads — conditions, anim gates,
// scripts; they are never granted by anything else).
//
//   Alive ──health 0──> Unconscious ──stabilize──> Stabilized
//     ^                     │  death clock,              │ wake clock
//     └─── health > 0 ──────┴── finishing hit ──> Dead <─┘ finishing hit

namespace gameplay {

class GameplayTagRegistry;
struct AbilitySystem;
struct CombatState;

enum class LifeState : u8 { Alive, Unconscious, Stabilized, Dead };
inline constexpr std::string_view kLifeStateNames[] = { "alive", "unconscious",
                                                        "stabilized", "dead" };
inline constexpr reflect::EnumTable kLifeStates { kLifeStateNames };
static_assert(std::size(kLifeStateNames) ==
              static_cast<size_t>(LifeState::Dead) + 1);

// Down on the ground, alive: Unconscious or Stabilized (State.Downed).
constexpr bool isDown(LifeState state) {
    return state == LifeState::Unconscious || state == LifeState::Stabilized;
}
// Down and still dying: the body someone can stabilize.
constexpr bool needsAid(LifeState state) { return state == LifeState::Unconscious; }
// Out of the fight: down or dead.
constexpr bool outOfFight(LifeState state) { return state != LifeState::Alive; }

LifeState lifeState(const CombatState& combat);

// THE transition. A change clears the unconscious clocks (stabilize sets
// its wake clock after); the mirror tags are synced either way, so a call
// with the current state re-derives them (owned tags are not saved).
void setLifeState(CombatState& combat, AbilitySystem& system,
                  const GameplayTagRegistry& registry, LifeState state);

// The derive from health, idempotent: health above 0 stands the actor up
// (from any state); health 0 knocks an Alive actor out — it does not kill —
// and keeps a down or dead one as it is. Health is CURRENT: recompute it
// before.
void updateLifeState(AbilitySystem& system, const GameplayTagRegistry& registry,
                     CombatState& combat);

// The actual death. Health must already be 0 (a finishing hit, the death
// clock, the death buildup, killOutright).
void killActor(AbilitySystem& system, const GameplayTagRegistry& registry,
               CombatState& combat);

} // namespace gameplay
