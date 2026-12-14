#pragma once

#include <cstddef>
#include <iterator>
#include <string_view>

#include "data/forms/CoreForms.hpp" // WeaponForm / ArmorForm member pointers (kDamageTypes)
#include "engine/core/Defines.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/DerivedStats.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/ability/Tags.hpp"
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/LifeState.hpp"
#include "gameplay/stats/StatsTuning.hpp"

// Typed damage + posture/stagger (docs/STATS.md §3-§4). The mitigation pipeline is
// the "custom execution calculation" the GAS deferred (§6): per channel, a flat
// reduction (defense / will, capped) then a percentage reduction (armor /
// resistance), summed onto health. Posture is a combat resource (not a GAS
// attribute); depleting it staggers the actor.

namespace core {
class Rng;
}

namespace gameplay {

// Physical (slash/pierce/blunt) + elemental. The nine elements map to the three
// essence attributes (docs/STATS.md §3): charisma → fire/sonic/holy,
// ego → cold/chemical/dark, insight → lightning/psychic/ether.
enum class DamageType {
    Slash, Pierce, Blunt,
    Fire, Cold, Lightning,
    Sonic, Chemical, Psychic, Holy, Dark, Ether,
    Count,
};

// The injury family a channel feeds (docs/STATS.md §5): edges cut, blunt
// bruises or fractures, elemental damage injures nothing.
enum class InjuryClass : u8 { None, Edged, Blunt };

// Everything the engine knows about one damage type, in one row. Every
// per-type trait (name, physical/elemental routing, which derived stat
// mitigates it and which primary attribute feeds that stat, the weapon
// channel that deals it, the armor field folded into it, the injury class)
// is read from here — no per-type switch anywhere else.
struct DamageTypeTraits {
    const char* name;            // enum spelling: "Cue.Hit." + name, logs
    bool physical;               // flat mitigation by defense/constitution, else will/ego
    const char* mitigationAttr;  // the derived % stat: "armorSlash" / "resistFire"
    const char* sourceAttr;      // the primary attribute the derived stat scales on
    f32 data::WeaponForm::* attack;    // the weapon channel; nullptr = weapons never deal it
    f32 data::ArmorForm::* mitigation; // the armor field folded into mitigationAttr
    InjuryClass injury;
};

// Physical: armor from strength/constitution/grace. Elemental resistances map
// the three essence attributes (docs/STATS.md §3): charisma → fire/sonic/holy,
// ego → cold/chemical/dark, insight → lightning/psychic/ether.
inline constexpr DamageTypeTraits kDamageTypes[] = {
    { "Slash",     true,  "armorSlash",      "strength",     &data::WeaponForm::slashAttack,     &data::ArmorForm::armorSlash,      InjuryClass::Edged },
    { "Pierce",    true,  "armorPierce",     "grace",        &data::WeaponForm::pierceAttack,    &data::ArmorForm::armorPierce,     InjuryClass::Edged },
    { "Blunt",     true,  "armorBlunt",      "constitution", &data::WeaponForm::bluntAttack,     &data::ArmorForm::armorBlunt,      InjuryClass::Blunt },
    { "Fire",      false, "resistFire",      "charisma",     &data::WeaponForm::fireAttack,      &data::ArmorForm::resistFire,      InjuryClass::None  },
    { "Cold",      false, "resistCold",      "ego",          nullptr,                            &data::ArmorForm::resistCold,      InjuryClass::None  },
    { "Lightning", false, "resistLightning", "insight",      &data::WeaponForm::lightningAttack, &data::ArmorForm::resistLightning, InjuryClass::None  },
    { "Sonic",     false, "resistSonic",     "charisma",     nullptr,                            &data::ArmorForm::resistSonic,     InjuryClass::None  },
    { "Chemical",  false, "resistChemical",  "ego",          nullptr,                            &data::ArmorForm::resistChemical,  InjuryClass::None  },
    { "Psychic",   false, "resistPsychic",   "insight",      nullptr,                            &data::ArmorForm::resistPsychic,   InjuryClass::None  },
    { "Holy",      false, "resistHoly",      "charisma",     nullptr,                            &data::ArmorForm::resistHoly,      InjuryClass::None  },
    { "Dark",      false, "resistDark",      "ego",          nullptr,                            &data::ArmorForm::resistDark,      InjuryClass::None  },
    { "Ether",     false, "resistEther",     "insight",      nullptr,                            &data::ArmorForm::resistEther,     InjuryClass::None  },
};
static_assert(std::size(kDamageTypes) == static_cast<size_t>(DamageType::Count),
              "kDamageTypes must mirror DamageType, in enum order");

constexpr const DamageTypeTraits& damageTraits(DamageType type) {
    return kDamageTypes[static_cast<size_t>(type)];
}

// The type's name, matching the enum spelling — tag composition
// ("Cue.Hit." + name, the cue emission points) and logs.
const char* damageTypeName(DamageType type);

struct StatBlock;

// An outright kill through the NORMAL pipeline (kill-z, a lethal fall,
// future scripted executions): a damage event no mitigation survives,
// then killActor — no unconsciousness, death flows exactly like any
// other (life state, OnDeath, persistence).
void killOutright(StatBlock& target, const GameplayTagRegistry& tags,
                  const DerivedStatRegistry& derived,
                  const StatsTuningForm& tuning);

// Fall damage: blunt damage for a
// landing after `fallHeight` meters. 0 below tuning.fallMinHeight, then
// linear per meter. At/past tuning.fallLethalHeight the caller uses
// killOutright instead — no curve survives that. Pure and headless.
f32 fallDamage(f32 fallHeight, const StatsTuningForm& tuning);

struct DamageChannel {
    DamageType type { DamageType::Slash };
    f32 amount { 0.0f };
};

// How the target's protection applies to an event. Full = flat
// defense / will, then armor / resistance (and the prone factor). None =
// the channels land on health as they are: the world's own harm (fall,
// drowning), which no armor, resistance or vulnerability changes.
enum class Mitigation : u8 { Full, None };

struct DamageEvent {
    vector<DamageChannel> channels;
    f32 postureAmount { 0.0f };
    Mitigation mitigation { Mitigation::Full };
    // Attacker-side offensive stats, carried on the event
    // (plain runtime struct — no ordinal concern). Pens subtract from the
    // target's POSITIVE mitigation only (they reduce protection, they
    // never amplify a vulnerability); `critical` triggers the critical
    // execution: criticalSensitivity% of the TARGET's maxHealth PLUS the
    // raw channels × `criticalMultiplier`, all bypassing mitigation
    // (docs/STATS.md §4). `heavy` = a charged heavy swing, the only strike
    // that can execute (resolveMeleeStrike).
    f32 armorPenetration { 0.0f };
    f32 resistPenetration { 0.0f };
    bool critical { false };
    f32 criticalMultiplier { 1.5f };
    bool heavy { false };
    // Weapon status buildup carried to the impact (WeaponForm.buildup*,
    // scaled per docs/STATS.md §3 by the weapon's scaling attribute).
    // Applied by the strike tail through tryAddBuildup — gated by the
    // defender's endurance there. Empty = none.
    str buildupType;
    f32 buildupAmount { 0.0f };
};

// The channel type carrying the most damage (amounts summed per type);
// the first in enum order on a tie, Slash for an empty event. The cue
// emission points name their hit by it.
DamageType dominantDamageType(const DamageEvent& event);

struct DamageResult {
    f32 healthDamage { 0.0f };  // mitigated total dealt to health
    f32 postureDamage { 0.0f }; // dealt to posture
    bool staggered { false };   // posture hit 0 this hit
};

// Combat resource state. `posture` is the poise resource (seeded to
// maxPosture); `staggerSeconds` counts down a stagger; `restSeconds` is the
// in-game time since the last hit ("Rest", §5 — the precondition for
// injury/resonance recovery; a hit resets it). Reflected: the save layer
// captures it by field name like the other stat components.
struct CombatState {
    f32 posture { 0.0f };
    f32 staggerSeconds { 0.0f };   // posture break: brief loss of control
    f32 paralysisSeconds { 0.0f }; // glaciation: frozen in place (distinct from stagger)
    f32 restSeconds { 0.0f };
    // The critical window (docs/STATS.md §4) opened by a
    // posture break — posture SITS at 0 until it elapses, then refills;
    // `shakenSeconds` is the short accuracy debuff from a heavy posture hit.
    f32 critWindowSeconds { 0.0f };
    f32 shakenSeconds { 0.0f };
    // Unconsciousness (docs/STATS.md §4), in GAME hours (it outlasts a
    // time skip): `unconsciousHours` = time left before death while
    // Unconscious (0 = not armed yet: tickUnconscious arms it on the
    // first tick down); `wakeHours` = time left before waking while
    // Stabilized; `selfStabilizeRollHours` = time left before the next
    // self-stabilization roll while the death clock runs. `life` = the
    // LifeState ordinal (LifeState.hpp; written by setLifeState only):
    // saved, it is what makes a corpse reload dead and a stabilized body
    // reload stabilized, owned tags not being saved.
    f32 unconsciousHours { 0.0f };
    f32 wakeHours { 0.0f };
    f32 selfStabilizeRollHours { 0.0f };
    i32 life { 0 };

