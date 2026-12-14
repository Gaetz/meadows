#pragma once

#include "engine/core/Defines.hpp"
#include "engine/reflect/Reflect.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/stats/StatsTuning.hpp"

// Survival needs (docs/STATS.md §2 "survie"). Below a threshold each need drives
// Resonance via GAS effects: hunger + thirst → amber (energy), sleep → garnet (essence).
// updateSurvivalEffects() re-applies infinite GAS effects each game-time tick to keep
// magnitudes in sync with current need levels. A reflected component (serializes §5).

namespace gameplay {

struct AttributeSet; // from Attributes.hpp via GameplayEffects.hpp

// A sated need.
inline constexpr f32 kNeedMax = 100.0f;

struct Survival {
    f32 hunger { kNeedMax };
    f32 thirst { kNeedMax };
    f32 sleep { kNeedMax };

    REFLECT_BEGIN(Survival, void)
        REFLECT_FIELD(hunger)
        REFLECT_FIELD(thirst)
        REFLECT_FIELD(sleep)
    REFLECT_END()
};

// Decays hunger / thirst / sleep by an in-game time delta (seconds), at the
// per-point rates in `tuning`. Clamps at 0. A `resting` body (asleep or
// unconscious) decays hunger and thirst at restingHungerFactor /
// restingThirstFactor of the rate.
void tickSurvival(Survival& survival, f64 gameDt, const StatsTuningForm& tuning = {},
                  bool resting = false);

// Recomputes the survival GAS effects on amber/garnet to match current need levels.
// Must be called after tickSurvival() so the effects are up to date for the next
// Phase A recompute. Uses infinite effects tagged "Internal.SurvivalAmber" /
// "Internal.SurvivalGarnet" (registered by registerSurvivalTags at startup).
void updateSurvivalEffects(Survival& survival, AbilitySystem& system,
                           AttributeSet& vitals, const GameplayTagRegistry& tags,
                           const StatsTuningForm& tuning = {});

// Pre-register the internal survival effect tags. Call once at startup
// (registerStatsFormTypes or registerGameplayComponents).
void registerSurvivalTags(GameplayTagRegistry& tags);

} // namespace gameplay
