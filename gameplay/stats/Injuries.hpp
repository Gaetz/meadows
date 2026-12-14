#pragma once

#include <vector>

#include "engine/core/Defines.hpp"
#include "engine/core/Rng.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/DerivedStats.hpp" // StatModifiers, attr
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/ability/GameplayTags.hpp"

// Body-part injuries (docs/STATS.md §5): bruise / cut / fracture, by body part,
// each carrying an onyx resonance penalty + per-body-part attribute & leg-speed
// maluses via GAS effects (gameTime = true, durationHours = recoveryHours).
// Inflict is gated by resonance-resistance (§2) and rolled via the engine RNG (§8).

namespace gameplay {

struct AttributeSet; // from Attributes.hpp
struct StatsTuningForm;

enum class InjuryType { Bruise, Cut, Fracture };
enum class BodyPart { Head, Torso, Arms, Legs };

struct Injury {
    InjuryType type { InjuryType::Bruise };
    BodyPart part { BodyPart::Torso };
    i32 severity { 0 }; // 0 = light; cut/fracture up to 2 (severe); bruise up to 1
    f32 recoveryHoursRemaining { 0.0f };
};

// Runtime component (a container, like Inventory): the actor's active injuries.
struct Injuries {
    std::vector<Injury> list;
};

// Adds an injury at a body part, or aggravates an existing one of the same type
// (severity +1, capped); (re)sets the recovery timer.
void addInjury(Injuries& injuries, InjuryType type, BodyPart part);

// Syncs all injury GAS effects to match the current Injuries list.
// Removes all "Injury.Active"-tagged effects, then re-applies effects for each
// current injury (onyx penalty + attribute malus + speed malus via EffectForm).
// Call after addInjury() and after recoverInjuries().
void syncInjuryEffects(const Injuries& injuries, AbilitySystem& system,
                       AttributeSet& vitals, const GameplayTagRegistry& tags);

// A blunt blow that removes more than this fraction of max health breaks
// a bone instead of bruising.
inline constexpr f32 kFractureHealthFraction = 0.5f;

// The base inflict chance from the fraction of max-health a hit removed (a rough
// model of the design's per-type source thresholds).
f64 injuryBaseChance(InjuryType type, f32 healthFractionRemoved);

// Rolls an injury: immune at non-negative onyx; otherwise `baseChance × |onyx|/100`
// through the RNG (§8). Returns whether it was inflicted. Does NOT call
// syncInjuryEffects — caller must do so after this returns true.
bool rollInjury(Injuries& injuries, InjuryType type, BodyPart part, f64 baseChance,
                f32 onyxResonance, core::Rng& rng);

// Aggravation (docs/FOLLOWERS.md §2, docs/STATS.md §5): a wound landing on
// an already-wounded body risks death or a worse wound. Rolled on the
// injuries carried BEFORE the new wound: none = no aggravation AND no
// draw (the random stream stays untouched). The death roll comes first,
// at aggravationDeathChancePerSeverity × (worst severity carried + 1);
// then the worse-wound roll at aggravationWorseChance. Death is never
// instant: the caller knocks the actor out (gameplay::knockOut), and he
// dies of the unconscious clock unless stabilized (docs/STATS.md §4).
enum class Aggravation : u8 { None, WorseInjury, Death };
Aggravation rollAggravation(const Injuries& carried, core::Rng& rng,
                            const StatsTuningForm& tuning);

// A hit's whole injury roll: rollInjury, then — when the wound landed on
// an already-wounded body — rollAggravation. A worse wound is applied
// here (the new wound one rank up, addInjury); Death is returned for the
// caller to knock the actor out. `inflicted` = a wound was added (the
// caller then runs syncInjuryEffects).
struct InjuryRoll {
    bool inflicted { false };
    Aggravation aggravation { Aggravation::None };
};
InjuryRoll inflictInjury(Injuries& injuries, InjuryType type, BodyPart part,
                         f64 baseChance, f32 onyxResonance, core::Rng& rng,
                         const StatsTuningForm& tuning);

// Recovers injuries over `restHours` of Rest: counts each timer down; when a rank
// elapses the severity drops one (the injury clears below light).
void recoverInjuries(Injuries& injuries, f32 restHours);

// Pre-register the internal injury effect tag. Call once at startup.
void registerInjuryTags(GameplayTagRegistry& tags);

} // namespace gameplay
