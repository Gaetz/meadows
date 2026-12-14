#include "gameplay/stats/Damage.hpp"

#include <algorithm>

#include "gameplay/combat/Combat.hpp"    // updateLifeState
#include "engine/core/Rng.hpp"
#include "gameplay/stats/CharacterStats.hpp" // recomputeStats

namespace gameplay {

const char* damageTypeName(DamageType type) {
    if (static_cast<size_t>(type) >= std::size(kDamageTypes)) {
        return "Unknown";
    }
    return damageTraits(type).name;
}

DamageType dominantDamageType(const DamageEvent& event) {
    f32 summed[std::size(kDamageTypes)] = {};
    for (const DamageChannel& channel : event.channels) {
        summed[static_cast<size_t>(channel.type)] += channel.amount;
    }
    DamageType dominant = DamageType::Slash;
    f32 best = 0.0f;
    for (size_t i = 0; i < std::size(kDamageTypes); ++i) {
        if (summed[i] > best) { // strict: the first type keeps a tie
            best = summed[i];
            dominant = static_cast<DamageType>(i);
        }
    }
    return dominant;
}

void killOutright(StatBlock& target, const GameplayTagRegistry& tags,
                  const DerivedStatRegistry& derived,
                  const StatsTuningForm& tuning) {
    // Every physical channel at once, at a magnitude no armor stack can
    // mitigate away — the normal pipeline does the rest (health to 0,
    // life state, the caller's OnDeath machinery).
    DamageEvent lethal;
    lethal.channels = { { DamageType::Slash, 1.0e7f },
                        { DamageType::Blunt, 1.0e7f },
                        { DamageType::Pierce, 1.0e7f } };
    applyDamage(target, lethal, tags, derived, nullptr, tuning);
    killActor(target.system, tags, target.combat);
}

f32 fallDamage(f32 fallHeight, const StatsTuningForm& tuning) {
    if (fallHeight < tuning.fallMinHeight) {
        return 0.0f;
    }
    return (fallHeight - tuning.fallMinHeight) * tuning.fallDamagePerMeter;
}

namespace {
// The percentage mitigation (armor for physical, resistance for elemental) for a
// channel, read from the recomputed overlay.
f32 mitigationPercent(const AbilitySystem& system, DamageType type) {
    return currentValueOf(system, attr(damageTraits(type).mitigationAttr));
}
} // namespace

DamageResult applyDamage(StatBlock& target, const DamageEvent& event,
                         const GameplayTagRegistry& tags,
                         const DerivedStatRegistry& derived,
                         const StatModifiers* extra, const StatsTuningForm& tuning) {
    const AbilitySystem& sys = target.system;
    const auto cur = [&](const char* name) { return currentValueOf(sys, attr(name)); };

    // A target already broken (critical window running) cannot break again:
    // its posture sits at 0 and a re-break would restart the stagger and the
    // window on every hit — a stun-lock until death.
    const bool alreadyBroken = target.combat.critWindowSeconds > 0.0f;
    const auto downedTag = tags.find(tags::Downed);
    const bool wasDowned = downedTag && sys.tags.has(*downedTag);

    // Per channel: flat reduction (defense / will, capped at 25 + attr % of the
    // raw amount) then percentage reduction (armor / resistance, 0..100%).
    // The critical execution skips all of it (below).
    f32 totalHealth = 0.0f;
    if (event.mitigation == Mitigation::None) {
        for (const DamageChannel& ch : event.channels) {
            totalHealth += ch.amount;
        }
    } else if (!event.critical) {
        for (const DamageChannel& ch : event.channels) {
            const bool physical = damageTraits(ch.type).physical;
            const f32 flatStat = physical ? cur("defense") : cur("will");
            const f32 capAttr = physical ? cur("constitution") : cur("ego");
            const f32 flatCap =
                (tuning.flatMitigationCapBase + capAttr) / 100.0f * ch.amount;
            const f32 flat = std::min(flatStat, flatCap);
            const f32 afterFlat = std::max(0.0f, ch.amount - flat);
            // Negative resistance = vulnerability: it amplifies the hit (e.g. iron
            // armor conducts electricity). Floor at -100% so the worst case is ×2.
            f32 percent = std::clamp(mitigationPercent(sys, ch.type), -100.0f, 100.0f);
            // Penetration eats POSITIVE protection only — it
            // never turns a vulnerability into a bigger one.
            const f32 pen =
                physical ? event.armorPenetration : event.resistPenetration;
            if (percent > 0.0f && pen > 0.0f) {
                percent = std::max(0.0f, percent - pen);
            }
            totalHealth += afterFlat * (1.0f - percent / 100.0f);
        }
    }

    // The critical execution (docs/STATS.md §4): criticalSensitivity% of
    // the target's max health PLUS the raw channels × the attacker's
    // multiplier, no mitigation at all. Fired by the attack site (a heavy
    // on a target in its critical window; a bleed burst = no channels,
    // multiplier 1).
    if (event.critical) {
        const f32 sensitivity = std::max(0.0f, cur("criticalSensitivity"));
        f32 raw = 0.0f;
        for (const DamageChannel& ch : event.channels) {
            raw += ch.amount;
        }
        totalHealth = cur("maxHealth") * sensitivity / 100.0f +
                      raw * event.criticalMultiplier;
    } else if (alreadyBroken && event.mitigation == Mitigation::Full) {
        // A prostrate target takes reduced damage from anything but the
        // execution — finishing with the charged heavy is the point.
        totalHealth *= tuning.proneDamageFactor;
    }

    // Deplete health (the resource this execution calculation drains, §6/§2.9).
    const f32 healthBase = baseValueOf(target.vitals, attr("health")).value_or(0.0f);
    setBaseValue(target.vitals, attr("health"), std::max(0.0f, healthBase - totalHealth));

    // Finishing (docs/STATS.md §4): a hit that lands on an unconscious
    // actor kills him — nothing else about it matters any more.
    if (wasDowned && totalHealth > 0.0f) {
        recomputeStats(target.core, target.vitals, target.system, derived, extra);
        killActor(target.system, tags, target.combat);
        DamageResult finished;
        finished.healthDamage = totalHealth;
        return finished;
    }

    // Deplete posture (combat resource).
    target.combat.posture = std::max(0.0f, target.combat.posture - event.postureAmount);

    // A hit interrupts Rest (§5): injury/resonance recovery restarts after sleep.
    if (totalHealth > 0.0f || event.postureAmount > 0.0f) {
        target.combat.restSeconds = 0.0f;
    }

    recomputeStats(target.core, target.vitals, target.system, derived, extra);

    DamageResult result;
    result.healthDamage = totalHealth;
    result.postureDamage = event.postureAmount;

    // Posture break → knocked down (docs/STATS.md §4): posture SITS at 0 for
    // critWindowSeconds (updateCritWindow refills it on expiry) and the
    // target is open to the critical execution. It can't act for the whole
    // window plus the time it takes to get back up.
    if (alreadyBroken) {
        // No break, no Shaken: the window runs its course (or a critical
        // ends it, resolveMeleeStrike).
    } else if (target.combat.posture <= 0.0f && event.postureAmount > 0.0f) {
        result.staggered = true;
        grantTimedState(target.combat, target.system, tags, TimedState::Staggered,
                        tuning.critWindowSeconds + tuning.getUpSeconds,
                        Grant::Overwrite);
        grantTimedState(target.combat, target.system, tags, TimedState::CriticalWindow,
                        tuning.critWindowSeconds, Grant::Overwrite);
    } else if (event.postureAmount >
               (tuning.shakenThresholdBase + cur("constitution")) / 100.0f *
                   currentValueOf(target.system, attr("maxPosture"))) {
        // A heavy posture hit that does NOT break still rattles: brief
        // State.Shaken debuff (the break is strictly worse, so no stack).
        grantTimedState(target.combat, target.system, tags, TimedState::Shaken,
                        tuning.shakenSeconds, Grant::Overwrite);
    }

    updateLifeState(target.system, tags, &target.combat); // health 0 → down
    return result;
}

void grantTimedState(CombatState& combat, AbilitySystem& system,
                     const GameplayTagRegistry& tags, TimedState state,
                     f32 seconds, Grant grant) {
    const TimedStateTraits& row = kTimedStates[static_cast<size_t>(state)];
    f32& timer = combat.*row.timer;
    const bool wasRunning = timer > 0.0f;
    timer = grant == Grant::Extend ? std::max(timer, seconds) : seconds;
    // Tags are ref-counted and tickTimedState removes the tag ONCE on
    // expiry: a re-grant while the timer runs must not add it again, or
    // the state outlives its timer forever.
    if (wasRunning || timer <= 0.0f) {
        return;
    }
    if (const auto tag = tags.find(row.tag)) {
        system.tags.add(*tag, tags);
    }
}

namespace {
// The one expiry path (elapsed or ended early): zero, side effect, untag.
void expireTimedState(CombatState& combat, AbilitySystem& system,
                      const GameplayTagRegistry& tags, const TimedStateTraits& row) {
    combat.*row.timer = 0.0f;
    if (row.onExpire == OnExpire::RefillPosture) {
        combat.posture = currentValueOf(system, attr("maxPosture"));
    }
    if (const auto tag = tags.find(row.tag)) {
        system.tags.remove(*tag, tags);
    }
}

void tickTimedState(CombatState& combat, AbilitySystem& system, f32 dt,
                    const GameplayTagRegistry& tags, const TimedStateTraits& row) {
    f32& timer = combat.*row.timer;
    if (timer <= 0.0f) {
        return;
    }
    timer -= dt;
    if (timer <= 0.0f) {
        expireTimedState(combat, system, tags, row);
    }
}
} // namespace

void endTimedState(CombatState& combat, AbilitySystem& system,
                   const GameplayTagRegistry& tags, TimedState state) {
    const TimedStateTraits& row = kTimedStates[static_cast<size_t>(state)];
    if (combat.*row.timer > 0.0f) {
        expireTimedState(combat, system, tags, row);
    }
}

void tickTimedStates(CombatState& combat, AbilitySystem& system, f32 dt,
                     const GameplayTagRegistry& tags) {
    for (const TimedStateTraits& row : kTimedStates) {
        tickTimedState(combat, system, dt, tags, row);
    }
}

void updateStagger(CombatState& combat, AbilitySystem& system, f32 dt,
                   const GameplayTagRegistry& tags) {
    tickTimedState(combat, system, dt, tags,
                   kTimedStates[static_cast<size_t>(TimedState::Staggered)]);
}

void updateParalysis(CombatState& combat, AbilitySystem& system, f32 dt,
                     const GameplayTagRegistry& tags) {
    tickTimedState(combat, system, dt, tags,
                   kTimedStates[static_cast<size_t>(TimedState::Paralyzed)]);
}

void updateCritWindow(CombatState& combat, AbilitySystem& system, f32 dt,
                      const GameplayTagRegistry& tags) {
    tickTimedState(combat, system, dt, tags,
                   kTimedStates[static_cast<size_t>(TimedState::CriticalWindow)]);
}

void updateShaken(CombatState& combat, AbilitySystem& system, f32 dt,
                  const GameplayTagRegistry& tags) {
    tickTimedState(combat, system, dt, tags,
                   kTimedStates[static_cast<size_t>(TimedState::Shaken)]);
}

namespace {

bool holds(const AbilitySystem& system, const GameplayTagRegistry& tags,
           std::string_view name) {
    const auto tag = tags.find(name);
    return tag && system.tags.has(*tag);
}

} // namespace

bool knockOut(StatBlock& target, const GameplayTagRegistry& tags) {
    if (holds(target.system, tags, tags::Downed) ||
        holds(target.system, tags, tags::Dead)) {
        return false;
    }
    // The pipeline's own terminal write (reflected BaseValue + recompute:
    // updateLifeState reads CURRENT), then the single life-state derive.
    setBaseValue(target.vitals, attr("health"), 0.0f);
    recomputeCurrent(target.vitals, target.system);
    updateLifeState(target.system, tags, &target.combat);
    return true;
}

bool stabilize(StatBlock& target, const GameplayTagRegistry& tags,
               const StatsTuningForm& tuning) {
    if (!holds(target.system, tags, tags::Downed) ||
        holds(target.system, tags, tags::Dead) ||
        holds(target.system, tags, tags::Stabilized)) {
        return false;
    }
    const auto stabilized = tags.find(tags::Stabilized);
    if (!stabilized) {
        return false;
    }
    target.system.tags.add(*stabilized, tags);
    const f32 minutes = std::max(
        tuning.stabilizeWakeMinutesMin,
        tuning.stabilizeWakeMinutesBase -
            target.core.constitution * tuning.stabilizeWakeMinutesPerConstitution);
    target.combat.wakeHours = minutes / 60.0f;
    target.combat.unconsciousHours = 0.0f;
    target.combat.selfStabilizeRollHours = 0.0f;
    return true;
}

UnconsciousEvent tickUnconscious(StatBlock& target, f64 gameDt,
                                 core::Rng* rng,
                                 const GameplayTagRegistry& tags,
                                 const StatsTuningForm& tuning) {
    if (!holds(target.system, tags, tags::Downed) ||
        holds(target.system, tags, tags::Dead)) {
        return UnconsciousEvent::None;
    }
    CombatState& combat = target.combat;
    const f32 hours = static_cast<f32>(gameDt / 3600.0);
    if (combat.wakeHours > 0.0f) {
        combat.wakeHours -= hours;
        if (combat.wakeHours > 0.0f) {
            return UnconsciousEvent::None;
        }
        // §2.9 execution calculation: the pipeline's own terminal write
        // (reflected BaseValue + recompute), then the life-state derive
        // drops Downed / Stabilized and the clocks (health > 0).
        setBaseValue(target.vitals, attr("health"), 1.0f);
        recomputeCurrent(target.vitals, target.system);
        updateLifeState(target.system, tags, &combat);
        grantTimedState(combat, target.system, tags, TimedState::Staggered,
                        tuning.wakeGetUpSeconds, Grant::Extend);
        return UnconsciousEvent::Woke;
    }
    const f64 chance = static_cast<f64>(target.core.constitution *
                                        tuning.selfStabilizeChancePerConstitution);
    // One self-stabilization roll (the seeded engine RNG, §8), which also
    // sets the next one; a success stops the death clock and starts the
    // wake clock.
    const auto rollSelfStabilize = [&] {
        combat.selfStabilizeRollHours = std::max(tuning.selfStabilizeRollHours, 1.0e-3f);
        return rng && rng->chance(chance) && stabilize(target, tags, tuning);
    };
    f32 left = hours;
    if (combat.unconsciousHours <= 0.0f) {
        // First tick down: arm the death clock and roll the fall; the
        // clock starts next tick.
        combat.unconsciousHours =
            target.core.constitution * tuning.unconsciousHoursPerConstitution;
        if (rollSelfStabilize()) {
            return UnconsciousEvent::None;
        }
        left = 0.0f;
    }
    // Walk the tick event by event: the next roll, or death when the
    // clock runs out first. A roll on death's instant comes first: a tie
    // goes to life.
    for (;;) {
        if (combat.unconsciousHours < combat.selfStabilizeRollHours) {
            if (combat.unconsciousHours > left) {
                combat.unconsciousHours -= left;
                combat.selfStabilizeRollHours -= left;
                return UnconsciousEvent::None;
            }
            break;
        }
        if (combat.selfStabilizeRollHours > left) {
            combat.unconsciousHours -= left;
            combat.selfStabilizeRollHours -= left;
            return UnconsciousEvent::None;
        }
        const f32 step = combat.selfStabilizeRollHours;
        combat.unconsciousHours -= step;
        left -= step;
        if (rollSelfStabilize()) {
            return UnconsciousEvent::None;
        }
    }
    killActor(target.system, tags, combat);
    return UnconsciousEvent::Died;
}

} // namespace gameplay
