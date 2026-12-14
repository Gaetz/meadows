#include "gameplay/actors/CharacterTick.hpp"

#include "gameplay/stats/CharacterStats.hpp"

#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/ability/Tags.hpp"
#include "gameplay/stats/LifeState.hpp"
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/Damage.hpp"
#include "gameplay/stats/GameTime.hpp"
#include "gameplay/stats/Injuries.hpp"
#include "gameplay/stats/Resonance.hpp"
#include "gameplay/stats/ResonanceDecays.hpp"
#include "gameplay/stats/StatusBuildup.hpp"
#include "gameplay/stats/Survival.hpp"

namespace gameplay {

void tickCharacter(ecs::Entity entity, f32 dt, f64 gameDt,
                   const CharacterTickContext& ctx,
                   const StatModifiers& equipmentMods) {
    GameTimeTickArgs args = gameTimeArgsFor(entity, ctx);
    AttributeSet& vitals = args.vitals;
    AbilitySystem& system = args.system;
    CombatState& combat = args.combat;

    // Stagger / paralysis / crit-window / shaken timers decay in real time.
    tickTimedStates(combat, system, dt, ctx.tags);

    // Resonance effects about to expire leave their decay behind — before
    // the tick removes them.
    registerExpiringDecays(system, args.resoDecays, dt, EffectClock::RealTime);

    // Tick real-time GAS effects (cooldowns, duration effects, tag expiry).
    tickEffects(vitals, system, dt, ctx.tags);

    const StatModifiers mods = recomputeCharacter(args, equipmentMods);

    // Real-time status buildup: DoT, decay, status triggers.
    const BuildupTickResult br =
        tickBuildup(args.buildup, system, dt, ctx.tags, ctx.tuning);

    // Buildup consequences (DoT drains, bleed burst, status triggers, lethal
    // zeroing + life-state sync) — the ONE shared implementation with the
    // time-skip path. The return (died) is not consumed
    // here: the health regen it would guard is gated by the State.Dead tag
    // this call just synced (tickGameTime's isDead gate).
    applyBuildupResult(args, br, mods);

    // Real-time regen (posture while not staggered NOR in the critical
    // window — posture must sit at 0 for the whole window; energy always).
    if (combat.staggerSeconds <= 0.0f && combat.critWindowSeconds <= 0.0f) {
        const f32 maxP = currentValueOf(system, attr("maxPosture"));
        const f32 regen = currentValueOf(system, attr("postureRegen"));
        combat.posture = std::min(maxP, combat.posture + regen * dt);
    }
    {
        // §2.9 execution calc: rate-driven regen (dynamic captured magnitude +
        // gates) — no static EffectForm can express this; fills BaseValue.
        const f32 maxE = currentValueOf(system, attr("maxEnergy"));
        const f32 regen = currentValueOf(system, attr("energyRegen"));
        // Post-spend recharge delay: spending energy pauses regen for a beat
        // (set in applyEffect). Count it down; only regen once it elapses.
        if (system.energyRegenDelay > 0.0f) {
            system.energyRegenDelay = std::max(0.0f, system.energyRegenDelay - dt);
        } else {
            // STATS.md §4: energy regen halves while the guard is up
            // (holding the parry is effortful, turtling starves you).
            f32 rate = regen;
            if (const auto blocking = ctx.tags.find(tags::Blocking);
                blocking && system.tags.has(*blocking)) {
                rate *= ctx.tuning.combat.blockEnergyRegenFactor;
            }
            vitals.energy = std::min(maxE, vitals.energy + rate * dt);
        }

        // Exhaustion gate: energy-costed abilities (dodge, attack, sprint) carry
        // blockedTag=State.Exhausted, so tryActivate rejects them while out of
        // energy. Shared here so enemies gate too (hysteresis lives in the
        // helper). Threshold is a constant for now (not yet a tuning field).
        updateExhaustion(vitals, system, ctx.tags);
    }

    // Game-time: health/essence regen, survival decay, drug expiry, injury recovery.
    tickGameTime(args, gameDt, mods);
}

GameTimeTickArgs gameTimeArgsFor(ecs::Entity entity,
                                 const CharacterTickContext& ctx) {
    return { entity.get_mut<CoreAttributes>(),
             entity.get_mut<AttributeSet>(),
             entity.get_mut<AbilitySystem>(),
             entity.get_mut<CombatState>(),
             entity.get_mut<StatusBuildup>(),
             entity.get_mut<Survival>(),
             entity.get_mut<Injuries>(),
             entity.get_mut<Resonance>(),
             entity.get_mut<ResonanceDecays>(),
             ctx.derived,
             ctx.tags,
             ctx.tuning, ctx.rng };
}

GameTimeResult waitCharacter(ecs::Entity entity, GameClock& clock,
                             f32 hours, const CharacterTickContext& ctx,
                             const StatModifiers& equipmentMods) {
    GameTimeTickArgs args = gameTimeArgsFor(entity, ctx);
    return waitGameTime(clock, args, hours, equipmentMods);
}

GameTimeResult sleepCharacter(ecs::Entity entity, GameClock& clock,
                              f32 hours, const CharacterTickContext& ctx,
                              const StatModifiers& equipmentMods) {
    GameTimeTickArgs args = gameTimeArgsFor(entity, ctx);
    return sleepGameTime(clock, args, hours, equipmentMods);
}

UnconsciousSkip waitOutUnconscious(ecs::Entity entity, GameClock& clock,
                                   const CharacterTickContext& ctx,
                                   const StatModifiers& equipmentMods,
                                   f32 maxHours) {
    constexpr f32 kStepHours = 0.25f; // hand-tuned: the skip's resolution
    const auto state = [&] { return lifeState(entity.get<CombatState>()); };
    UnconsciousSkip skip;
    while (skip.hours < maxHours && isDown(state())) {
        waitCharacter(entity, clock, kStepHours, ctx, equipmentMods);
        skip.hours += kStepHours;
    }
    skip.died = state() == LifeState::Dead;
    return skip;
}

void initializeActorStats(ecs::Entity entity,
                          const CharacterTickContext& ctx,
                          const StatModifiers& equipmentMods) {
    GameTimeTickArgs args = gameTimeArgsFor(entity, ctx);
    AttributeSet& vitals = args.vitals;
    AbilitySystem& system = args.system;
    CombatState& combat = args.combat;

    // Sync initial injury GAS effects.
    syncInjuryEffects(args.injuries, system, vitals, ctx.tags);

    // Sync initial survival GAS effects.
    updateSurvivalEffects(args.survival, system, vitals, ctx.tags, ctx.tuning);

    const StatModifiers mods = recomputeCharacter(args, equipmentMods);

    // Restore vitals to full, then recompute once more so derived stats are
    // consistent with the new maxima.
    for (const VitalPair& vital : kVitals) {
        setBaseValue(vitals, attr(vital.value),
                     currentValueOf(system, attr(vital.max)));
    }
    recomputeStats(args.core, vitals, args.resonance, system, ctx.derived, &mods);
    combat.posture = currentValueOf(system, attr("maxPosture"));

    // Health is full: the life state stands him up.
    updateLifeState(system, ctx.tags, combat);
}

} // namespace gameplay
