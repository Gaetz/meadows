#pragma once

#include "engine/core/Defines.hpp"

// Picking a pocket (docs/STATS.md §4): crouched, the player lifts a stack
// from a living actor's bag; each stack is one roll. Pure and headless;
// the scene gathers the inputs and applies the outcome.

namespace gameplay {

struct StatsTuningForm;

struct PickpocketOdds {
    f32 stealth { 0.0f };    // the thief's stealth derived stat
    f32 perception { 0.0f }; // the victim's perception attribute
    f32 weight { 0.0f };     // the stack's total weight (kg)
    f32 value { 0.0f };      // the stack's total value (gold)
    bool faced { false };    // the victim looks toward the thief
};

// pickpocketBaseChance + (stealth − perception) × pickpocketPerStealth
// − weight × pickpocketPerKg − value × pickpocketPerValue, × the faced
// factor when the victim looks at him, clamped to [pickpocketMinChance,
// pickpocketMaxChance].
f32 pickpocketChance(const PickpocketOdds& odds, const StatsTuningForm& tuning);

} // namespace gameplay
