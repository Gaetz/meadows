#include "gameplay/stats/CharacterStats.hpp"

#include <iterator>

#include "engine/ecs/World.hpp"
#include "gameplay/ability/GameplayEffects.hpp" // recomputeCurrent
#include "gameplay/stats/CoreAttributes.hpp"    // kPrimaryChannels
#include "gameplay/stats/Damage.hpp"            // CombatState
#include "gameplay/stats/EquipmentStats.hpp"    // kAttributeEndurances
#include "gameplay/stats/Injuries.hpp"          // Injuries
#include "gameplay/stats/Resonance.hpp"
#include "gameplay/stats/StatusBuildup.hpp"
#include "gameplay/stats/Survival.hpp"

namespace gameplay {

void registerStatsComponents(ecs::World& world) {
    world.registerComponent<CoreAttributes>();  // reflected: base values serialize
    world.registerComponent<Resonance>();       // reflected: hidden phase stat
    world.registerComponent<Survival>();        // reflected: hunger / thirst
    world.registerComponent<StatusBuildup>();   // reflected: status accumulators
    world.handle().component<CombatState>();     // runtime: posture / stagger
    world.handle().component<Injuries>();        // runtime: body-part injuries
}

namespace {

// Σ of the BASE values of a primary's three attributes.
f32 primarySum(const StatView& v, const PrimaryChannel& channel) {
    f32 sum = 0.0f;
    for (const char* attribute : channel.attributes) {
        sum += v.base(attribute);
    }
    return sum;
}

} // namespace

void registerCoreDerivedStats(DerivedStatRegistry& registry,
                              const GameTuning& tuning) {
    const reflect::TypeInfo* core = &CoreAttributes::staticTypeInfo();
    const GameTuning t = tuning; // captured by each calculator (§5)

    // Primary maxima = Σ(linked attributes) × t.stats.attributeToMax (docs/STATS.md §1).
    // They read the attributes' BASE (starting/leveled) value, NOT the current one
    // — a temporary attribute change (Resonance, buffs) does not move the max; only
    // Resonance's % does (§2). The Resonance offset still flows into the secondary
    // stats below, which read the CURRENT value (so Resonance weakens them).
    //
    // maxHealth carries the DOCUMENTED balance override (STATS.md: derived
    // value = `override ?? formula`): an ActorForm authoring a POSITIVE
    // maxHealth pins the max past the humanoid formula (the Spawner seeds
    // maxHealthOverride); 0 = the attribute formula (the Player: his max
    // progresses with attributes). Resonance's % and other effect
    // modifiers still apply AFTER, per the documented order.
    registry.add({ attr("maxHealth"), core, [t](const StatView& v) {
        const f32 authored = v.base("maxHealthOverride");
        if (authored > 0.0f) {
            return authored; // balance override wins over the formula
        }
        return primarySum(v, kPrimaryChannels[0]) * t.stats.attributeToMax;
    } });
    for (size_t i = 1; i < std::size(kPrimaryChannels); ++i) {
        const PrimaryChannel& channel = kPrimaryChannels[i];
        registry.add({ attr(channel.max), core, [t, &channel](const StatView& v) {
            return primarySum(v, channel) * t.stats.attributeToMax;
        } });
    }

    // Defensive stats (docs/STATS.md §3).
    const f32 m = t.stats.mitigationPerAttribute;
    registry.add({ attr("defense"), core,
                   [m](const StatView& v) { return m * v.get("constitution"); } });
    // Per-type armor / resistance = m · <source attribute> (docs/STATS.md §3),
    // the pairing read from kDamageTypes. Each formula depends only on a
    // primary attribute, so their registration order is irrelevant.
    for (const DamageTypeTraits& row : kDamageTypes) {
        const char* source = row.sourceAttr;
        registry.add({ attr(row.mitigationAttr), core,
                       [m, source](const StatView& v) { return m * v.get(source); } });
    }
    registry.add({ attr("will"), core, [t](const StatView& v) {
        return t.stats.willBase + v.get("ego") * t.stats.willPerEgo;
    } });
    // Vitality: reduces a status's ongoing damage by % (docs/STATS.md §3).
    // Formula: min(1 + alacrity/4, 25 + alacrity) expressed as a percentage.
    registry.add({ attr("vitality"), core, [](const StatView& v) {
        const f32 a = v.get("alacrity");
        return std::min(1.0f + a / 4.0f, 25.0f + a);
    } });
    // maxPosture is a secondary stat: it reads the CURRENT alacrity
    // (no Resonance % applies to it, unlike the primary maxima).
    registry.add({ attr("maxPosture"), core, [t](const StatView& v) {
        return t.stats.basePosture + v.get("alacrity") * t.stats.posturePerAlacrity;
    } });
    registry.add({ attr("postureRegen"), core, [t](const StatView& v) {
        return t.stats.postureRegenBase + v.get("alacrity") * t.stats.postureRegenPerAlacrity;
    } });
    registry.add({ attr("energyRegen"), core, [t](const StatView& v) {
        return t.stats.energyRegenBase + v.get("alacrity") * t.stats.energyRegenPerAlacrity;
    } });
    // Seconds energy regen stays paused after a spend (armed in applyEffect).
    registry.add({ attr("energyRegenDelay"), core, [t](const StatView& v) {
        return std::max(t.stats.energyRegenDelayMin,
                        t.stats.energyRegenDelayBase -
                            v.get("alacrity") * t.stats.energyRegenDelayPerAlacrity);
    } });
    registry.add({ attr("healthRegen"), core, [t](const StatView& v) {
        return v.get("grace") * t.stats.healthRegenPerGrace;
    } });
    registry.add({ attr("essenceRegen"), core, [t](const StatView& v) {
        return t.stats.essenceRegenBase + v.get("insight") * t.stats.essenceRegenPerInsight;
    } });
    registry.add({ attr("criticalSensitivity"), core, [t](const StatView& v) {
        return t.stats.critSensBase - v.get("constitution") * t.stats.critSensPerConstitution;
    } });

    // Offensive stats (docs/STATS.md §3) — consumed by
    // weaponDamageEvent (attack folded into the strongest physical
    // channel, pens carried on the DamageEvent) and applyDamage (crit).
    registry.add({ attr("attack"), core, [t](const StatView& v) {
        return t.stats.attackBase + v.get("strength");
    } });
    registry.add({ attr("criticalDamage"), core, [t](const StatView& v) {
        return t.stats.critDamageBase +
               v.get("dexterity") * t.stats.critDamagePerDexterity;
    } });
    // Multiplier on a weapon's posture damage (weaponDamageEvent).
    registry.add({ attr("postureDamageScale"), core, [t](const StatView& v) {
        return 1.0f + (v.get("strength") - t.stats.postureDamageStrengthPivot) *
                          t.stats.postureDamagePerStrength / 100.0f;
    } });
    registry.add({ attr("armorPenetration"), core, [t](const StatView& v) {
        return std::max(0.0f,
                        (v.get("alacrity") - t.stats.penetrationAttributePivot) *
                            t.stats.armorPenPerAlacrity);
    } });
    registry.add({ attr("resistPenetration"), core, [t](const StatView& v) {
        return std::max(0.0f,
                        (v.get("insight") - t.stats.penetrationAttributePivot) *
                            t.stats.resistPenPerInsight);
    } });

    // Endurance = the per-type status-buildup threshold (docs/STATS.md §3):
    // dexterity → poison/bleed, alacrity → mental/disease, perception → curse/death.
    for (const AttributeEndurance& row : kAttributeEndurances) {
        registry.add({ attr(row.stat), core, [t, &row](const StatView& v) {
            return t.stats.enduranceBase + v.get(row.attribute) * t.stats.endurancePerAttribute;
        } });
    }
    // Elemental endurance = enduranceBase + matching resistance (docs/STATS.md §3).
    // Reads the resist* derived stat (not the raw attribute) so equipment armor
    // propagates: a fire-resistant coat also resists ignition, and iron's negative
    // lightning resistance makes electrocution *easier*. For a bare actor this is a
    // no-op (resistFire base = m·charisma). resist* are registered above, so their
    // current is ready when pass 2 evaluates these (registration order).
    registry.add({ attr("enduranceIgnition"), core, [t](const StatView& v) {
        return t.stats.enduranceBase + v.get("resistFire");
    } });
    registry.add({ attr("enduranceGlaciation"), core, [t](const StatView& v) {
        return t.stats.enduranceBase + v.get("resistCold");
    } });
    registry.add({ attr("enduranceElectrocution"), core, [t](const StatView& v) {
        return t.stats.enduranceBase + v.get("resistLightning");
    } });

    // Movement speed (docs/STATS.md §3) — minimal, so leg-injury speed maluses
    // have a target; full utility/encumbrance is a later pass.
    registry.add({ attr("movementSpeed"), core, [](const StatView& v) {
        return 90.0f + v.get("alacrity") + v.get("strength");
    } });

    // Sneak speed (docs/STATS.md §3) — the crouched jog, in movementSpeed
    // units; encumbrance and leg injuries fold onto it like movementSpeed.
    registry.add({ attr("sneakSpeed"), core, [t](const StatView& v) {
        return t.stats.sneakSpeedBase + v.get("alacrity") * t.stats.sneakSpeedPerAlacrity +
               v.get("dexterity") * t.stats.sneakSpeedPerDexterity +
               v.get("grace") * t.stats.sneakSpeedPerGrace;
    } });

    // Stealth (docs/STATS.md §3, discrétion) — the thief's side of a
    // pickpocket roll (gameplay::pickpocketChance).
    registry.add({ attr("stealth"), core, [](const StatView& v) {
        return (v.get("dexterity") + v.get("alacrity")) * 0.5f;
    } });

    // Acceleration (docs/STATS.md §3) — the movement speed *ramp*: celerity
    // (alacrity) governs how fast you reach movementSpeed. Encumbrance
    // penalties fold onto both as ×-modifiers (EquipmentStats).
    registry.add({ attr("acceleration"), core, [](const StatView& v) {
        return 90.0f + v.get("alacrity") * 2.0f;
    } });

    // Utility stats (docs/STATS.md §3). Both read CURRENT
    // values so buffs/injuries move them live (a fortify-carry effect works
    // out of the box).
    registry.add({ attr("maxEncumbrance"), core, [t](const StatView& v) {
        return t.stats.encumbranceBase +
               v.get("strength") * t.stats.encumbrancePerStrength +
               v.get("constitution") * t.stats.encumbrancePerConstitution;
    } });
    registry.add({ attr("jumpPower"), core, [](const StatView& v) {
        return 80.0f + v.get("grace") + v.get("dexterity") +
               v.get("strength") * 2.0f;
    } });
}

void recomputeStats(const CoreAttributes& core, const AttributeSet& vitals,
                    AbilitySystem& system, const DerivedStatRegistry& derived,
                    const StatModifiers* extra) {
    const AttrSetRef sets[] = {
        { &CoreAttributes::staticTypeInfo(), &core },
        { &AttributeSet::staticTypeInfo(), &vitals },
    };
    recomputeCurrent(system, sets, &derived, extra);
}

void recomputeStats(const CoreAttributes& core, const AttributeSet& vitals,
                    const Resonance& resonance,
                    AbilitySystem& system, const DerivedStatRegistry& derived,
                    const StatModifiers* extra) {
    const AttrSetRef sets[] = {
        { &CoreAttributes::staticTypeInfo(), &core   },
        { &AttributeSet::staticTypeInfo(),   &vitals },
        { &Resonance::staticTypeInfo(),      &resonance },
    };
    recomputeCurrent(system, sets, &derived, extra);
}

} // namespace gameplay
