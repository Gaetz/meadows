#include <doctest/doctest.h>

#include "engine/core/Rng.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/ability/Tags.hpp"
#include "gameplay/combat/Combat.hpp"
#include "gameplay/stats/CharacterStats.hpp"
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/Damage.hpp"
#include "gameplay/stats/GameClock.hpp"
#include "gameplay/stats/GameTime.hpp"
#include "gameplay/stats/Injuries.hpp"
#include "gameplay/stats/StatsTuning.hpp"
#include "gameplay/stats/Survival.hpp"

// Unconsciousness (docs/STATS.md §4): 0 HP knocks out; death comes from a
// finishing hit, the constitution-hours clock, the death status or an
// outright kill; stabilized, the actor wakes at 1 HP.

using namespace gameplay;

namespace {

struct KnockoutFixture {
    DerivedStatRegistry derived;
    GameplayTagRegistry tags;
    GameTuning tuning;
    GameClock clock;
    CoreAttributes core;
    AttributeSet vitals;
    AbilitySystem system;
    CombatState combat;
    StatusBuildup buildup;
    Survival survival;
    Injuries injuries;
    Resonance resonance;
    ResonanceDecays decays;

    KnockoutFixture() {
        core.constitution = 6.0f;
        registerCoreDerivedStats(derived);
        registerCharacterRuntimeTags(tags);
        recompute();
        vitals.health = currentValueOf(system, attr("maxHealth"));
        recompute();
    }
    void recompute() {
        recomputeStats(core, vitals, resonance, system, derived, nullptr);
    }
    bool has(std::string_view name) const {
        const auto tag = tags.find(name);
        return tag && system.tags.has(*tag);
    }
    // A blow's terminal write to 0 (the §2.9 execution-calc idiom).
    void hitToZero() {
        vitals.health = 0.0f;
        recompute();
        updateLifeState(system, tags, combat);
    }
    StatBlock block() { return StatBlock { core, vitals, system, combat }; }
    GameTimeTickArgs args(core::Rng* rng = nullptr) {
        return { core,     vitals,    system,  combat, buildup, survival,
                 injuries, resonance, decays,  derived, tags,   tuning,
                 rng };
    }
    UnconsciousEvent tickHours(f64 hours, core::Rng* rng = nullptr) {
        StatBlock b = block();
        return tickUnconscious(b, hours * 3600.0, rng, tags, tuning);
    }
};

// The first seed whose opening chance(p) draw comes out `wanted`.
u64 seedWithFirstDraw(f64 p, bool wanted) {
    u64 seed = 1;
    while (core::Rng { seed }.chance(p) != wanted) {
        ++seed;
    }
    return seed;
}

} // namespace

TEST_CASE("unconscious: 0 HP knocks out, a heal stands up, death sticks") {
    KnockoutFixture f;
    f.hitToZero();
    CHECK(f.has(tags::Downed));
    CHECK_FALSE(f.has(tags::Dead));

    // Health back above 0 (a potion) stands him up.
    f.vitals.health = 10.0f;
    f.recompute();
    updateLifeState(f.system, f.tags, f.combat);
    CHECK_FALSE(f.has(tags::Downed));
    CHECK_FALSE(f.has(tags::Dead));

    // Killed: Dead, never also down, and the derive keeps him dead.
    f.hitToZero();
    killActor(f.system, f.tags, f.combat);
    CHECK(f.has(tags::Dead));
    CHECK_FALSE(f.has(tags::Downed));
    CHECK(lifeState(f.combat) == LifeState::Dead);
    updateLifeState(f.system, f.tags, f.combat);
    CHECK(f.has(tags::Dead));
    CHECK_FALSE(f.has(tags::Downed));

    // A resurrection (health above 0) clears the flag with the tag.
    f.vitals.health = 10.0f;
    f.recompute();
    updateLifeState(f.system, f.tags, f.combat);
    CHECK_FALSE(f.has(tags::Dead));
    CHECK(lifeState(f.combat) == LifeState::Alive);
}

