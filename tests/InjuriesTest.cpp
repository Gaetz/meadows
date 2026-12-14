#include <doctest/doctest.h>

#include "engine/core/Rng.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/stats/CharacterStats.hpp"
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/Injuries.hpp"
#include "gameplay/stats/StatsTuning.hpp"

using namespace gameplay;

TEST_CASE("injuries: a cut applies its resonance penalty and attribute malus via GAS") {
    GameplayTagRegistry tags;
    registerInjuryTags(tags);
    AttributeSet vitals;
    AbilitySystem sys;
    Injuries injuries;

    addInjury(injuries, InjuryType::Cut, BodyPart::Torso); // light
    addInjury(injuries, InjuryType::Cut, BodyPart::Torso); // -> major (sev 1)
    REQUIRE(injuries.list.size() == 1);
    CHECK(injuries.list[0].severity == 1);

    syncInjuryEffects(injuries, sys, vitals, tags);

    f32 onyxPenalty = 0.0f, constitutionMalus = 0.0f;
    for (const auto& ae : sys.activeEffects) {
        if (ae.attribute == attr("onyx"))        onyxPenalty      += ae.magnitude;
        if (ae.attribute == attr("constitution")) constitutionMalus += ae.magnitude;
    }
    CHECK(onyxPenalty      == doctest::Approx(-2.0f));  // major cut resonance penalty
    CHECK(constitutionMalus == doctest::Approx(-2.0f)); // torso cut attribute malus
}

TEST_CASE("injuries: an unchanged list leaves its effects alone") {
    GameplayTagRegistry tags;
    registerInjuryTags(tags);
    AttributeSet vitals;
    AbilitySystem sys;
    Injuries injuries;

    addInjury(injuries, InjuryType::Fracture, BodyPart::Legs);
    syncInjuryEffects(injuries, sys, vitals, tags);
    const size_t count = sys.activeEffects.size();
    REQUIRE(count >= 3); // onyx + the two speeds
    sys.activeEffects[0].sinceLastTick = 7.0f; // a mark a re-apply would erase

    syncInjuryEffects(injuries, sys, vitals, tags);
    CHECK(sys.activeEffects.size() == count);
    CHECK(sys.activeEffects[0].sinceLastTick == 7.0f);

    // A change re-syncs: the mark goes, the worse injury's effects stand.
    addInjury(injuries, InjuryType::Fracture, BodyPart::Legs);
    syncInjuryEffects(injuries, sys, vitals, tags);
    CHECK(sys.activeEffects[0].sinceLastTick == 0.0f);

    // Healed: nothing left under the tag.
    injuries.list.clear();
    syncInjuryEffects(injuries, sys, vitals, tags);
    CHECK(sys.activeEffects.empty());
}

TEST_CASE("injuries: a leg fracture multiplies movement speed down via GAS") {
    GameplayTagRegistry tags;
    registerInjuryTags(tags);
    AttributeSet vitals;
    AbilitySystem sys;
    Injuries injuries;

    addInjury(injuries, InjuryType::Fracture, BodyPart::Legs); // light -> speed -10%
    syncInjuryEffects(injuries, sys, vitals, tags);

    f32 speedMul = 1.0f;
    f32 sneakMul = 1.0f;
    for (const auto& ae : sys.activeEffects) {
        if (ae.op != ModifierOp::Multiply) {
            continue;
        }
        if (ae.attribute == attr("movementSpeed")) {
            speedMul *= ae.magnitude;
        } else if (ae.attribute == attr("sneakSpeed")) {
            sneakMul *= ae.magnitude;
        }
    }
    CHECK(speedMul == doctest::Approx(0.9f));
    CHECK(sneakMul == doctest::Approx(0.9f)); // crouched pace limps too
}

TEST_CASE("injuries: maluses flow through the recompute") {
    GameplayTagRegistry tags;
    registerInjuryTags(tags);
    CoreAttributes core; // constitution 6
    AttributeSet vitals;
    AbilitySystem sys;
    Injuries injuries;

    addInjury(injuries, InjuryType::Cut, BodyPart::Torso); // constitution -1
    syncInjuryEffects(injuries, sys, vitals, tags);

    const AttrSetRef sets[] = {
        { &CoreAttributes::staticTypeInfo(), &core },
        { &AttributeSet::staticTypeInfo(),   &vitals },
    };
    recomputeCurrent(sys, sets, nullptr);
    CHECK(currentValueOf(sys, attr("constitution")) == doctest::Approx(5.0f)); // 6-1
}

TEST_CASE("injuries: inflict is gated by resonance-resistance (onyx >= 0 -> immune)") {
    core::Rng rng(1);
    Injuries injuries;
    CHECK_FALSE(rollInjury(injuries, InjuryType::Cut, BodyPart::Arms, 1.0, 0.0f, rng));
    CHECK(injuries.list.empty());
    CHECK(rollInjury(injuries, InjuryType::Cut, BodyPart::Arms, 1.0, -100.0f, rng));
    CHECK(injuries.list.size() == 1);
}

TEST_CASE("injuries: base chance follows the per-type health thresholds") {
    CHECK(injuryBaseChance(InjuryType::Cut,      0.20f) == doctest::Approx(0.20));
    CHECK(injuryBaseChance(InjuryType::Cut,      0.05f) == doctest::Approx(0.0)); // <10%
    CHECK(injuryBaseChance(InjuryType::Fracture, 0.60f) == doctest::Approx(0.5));
    CHECK(injuryBaseChance(InjuryType::Fracture, 0.40f) == doctest::Approx(0.0));
}

