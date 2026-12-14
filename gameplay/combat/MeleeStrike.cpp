#include "gameplay/combat/MeleeStrike.hpp"

#include "engine/core/Rng.hpp"
#include "gameplay/cue/GameplayCues.hpp"
#include "gameplay/event/EventBus.hpp"
#include "gameplay/stats/Injuries.hpp"
#include "gameplay/stats/StatusBuildup.hpp"

namespace gameplay {

namespace {

// A landed physical hit can inflict an injury (docs/STATS.md §5): the
// dominant physical channel picks the type — blunt bruises, or fractures
// past half the health bar in one hit; edges cut. Body part fixed at
// Torso until the per-part source tables land ([7+]). Resonance gates
// the roll inside rollInjury (immune at non-negative onyx); a wound on an
// already-wounded body rolls its aggravation (inflictInjury) — a worse
// wound, or a knockout he dies of unless stabilized.
void maybeRollInjury(StatBlock& defender, ecs::Entity defenderEntity,
                     const DamageEvent& event, const DamageResult& result,
                     const StrikeContext& ctx) {
    if (ctx.rng == nullptr || result.healthDamage <= 0.0f ||
        !defenderEntity.is_alive() || !defenderEntity.has<Injuries>()) {
        return;
    }
    f32 edged = 0.0f;
    f32 blunt = 0.0f;
    for (const DamageChannel& channel : event.channels) {
        switch (damageTraits(channel.type).injury) {
        case InjuryClass::Edged: edged += channel.amount; break;
        case InjuryClass::Blunt: blunt += channel.amount; break;
        case InjuryClass::None:  break;
        }
    }
    if (edged <= 0.0f && blunt <= 0.0f) {
        return; // pure elemental hits burn resonance, not flesh
    }
    const f32 maxHealth = currentValueOf(defender.system, attr("maxHealth"));
    const f32 fraction =
        maxHealth > 0.0f ? result.healthDamage / maxHealth : 0.0f;
    const InjuryType type =
        blunt > edged
            ? (fraction > kFractureHealthFraction ? InjuryType::Fracture : InjuryType::Bruise)
            : InjuryType::Cut;
    auto& injuries = defenderEntity.get_mut<Injuries>();
    const InjuryRoll roll = inflictInjury(
        injuries, type, BodyPart::Torso, injuryBaseChance(type, fraction),
        currentValueOf(defender.system, attr("onyx")), *ctx.rng, ctx.tuning);
    if (roll.inflicted) {
        syncInjuryEffects(injuries, defender.system, defender.vitals,
                          ctx.tags);
    }
    if (roll.aggravation == Aggravation::Death) {
        knockOut(defender, ctx.tags);
    }
}

} // namespace

DamageResult resolveStrikeDamage(StatBlock& defender,
                                 ecs::Entity attackerEntity,
                                 ecs::Entity defenderEntity,
                                 const DamageEvent& event,
                                 const Vec3& impact,
                                 const StrikeContext& ctx, bool blocked) {
    const DamageResult result = applyDamage(defender, event, ctx.tags,
                                            ctx.derived, nullptr,
                                            ctx.tuning);
    maybeRollInjury(defender, defenderEntity, event, result, ctx);
    // Weapon status buildup (poison/bleed/ignition…) on hits that got
    // through — a fully negated block leaves no residue. Gated by the
    // defender's endurance inside tryAddBuildup (armor raises it).
    if (!event.buildupType.empty() && event.buildupAmount > 0.0f &&
        result.healthDamage > 0.0f && defenderEntity.is_alive() &&
        defenderEntity.has<StatusBuildup>()) {
        tryAddBuildup(defenderEntity.get_mut<StatusBuildup>(),
                      parseStatusType(event.buildupType),
                      event.buildupAmount, defender.system, ctx.tags);
    }
    // Combat lifecycle events (BOSS-SCRIPTING §1) — quests, cues and
    // brains listen on the bus.
    if (ctx.bus) {
        Event hit;
        hit.kind = eventKind("OnHitTaken");
        hit.source = attackerEntity;
        hit.target = defenderEntity;
        hit.value = result.healthDamage;
        ctx.bus->dispatch(hit);
        if (result.staggered) {
            ctx.bus->dispatch({ eventKind("OnStagger"), attackerEntity,
                                defenderEntity });
        }
    }
    // The LOOK of the exchange — one cue per outcome, resolved
    // through CueForms (data): a block beats a plain hit.
    if (ctx.cues) {
        if (blocked) {
            ctx.cues->emit({ "Cue.Block", impact, result.postureDamage });
        } else {
            // The hit LOOKS like its dominant channel.
            ctx.cues->emit({ str { "Cue.Hit." } +
                                 damageTypeName(dominantDamageType(event)),
                             impact, result.healthDamage });
        }
    }
    return result;
}

StrikeOutcome resolveMeleeStrike(StatBlock& attacker, StatBlock& defender,
                                 ecs::Entity attackerEntity,
                                 ecs::Entity defenderEntity,
                                 DamageEvent event,
                                 const StrikeGeometry& geo,
                                 const StrikeContext& ctx) {
    StrikeOutcome out;
    // Sneak attack: a State.Sneaking
    // attacker striking an UNAWARE defender multiplies every channel and
    // the posture hit (sneakAttackMultiplier — §5 moddable). An unaware
    // defender has no guard up in practice, so the block stage below
    // stays untouched.
    if (geo.targetUnaware) {
        if (const auto sneaking = ctx.tags.find(tags::Sneaking);
            sneaking && attacker.system.tags.has(*sneaking)) {
            out.sneakAttack = true;
            for (DamageChannel& channel : event.channels) {
                channel.amount *= ctx.tuning.combat.sneakAttackMultiplier;
            }
            event.postureAmount *= ctx.tuning.combat.sneakAttackMultiplier;
        }
    }
    // A defender in its critical window eats the critical execution from
    // a charged HEAVY (both camps go through this one path); a light hit
    // only lands reduced damage on the prostrate target (applyDamage).
    if (const auto weakness = ctx.tags.find(tags::CriticalWeakness)) {
        event.critical = event.heavy && defender.system.tags.has(*weakness);
    }
    // A raised guard catches front-cone hits — damage shrinks, the
    // blocked amount runs the guard's POSTURE down instead. A guard
    // raised inside the perfect window parries CLEAN and the ATTACKER's
    // poise pays for the read attack.
    if (const auto blockTag = ctx.tags.find(tags::Blocking);
        blockTag && defender.system.tags.has(*blockTag)) {
        BlockParams block;
        block.defenderFacing = geo.defenderFacing;
        block.defenderPos = geo.defenderPos;
        block.attackerPos = geo.attackerPos;
        block.angleDegrees = ctx.tuning.combat.blockAngleDegrees;
        block.factor = ctx.tuning.combat.blockFactor;
        block.postureFactor = ctx.tuning.combat.blockPostureFactor;
        block.guardSeconds = geo.defenderGuardSeconds;
        block.perfectWindow = ctx.tuning.combat.perfectParryWindow;
        block.defenderEnergy = currentValueOf(defender.system, attr("energy"));
        // STATS.md §4: the empty-guard punish.
        block.emptyGuardPosture =
            currentValueOf(defender.system, attr("maxPosture")) *
            currentValueOf(defender.system, attr("criticalSensitivity")) /
            100.0f;
        out.guard = applyBlock(event, block);
    }
    if (out.guard.perfect) {
        DamageEvent parry;
        parry.postureAmount = ctx.tuning.combat.perfectParryPosture;
        out.riposte = applyDamage(attacker, parry, ctx.tags, ctx.derived,
                                  nullptr, ctx.tuning);
        if (ctx.bus) {
            // source = the parrier, target = the parried.
            ctx.bus->dispatch({ eventKind("OnParried"), defenderEntity,
                                attackerEntity });
            if (out.riposte.staggered) {
                ctx.bus->dispatch({ eventKind("OnStagger"),
                                    defenderEntity, attackerEntity });
            }
        }
        if (ctx.cues) {
            ctx.cues->emit({ "Cue.Parry", geo.impact,
                             ctx.tuning.combat.perfectParryPosture });
        }
        return out; // nothing lands on the defender — clean catch
    }
    out.damage = resolveStrikeDamage(defender, attackerEntity,
                                     defenderEntity, event, geo.impact,
                                     ctx, out.guard.caught);
    out.critical = event.critical;
    if (out.critical) {
        // One execution per posture break: the target gets back up at once
        // (window closed, posture refilled; staggered only while it rises).
        endTimedState(defender.combat, defender.system, ctx.tags,
                      TimedState::CriticalWindow);
        grantTimedState(defender.combat, defender.system, ctx.tags,
                        TimedState::Staggered, ctx.tuning.combat.getUpSeconds,
                        Grant::Overwrite);
    }
    return out;
}

} // namespace gameplay