TEST_CASE("unconscious: a corpse re-derives dead, a knocked-out actor down") {
    // Owned tags are not saved: the load re-derives them from health and
    // the restored CombatState.
    KnockoutFixture corpse;
    corpse.vitals.health = 0.0f;
    corpse.recompute();
    corpse.combat.life = static_cast<i32>(LifeState::Dead);
    updateLifeState(corpse.system, corpse.tags, corpse.combat);
    CHECK(corpse.has(tags::Dead));
    CHECK_FALSE(corpse.has(tags::Downed));

    KnockoutFixture out;
    out.vitals.health = 0.0f;
    out.recompute();
    out.combat.life = static_cast<i32>(LifeState::Unconscious);
    out.combat.unconsciousHours = 2.5f;
    updateLifeState(out.system, out.tags, out.combat);
    CHECK(out.has(tags::Downed));
    CHECK_FALSE(out.has(tags::Dead));
    CHECK(out.combat.unconsciousHours == doctest::Approx(2.5f)); // kept

    // Stabilized is saved too: he reloads stabilized, his wake clock kept
    // (a second stabilize is refused).
    KnockoutFixture tended;
    tended.vitals.health = 0.0f;
    tended.recompute();
    tended.combat.life = static_cast<i32>(LifeState::Stabilized);
    tended.combat.wakeHours = 0.75f;
    updateLifeState(tended.system, tended.tags, tended.combat);
    CHECK(tended.has(tags::Downed));
    CHECK(tended.has(tags::Stabilized));
    CHECK(tended.combat.wakeHours == doctest::Approx(0.75f));
    StatBlock block = tended.block();
    CHECK_FALSE(stabilize(block, tended.tags, tended.tuning));
}

TEST_CASE("unconscious: dies after constitution game hours") {
    KnockoutFixture f; // constitution 6
    f.hitToZero();
    CHECK(f.tickHours(0.0) == UnconsciousEvent::None); // arms the clock
    CHECK(f.combat.unconsciousHours ==
          doctest::Approx(6.0f * f.tuning.combat.unconsciousHoursPerConstitution));
    CHECK(f.tickHours(5.0) == UnconsciousEvent::None);
    CHECK(f.has(tags::Downed));
    CHECK(f.tickHours(1.5) == UnconsciousEvent::Died);
    CHECK(f.has(tags::Dead));
    CHECK_FALSE(f.has(tags::Downed));
    CHECK(lifeState(f.combat) == LifeState::Dead);
    // A corpse ticks nothing more.
    CHECK(f.tickHours(1.0) == UnconsciousEvent::None);

    // A standing actor never runs the clock.
    KnockoutFixture up;
    CHECK(up.tickHours(10.0) == UnconsciousEvent::None);
    CHECK(up.combat.unconsciousHours == doctest::Approx(0.0f));
}

TEST_CASE("unconscious: stabilized, he wakes at 1 HP after the wake delay") {
    KnockoutFixture f; // constitution 6: max(1, 10 - 6 x 0.5) = 7 minutes
    StatBlock standing = f.block();
    CHECK_FALSE(stabilize(standing, f.tags, f.tuning)); // not down
    f.hitToZero();
    StatBlock b = f.block();
    CHECK(stabilize(b, f.tags, f.tuning));
    CHECK_FALSE(stabilize(b, f.tags, f.tuning)); // once
    CHECK(f.has(tags::Stabilized));
    CHECK(f.combat.wakeHours == doctest::Approx(7.0f / 60.0f));
    // The death clock no longer runs: far past constitution hours would
    // have killed him, but the wake clock fires first.
    CHECK(f.tickHours(6.0 / 60.0) == UnconsciousEvent::None);
    CHECK(f.tickHours(2.0 / 60.0) == UnconsciousEvent::Woke);
    CHECK(f.vitals.health == doctest::Approx(1.0f));
    CHECK_FALSE(f.has(tags::Downed));
    CHECK_FALSE(f.has(tags::Stabilized));
    CHECK(f.combat.wakeHours == doctest::Approx(0.0f));
    // He reels while he gets up off the ground.
    CHECK(f.has(tags::Staggered));

    // A tough body hits the floor of the wake delay.
    KnockoutFixture tough;
    tough.core.constitution = 30.0f; // 10 - 15 < 1
    tough.hitToZero();
    StatBlock t = tough.block();
    REQUIRE(stabilize(t, tough.tags, tough.tuning));
    CHECK(tough.combat.wakeHours ==
          doctest::Approx(tough.tuning.combat.stabilizeWakeMinutesMin / 60.0f));

    // A corpse cannot be stabilized.
    KnockoutFixture corpse;
    corpse.hitToZero();
    killActor(corpse.system, corpse.tags, corpse.combat);
    StatBlock c = corpse.block();
    CHECK_FALSE(stabilize(c, corpse.tags, corpse.tuning));
}