    REFLECT_BEGIN(CombatState, void)
        REFLECT_FIELD(posture)
        REFLECT_FIELD(staggerSeconds)
        REFLECT_FIELD(paralysisSeconds)
        REFLECT_FIELD(restSeconds)
        REFLECT_FIELD(critWindowSeconds)
        REFLECT_FIELD(shakenSeconds)
        REFLECT_FIELD(unconsciousHours)
        REFLECT_FIELD(wakeHours)
        REFLECT_FIELD(selfStabilizeRollHours)
        REFLECT_FIELD_ENUM(life, kLifeStates)
    REFLECT_END()
};

// The bundle of stat components an actor carries — passed to the execution
// functions. In the ECS these come from separate component storages (the scene
// builds a block per actor).
struct StatBlock {
    CoreAttributes& core;
    AttributeSet& vitals;
    AbilitySystem& system;
    CombatState& combat;
};

// Applies a typed damage event to the target: mitigates each channel, deals the
// total to health, deals posture damage, recomputes, and staggers on a posture
// break (granting State.Staggered). Reads the target's derived defenses from the
// overlay, so the stats must have been recomputed first. Deterministic (no rolls).
DamageResult applyDamage(StatBlock& target, const DamageEvent& event,
                         const GameplayTagRegistry& tags,
                         const DerivedStatRegistry& derived,
                         const StatModifiers* extra = nullptr,
                         const StatsTuningForm& tuning = {});

// The tag-backed combat timers: each pairs a CombatState countdown with the
// State.* tag held while it runs. Granting and ticking go through ONE
// writer each, so timer and tag can never disagree.
enum class TimedState : u8 { Staggered, Paralyzed, CriticalWindow, Shaken, Count };

// What expiry does besides dropping the tag.
enum class OnExpire : u8 { None, RefillPosture };

struct TimedStateTraits {
    f32 CombatState::* timer;
    std::string_view tag;
    OnExpire onExpire;
};

// Posture sits at 0 for the whole critical window and refills on expiry
// (docs/STATS.md §4) — the only timer with a side effect.
inline constexpr TimedStateTraits kTimedStates[] = {
    { &CombatState::staggerSeconds,    tags::Staggered,        OnExpire::None          },
    { &CombatState::paralysisSeconds,  tags::Paralyzed,        OnExpire::None          },
    { &CombatState::critWindowSeconds, tags::CriticalWeakness, OnExpire::RefillPosture },
    { &CombatState::shakenSeconds,     tags::Shaken,           OnExpire::None          },
};
static_assert(std::size(kTimedStates) == static_cast<size_t>(TimedState::Count),
              "kTimedStates must mirror TimedState, in enum order");

// Overwrite = the timer restarts at `seconds`; Extend = max(timer, seconds).
enum class Grant : u8 { Overwrite, Extend };

// The ONE writer of a timed state: sets the timer and grants its tag when
// the timer starts (a re-grant while it runs only moves the timer).
void grantTimedState(CombatState& combat, AbilitySystem& system,
                     const GameplayTagRegistry& tags, TimedState state,
                     f32 seconds, Grant grant);

// Ends a running timed state NOW, exactly as if its timer had elapsed
// (timer zeroed, tag dropped, OnExpire applied). No-op when not running.
void endTimedState(CombatState& combat, AbilitySystem& system,
                   const GameplayTagRegistry& tags, TimedState state);

// Counts down every running timer in enum order; a timer that elapses is
// zeroed, its tag dropped and its OnExpire applied.
void tickTimedStates(CombatState& combat, AbilitySystem& system, f32 dt,
                     const GameplayTagRegistry& tags);

// Counts down an active stagger; drops State.Staggered when it elapses.
void updateStagger(CombatState& combat, AbilitySystem& system, f32 dt,
                   const GameplayTagRegistry& tags);

// Counts down glaciation paralysis; drops State.Paralyzed when it elapses.
void updateParalysis(CombatState& combat, AbilitySystem& system, f32 dt,
                     const GameplayTagRegistry& tags);

// Counts down the critical window; on expiry drops State.CriticalWeakness
// and refills posture to maxPosture (it sat at 0 for the whole window).
void updateCritWindow(CombatState& combat, AbilitySystem& system, f32 dt,
                      const GameplayTagRegistry& tags);

// Counts down the shaken debuff; drops State.Shaken when it elapses.
void updateShaken(CombatState& combat, AbilitySystem& system, f32 dt,
                  const GameplayTagRegistry& tags);

// Knocks a living, conscious actor out (docs/STATS.md §4): health base 0
// — a §2.9 execution calculation — then the life-state derive grants
// State.Downed; the unconscious clock does the rest. The aggravation of
// a wound lands here (docs/STATS.md §5). Returns false (and does
// nothing) when he is already down or dead.
bool knockOut(StatBlock& target, const GameplayTagRegistry& tags);

// Stabilizes an unconscious actor (docs/STATS.md §4): the death clock
// stops, State.Stabilized is granted and he wakes at 1 HP after
// max(stabilizeWakeMinutesMin, stabilizeWakeMinutesBase − constitution ×
// stabilizeWakeMinutesPerConstitution) game minutes. Returns false (and
// does nothing) unless he is down, not dead and not already stabilized.
bool stabilize(StatBlock& target, const GameplayTagRegistry& tags,
               const StatsTuningForm& tuning);

// The game-time tick of an unconscious actor (tickGameTime, both the
// per-frame and the time-skip path). The first tick down arms the death
// clock (constitution × unconsciousHoursPerConstitution game hours) and
// rolls the self-stabilization (constitution ×
// selfStabilizeChancePerConstitution on `rng`; no rng = no roll), rolled
// again every selfStabilizeRollHours while the death clock runs — a long
// tick (a time skip) rolls each one it crosses, in order, and a roll
// falling on death's instant is still rolled (a tie goes to life). Then
// the death clock or, stabilized, the wake clock counts down: expiry is
// death (killActor) or waking (health base 1 — a §2.9 execution
// calculation — then the life-state derive stands him up, staggered for
// wakeGetUpSeconds while he gets up off the ground).
enum class UnconsciousEvent : u8 { None, Died, Woke };
UnconsciousEvent tickUnconscious(StatBlock& target, f64 gameDt,
                                 core::Rng* rng,
                                 const GameplayTagRegistry& tags,
                                 const StatsTuningForm& tuning);

} // namespace gameplay