TEST_CASE("injuries: rest recovers a rank, then clears the injury") {
    Injuries injuries;
    addInjury(injuries, InjuryType::Bruise, BodyPart::Head); // light, recovery 24h
    recoverInjuries(injuries, 12.0f);
    REQUIRE(injuries.list.size() == 1);
    CHECK(injuries.list[0].severity == 0);
    recoverInjuries(injuries, 12.0f); // 24h total -> light clears
    CHECK(injuries.list.empty());
}

TEST_CASE("injuries: syncInjuryEffects removes old effects and re-applies fresh ones") {
    GameplayTagRegistry tags;
    registerInjuryTags(tags);
    AttributeSet vitals;
    AbilitySystem sys;
    Injuries injuries;

    addInjury(injuries, InjuryType::Cut, BodyPart::Torso);
    syncInjuryEffects(injuries, sys, vitals, tags);
    const auto countBefore = sys.activeEffects.size();
    CHECK(countBefore > 0);

    // Clear all injuries and sync -> no more injury effects.
    injuries.list.clear();
    syncInjuryEffects(injuries, sys, vitals, tags);
    CHECK(sys.activeEffects.empty());
}

TEST_CASE("injuries: aggravation is gated, seeded, and scales with the worst severity") {
    const GameTuning tuning; // death 0.05 per severity rank, worse 0.4
    // An unwounded body: no aggravation AND no draw (the stream stays untouched).
    core::Rng gated { 42 };
    const u64 before = gated.rawState();
    CHECK(rollAggravation(Injuries {}, gated, tuning) == Aggravation::None);
    CHECK(gated.rawState() == before);

    Injuries light;
    addInjury(light, InjuryType::Cut, BodyPart::Arms); // severity 0
    Injuries severe = light;
    addInjury(severe, InjuryType::Cut, BodyPart::Arms);
    addInjury(severe, InjuryType::Cut, BodyPart::Arms); // severity 2

    // Determinism (§8): the same seed replays the same outcomes.
    core::Rng a { 7 };
    core::Rng b { 7 };
    for (int i = 0; i < 64; ++i) {
        CHECK(rollAggravation(light, a, tuning) == rollAggravation(light, b, tuning));
    }

    // Distribution over 10000 draws: death 5% on a light wound, 15% on a
    // severe one; a worse wound on 40% of the survivors.
    const auto count = [&](const Injuries& carried, u64 seed, int& deaths, int& worse) {
        core::Rng rng { seed };
        deaths = 0;
        worse = 0;
        for (int i = 0; i < 10000; ++i) {
            switch (rollAggravation(carried, rng, tuning)) {
            case Aggravation::Death:       ++deaths; break;
            case Aggravation::WorseInjury: ++worse; break;
            case Aggravation::None:        break;
            }
        }
    };
    int deaths = 0;
    int worse = 0;
    count(light, 1234, deaths, worse);
    CHECK(deaths > 350);
    CHECK(deaths < 650);
    CHECK(worse > 3500); // 0.95 x 0.4 = 38%
    CHECK(worse < 4100);
    count(severe, 1234, deaths, worse);
    CHECK(deaths > 1200);
    CHECK(deaths < 1800);
    CHECK(worse > 3100); // 0.85 x 0.4 = 34%
    CHECK(worse < 3700);
}

TEST_CASE("injuries: a wound on a wounded body aggravates; a first wound never does") {
    GameTuning tuning;
    tuning.stats.aggravationDeathChancePerSeverity = 0.0f;
    tuning.stats.aggravationWorseChance = 1.0f;
    core::Rng rng { 3 };

    Injuries injuries;
    InjuryRoll first = inflictInjury(injuries, InjuryType::Cut, BodyPart::Torso, 1.0,
                                     -100.0f, rng, tuning);
    CHECK(first.inflicted);
    CHECK(first.aggravation == Aggravation::None);
    REQUIRE(injuries.list.size() == 1);
    CHECK(injuries.list[0].severity == 0);

    // A bruise on the arms of a cut body: it lands one rank worse.
    InjuryRoll second = inflictInjury(injuries, InjuryType::Bruise, BodyPart::Arms, 1.0,
                                      -100.0f, rng, tuning);
    CHECK(second.inflicted);
    CHECK(second.aggravation == Aggravation::WorseInjury);
    REQUIRE(injuries.list.size() == 2);
    CHECK(injuries.list[1].severity == 1);

    // Resonance-immune: no wound, no aggravation roll.
    const u64 before = rng.rawState();
    InjuryRoll immune = inflictInjury(injuries, InjuryType::Cut, BodyPart::Legs, 1.0,
                                      0.0f, rng, tuning);
    CHECK_FALSE(immune.inflicted);
    CHECK(immune.aggravation == Aggravation::None);
    CHECK(rng.rawState() == before);

    // A certain death roll: the outcome is Death, the wound stays as dealt.
    tuning.stats.aggravationDeathChancePerSeverity = 1.0f;
    InjuryRoll lethal = inflictInjury(injuries, InjuryType::Cut, BodyPart::Head, 1.0,
                                      -100.0f, rng, tuning);
    CHECK(lethal.inflicted);
    CHECK(lethal.aggravation == Aggravation::Death);
    CHECK(injuries.list.back().severity == 0);
}