TEST_CASE("unconscious: the fall rolls constitution / 2 % of self-stabilization") {
    const f64 chance = 6.0 * GameTuning {}.combat.selfStabilizeChancePerConstitution;

    KnockoutFixture lucky;
    lucky.hitToZero();
    core::Rng hit { seedWithFirstDraw(chance, true) };
    CHECK(lucky.tickHours(0.0, &hit) == UnconsciousEvent::None);
    CHECK(lucky.has(tags::Stabilized));
    CHECK(lucky.combat.wakeHours > 0.0f);

    KnockoutFixture unlucky;
    unlucky.hitToZero();
    core::Rng miss { seedWithFirstDraw(chance, false) };
    CHECK(unlucky.tickHours(0.0, &miss) == UnconsciousEvent::None);
    CHECK_FALSE(unlucky.has(tags::Stabilized));
    CHECK(unlucky.combat.unconsciousHours > 0.0f);
    // The next roll waits a full game hour: half of it draws nothing.
    const u64 before = miss.rawState();
    CHECK(unlucky.tickHours(0.5, &miss) == UnconsciousEvent::None);
    CHECK(miss.rawState() == before);
    // A certain roll at the hour mark stabilizes him there.
    unlucky.tuning.combat.selfStabilizeChancePerConstitution = 1.0f;
    CHECK(unlucky.tickHours(0.4, &miss) == UnconsciousEvent::None);
    CHECK_FALSE(unlucky.has(tags::Stabilized));
    CHECK(unlucky.tickHours(0.2, &miss) == UnconsciousEvent::None);
    CHECK(unlucky.has(tags::Stabilized));
}

TEST_CASE("unconscious: a long tick rolls every hour it crosses, a tie goes to life") {
    KnockoutFixture f; // constitution 6: death at hour 6
    f.tuning.combat.selfStabilizeChancePerConstitution = 1.0e-12f; // draws, never hits
    const f64 p = 6.0 * static_cast<f64>(f.tuning.combat.selfStabilizeChancePerConstitution);
    f.hitToZero();
    core::Rng rng { 99 };
    core::Rng ref { 99 };
    CHECK(f.tickHours(0.0, &rng) == UnconsciousEvent::None); // the fall's roll
    ref.chance(p);
    CHECK(rng.rawState() == ref.rawState());
    // 5.5 hours in one tick: the rolls at hours 1 to 5.
    CHECK(f.tickHours(5.5, &rng) == UnconsciousEvent::None);
    for (int i = 0; i < 5; ++i) {
        ref.chance(p);
    }
    CHECK(rng.rawState() == ref.rawState());
    CHECK(f.combat.unconsciousHours == doctest::Approx(0.5f));
    // Hour 6: the clock runs out on a roll's instant — the roll comes
    // first (a tie goes to life), then death.
    CHECK(f.tickHours(1.0, &rng) == UnconsciousEvent::Died);
    ref.chance(p);
    CHECK(rng.rawState() == ref.rawState());

    // The same tie, won: a certain roll on death's instant saves him.
    KnockoutFixture lucky;
    lucky.hitToZero();
    CHECK(lucky.tickHours(0.0) == UnconsciousEvent::None);
    CHECK(lucky.tickHours(5.5) == UnconsciousEvent::None);
    lucky.tuning.combat.selfStabilizeChancePerConstitution = 1.0f;
    core::Rng any { 1 };
    CHECK(lucky.tickHours(1.0, &any) == UnconsciousEvent::None);
    CHECK(lucky.has(tags::Stabilized));
    CHECK_FALSE(lucky.has(tags::Dead));
}

