#pragma once

#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayTags.hpp"

// A drug is an EffectForm: a channel resonance boost that grants
// "Status.HarmonyBroken", with expiryMode "decay" and an expiryMagnitude
// (the aftershock). This file holds the harmony-break query the cascade reads.

namespace gameplay {

// Whether the harmony cascade is currently broken (a drug is active).
bool harmonyBroken(const AbilitySystem& system, const GameplayTagRegistry& tags);

} // namespace gameplay
