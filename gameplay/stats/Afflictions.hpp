#pragma once

#include "engine/core/Rng.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/stats/Resonance.hpp"

// An affliction (disease, psychosis) is an EffectForm: its resonance penalty
// and attribute malus are game-time active effects in the AbilitySystem.
// This file holds the infliction gate (resonance resistance + the roll).

namespace data {
class FormDatabase;
class FormTypeRegistry;
} // namespace data

namespace gameplay {

// Applies a resonance-gated, RNG-rolled effect to the target.
// channelResonance >= 0 → immune (§2). Otherwise the chance is
// baseChance × |channelResonance| / 100. If successful, calls applyEffect().
// The EffectForm must have grantedTag set (used for re-infliction refresh:
// remove existing effect with that tag, then apply fresh). Returns true if inflicted.
bool inflictEffect(AttributeSet& vitals, AbilitySystem& system,
                   const EffectForm& effect, f32 channelResonance,
                   f64 baseChance, core::Rng& rng,
                   const GameplayTagRegistry& tags);

} // namespace gameplay
