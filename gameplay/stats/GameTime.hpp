#pragma once

#include "data/forms/Form.hpp"
#include "engine/core/Defines.hpp"
#include "gameplay/ability/DerivedStats.hpp"
#include "gameplay/stats/CharacterStats.hpp"
#include "gameplay/stats/Damage.hpp"
#include "gameplay/stats/Drugs.hpp"
#include "gameplay/stats/Injuries.hpp"
#include "gameplay/stats/Resonance.hpp"
#include "gameplay/stats/ResonanceDecays.hpp"
#include "gameplay/stats/StatsTuning.hpp"
#include "gameplay/stats/StatusBuildup.hpp"
#include "gameplay/stats/Survival.hpp"

// Time-flow architecture (docs/STATS.md §3).
//
// Two tick paths co-exist:
//   - Real-time path (update(), dt):  energy/posture regen, stagger/paralysis,
//     status buildup DoT + decay (tickBuildup stays in update()).
//   - Game-time path (tickGameTime, gameDt): health regen, essence regen, survival,
//     drug expiry, injury/affliction recovery (via GAS game-time effects).
//
// Time-skip (advanceGameTime): converts gameDt to real-time equivalents, runs in
// 10 s real-time chunks so death/status-expiry are detected mid-skip.

namespace core {
class Rng;
}

namespace gameplay {

// Full character state bundle for game-time functions.
// ActiveDrugs, Afflictions, and their FormDatabase are removed — all these now
// live as GAS activeEffects (gameTime=true) in the AbilitySystem.
struct GameTimeTickArgs {
    CoreAttributes& core;
    AttributeSet& vitals;
    AbilitySystem& system;
    CombatState& combat;
    StatusBuildup& buildup;
    Survival& survival;
    Injuries& injuries;         // for recoverInjuries + syncInjuryEffects
    Resonance& resonance;
    ResonanceDecays& resoDecays;
    const DerivedStatRegistry& derived;
    const GameplayTagRegistry& tags;
    const StatsTuningForm& tuning;
    core::Rng* rng { nullptr }; // the self-stabilization roll; null = no roll
    // Set by sleepGameTime for the night: a sleeping body rests
    // (tickSurvival's resting rates), like an unconscious one.
    bool asleep { false };
};

// Result of a time-skip (advanceGameTime). `died` = a real death (the
// skip stops there); an actor knocked out keeps living through it.
struct GameTimeResult {
    bool died { false };
};

// Assembles the StatModifiers for a character: resonance cascade (from GAS
// current values after Phase A), equipment mods, and regen-rate suppression
// from active statuses. All resonance sources (survival, injuries, afflictions,
// drugs) are already in the GAS activeEffects; only the cascade and equipment
// remain as external contributions.
StatModifiers buildCharacterMods(GameTimeTickArgs& args,
                                 const StatModifiers& equipmentMods = {});

// The three-phase recompute every tick starts from: current values without
// the cascade, the character's mods (buildCharacterMods), then the full
// recompute under them. Returns the mods. Also publishes the pre-cascade
// maxima the HUD sizes its bars from.
StatModifiers recomputeCharacter(GameTimeTickArgs& args,
                                 const StatModifiers& equipmentMods = {});

// Per-frame game-time tick: health regen, essence regen, survival effects,
// game-time GAS effects (drugs/afflictions), injury recovery, resonance decay,
// rest accrual. Does NOT tick status buildup.
// `mods` must already be computed and recomputeStats called by the caller.
void tickGameTime(GameTimeTickArgs& args, f64 gameDt, const StatModifiers& mods);

// Applies a buildup tick's consequences — DoT drains, bleed burst, status
// triggers (electrocution stagger+posture, glaciation paralysis) and lethal
// zeroing (the death status kills outright, a DoT draining health to 0
// knocks out) — then syncs the life state. ONE implementation shared by the
// real-time path (tickCharacter) and the time-skip path (advanceGameTime)
// so the two cannot drift apart. §2.9 execution calc: the
// per-tick amounts are final (resistance acts on buildup accumulation, not
// the tick), so the drains write BaseValues directly, never re-mitigated
// through applyDamage. Returns true when the actor is dead (State.Dead).
bool applyBuildupResult(GameTimeTickArgs& args, const BuildupTickResult& result,
                        const StatModifiers& mods);

// Simulates `gameDt` game-seconds for a time-skip (Advance / Sleep buttons).
GameTimeResult advanceGameTime(GameTimeTickArgs& args, f64 gameDt, f32 timescale,
                               const StatModifiers& equipmentMods = {});

struct GameClock;

// Waiting (campfire, "wait N hours"): advances the clock, credits the
// window as rest, and simulates it through the time-skip path — drugs
// expire, afflictions progress, regen and injury recovery run. The sleep
// NEED keeps decaying: restoring it is what beds are for.
GameTimeResult waitGameTime(GameClock& clock, GameTimeTickArgs& args,
                            f32 hours, const StatModifiers& equipmentMods = {});

// Sleeping in a bed: advances the clock, credits the whole night as rest
// BEFORE the skip (a night without hits IS rest — the injury-recovery
// gate must see it even right after a fight), simulates the slept window
// through the time-skip path above (survival decay, health/essence regen,
// drug expiry, injury recovery), then restores the sleep need — full at
// `comfortableSleepHours`, else +`sleepPerHour` per hour. Returns died:
// a DoT can kill in bed.
GameTimeResult sleepGameTime(GameClock& clock, GameTimeTickArgs& args,
                             f32 hours, const StatModifiers& equipmentMods = {});

} // namespace gameplay