TEST_CASE("unconscious: a resting body (asleep or fainted) hungers and thirsts slower") {
    const GameTuning tuning;
    Survival awake;
    Survival resting;
    tickSurvival(awake, 8.0 * 3600.0, tuning);
    tickSurvival(resting, 8.0 * 3600.0, tuning, true);
    CHECK(100.0f - resting.hunger ==
          doctest::Approx((100.0f - awake.hunger) * tuning.stats.restingHungerFactor));
    CHECK(100.0f - resting.thirst ==
          doctest::Approx((100.0f - awake.thirst) * tuning.stats.restingThirstFactor));
    CHECK(resting.sleep == doctest::Approx(awake.sleep)); // fainting is no rest

    // The game-time tick reads it off the body: unconscious rests, a
    // sleeping skip rests, a plain wait does not.
    KnockoutFixture down;
    down.hitToZero();
    GameTimeTickArgs d = down.args();
    tickGameTime(d, 3600.0, {});
    KnockoutFixture up;
    GameTimeTickArgs u = up.args();
    tickGameTime(u, 3600.0, {});
    CHECK(100.0f - down.survival.thirst ==
          doctest::Approx((100.0f - up.survival.thirst) * tuning.stats.restingThirstFactor));

    KnockoutFixture sleeper;
    GameTimeTickArgs s = sleeper.args();
    sleepGameTime(sleeper.clock, s, 8.0f);
    CHECK_FALSE(s.asleep); // the night ends
    KnockoutFixture waiter;
    GameTimeTickArgs w = waiter.args();
    waitGameTime(waiter.clock, w, 8.0f);
    CHECK(100.0f - sleeper.survival.thirst ==
          doctest::Approx((100.0f - waiter.survival.thirst) * tuning.stats.restingThirstFactor)
              .epsilon(0.01));
}

TEST_CASE("unconscious: any hit finishes him; an outright kill skips the fall") {
    KnockoutFixture f;
    f.hitToZero();
    StatBlock b = f.block();
    DamageEvent jab;
    jab.channels = { { DamageType::Blunt, 5.0f } };
    const DamageResult result =
        applyDamage(b, jab, f.tags, f.derived, nullptr, f.tuning);
    CHECK(result.healthDamage > 0.0f);
    CHECK(f.has(tags::Dead));
    CHECK_FALSE(f.has(tags::Downed));
    CHECK(lifeState(f.combat) == LifeState::Dead);

    // A blow that takes a standing actor to 0 only knocks him out...
    KnockoutFixture g;
    StatBlock gb = g.block();
    DamageEvent heavy;
    heavy.channels = { { DamageType::Blunt, 1.0e5f } };
    applyDamage(gb, heavy, g.tags, g.derived, nullptr, g.tuning);
    CHECK(g.has(tags::Downed));
    CHECK_FALSE(g.has(tags::Dead));

    // ...an outright kill (kill-z, lethal fall) does not.
    KnockoutFixture k;
    StatBlock kb = k.block();
    killOutright(kb, k.tags, k.derived, k.tuning);
    CHECK(k.has(tags::Dead));
    CHECK_FALSE(k.has(tags::Downed));
}

TEST_CASE("unconscious: a time skip runs the clocks — death or waking") {
    // Left alone: the wait outlasts constitution hours and he dies.
    KnockoutFixture alone;
    alone.hitToZero();
    GameTimeTickArgs a = alone.args();
    const GameTimeResult died = waitGameTime(alone.clock, a, 8.0f);
    CHECK(died.died);
    CHECK(alone.has(tags::Dead));

    // Stabilized: he wakes during the skip and keeps living.
    KnockoutFixture helped;
    helped.hitToZero();
    StatBlock b = helped.block();
    REQUIRE(stabilize(b, helped.tags, helped.tuning));
    GameTimeTickArgs h = helped.args();
    const GameTimeResult lived = waitGameTime(helped.clock, h, 1.0f);
    CHECK_FALSE(lived.died);
    CHECK_FALSE(helped.has(tags::Downed));
    CHECK_FALSE(helped.has(tags::Dead));
    CHECK(helped.vitals.health >= 1.0f);
}

TEST_CASE("unconscious: an aggravation knockout runs the general rule") {
    KnockoutFixture f;
    StatBlock b = f.block();
    REQUIRE(knockOut(b, f.tags));
    CHECK(f.vitals.health == 0.0f);
    CHECK(f.has(tags::Downed));
    CHECK_FALSE(f.has(tags::Dead));
    // Already down (or dead): nothing more happens.
    CHECK_FALSE(knockOut(b, f.tags));
    // Unstabilized, he dies of the constitution clock like any fall.
    f.tickHours(0.01);
    CHECK(f.tickHours(6.0) == UnconsciousEvent::Died);
    CHECK(f.has(tags::Dead));
    CHECK_FALSE(knockOut(b, f.tags));
}
