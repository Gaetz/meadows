#include <memory>

#include <doctest/doctest.h>

#include "data/forms/CoreForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "engine/core/Rng.hpp"
#include "engine/ecs/World.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/ability/Tags.hpp"
#include "gameplay/actors/CharacterTick.hpp"
#include "gameplay/combat/Combat.hpp"
#include "gameplay/combat/Defeat.hpp"
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/stats/CharacterStats.hpp"
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/Damage.hpp"
#include "gameplay/stats/GameClock.hpp"
#include "gameplay/stats/Injuries.hpp"
#include "gameplay/stats/Resonance.hpp"
#include "gameplay/stats/ResonanceDecays.hpp"
#include "gameplay/stats/StatsTuning.hpp"
#include "gameplay/stats/StatusBuildup.hpp"
#include "gameplay/stats/Survival.hpp"

// The defeated player (docs/STATS.md §4): the finish rolls, the robbery
// and the unconscious time skip.

using namespace gameplay;
using core::Guid;

namespace {

const Guid kGold = *Guid::fromString("de000000-0000-4000-8000-000000000001");
const Guid kGem = *Guid::fromString("de000000-0000-4000-8000-000000000002");
const Guid kBread = *Guid::fromString("de000000-0000-4000-8000-000000000003");
const Guid kSword = *Guid::fromString("de000000-0000-4000-8000-000000000004");
const Guid kHelm = *Guid::fromString("de000000-0000-4000-8000-000000000005");
const Guid kTunic = *Guid::fromString("de000000-0000-4000-8000-000000000006");
const Guid kRing = *Guid::fromString("de000000-0000-4000-8000-000000000007");

template<typename T>
void addForm(data::FormDatabase& forms, const Guid& id, bool precious,
             bool unremovable = false) {
    auto form = std::make_unique<T>();
    form->id = id;
    form->precious = precious;
    form->unremovable = unremovable;
    forms.add(std::move(form), T::staticTypeInfo());
}

struct Victim {
    data::FormDatabase forms;
    Inventory bag;
    Equipment worn;
    Inventory looter;

    Victim() {
        addForm<data::MiscItemForm>(forms, kGold, true);
        addForm<data::MiscItemForm>(forms, kGem, true);
        addForm<data::MiscItemForm>(forms, kBread, false);
        addForm<data::WeaponForm>(forms, kSword, false);
        addForm<data::ArmorForm>(forms, kHelm, false);
        addForm<data::ArmorForm>(forms, kTunic, false, /*unremovable=*/true);
        addForm<data::MiscItemForm>(forms, kRing, true, /*unremovable=*/true);
        addItem(bag, kGold, 37);
        addItem(bag, kGem, 2);
        addItem(bag, kBread, 3);
        addItem(bag, kSword, 1);
        addItem(bag, kHelm, 1);
        addItem(bag, kTunic, 1);
        addItem(bag, kRing, 1);
        worn.weapon = kSword;
        worn.head = kHelm;
        worn.torso = kTunic;
    }
};

// A humanoid on an entity, at full health (DeathPersistenceTest idiom).
ecs::Entity spawnHumanoid(ecs::World& world, const DerivedStatRegistry& derived,
                          const GameplayTagRegistry& tags) {
    ecs::Entity e = world.handle().entity();
    CoreAttributes core;
    core.strength = core.constitution = core.grace = 20.0f;
    core.dexterity = core.alacrity = core.perception = 20.0f;
    core.charisma = core.ego = core.insight = 20.0f;
    e.set<CoreAttributes>(core);
    e.set<AttributeSet>({});
    e.set<AbilitySystem>({});
    e.set<CombatState>({});
    e.set<StatusBuildup>({});
    e.set<Resonance>({});
    e.set<Survival>({});
    e.set<Injuries>({});
    e.set<ResonanceDecays>({});
    auto& system = e.get_mut<AbilitySystem>();
    recomputeStats(e.get<CoreAttributes>(), e.get_mut<AttributeSet>(), system,
                   derived, nullptr);
    e.get_mut<AttributeSet>().health = currentValueOf(system, attr("maxHealth"));
    recomputeStats(e.get<CoreAttributes>(), e.get_mut<AttributeSet>(), system,
                   derived, nullptr);
    updateLifeState(system, tags, &e.get_mut<CombatState>());
    return e;
}

bool holds(ecs::Entity e, const GameplayTagRegistry& tags,
           std::string_view name) {
    const auto tag = tags.find(name);
    return tag && e.get<AbilitySystem>().tags.has(*tag);
}

} // namespace

TEST_CASE("defeat: the first enemy whose finish roll succeeds finishes him") {
    core::Rng rng { 7 };
    const vector<f32> none;
    CHECK_FALSE(rollFinisher(none, rng).has_value());
    const vector<f32> merciful { 0.0f, 0.0f, 0.0f };
    CHECK_FALSE(rollFinisher(merciful, rng).has_value());
    const vector<f32> second { 0.0f, 1.0f, 1.0f };
    REQUIRE(rollFinisher(second, rng).has_value());
    CHECK(*rollFinisher(second, rng) == 1);
    // One enemy at 15 %: ~15 % of the defeats end in death.
    u32 finished = 0;
    const vector<f32> bandit { 0.15f };
    for (u32 i = 0; i < 10000; ++i) {
        finished += rollFinisher(bandit, rng).has_value() ? 1u : 0u;
    }
    CHECK(finished > 1350);
    CHECK(finished < 1650);
    // Two bandits: 1 − 0.85² ≈ 27.75 %.
    finished = 0;
    const vector<f32> two { 0.15f, 0.15f };
    for (u32 i = 0; i < 10000; ++i) {
        finished += rollFinisher(two, rng).has_value() ? 1u : 0u;
    }
    CHECK(finished > 2600);
    CHECK(finished < 2950);
}

TEST_CASE("defeat: the robber takes the precious stacks and ONE worn piece") {
    Victim v;
    core::Rng rng { 3 };
    const vector<ItemStack> taken =
        robDefeated(v.bag, v.worn, v.looter, v.forms, rng);
    // Coin and gem, whole stacks, then one worn piece (the tunic is
    // unremovable: sword or helm).
    REQUIRE(taken.size() == 3);
    CHECK(taken[0].item == kGold);
    CHECK(taken[0].count == 37);
    CHECK(taken[1].item == kGem);
    CHECK(taken[1].count == 2);
    const Guid piece = taken[2].item;
    CHECK((piece == kSword || piece == kHelm));
    CHECK(taken[2].count == 1);
    CHECK(itemCount(v.bag, kGold) == 0);
    CHECK(itemCount(v.bag, kGem) == 0);
    CHECK(itemCount(v.looter, kGold) == 37);
    CHECK(itemCount(v.looter, kGem) == 2);
    CHECK(itemCount(v.looter, piece) == 1);
    CHECK(itemCount(v.bag, piece) == 0);
    // The rest stays: bread (not precious), the unremovable ring and tunic.
    CHECK(itemCount(v.bag, kBread) == 3);
    CHECK(itemCount(v.bag, kRing) == 1);
    CHECK(itemCount(v.bag, kTunic) == 1);
    CHECK(v.worn.torso == kTunic);
    // The robbed slot is emptied, the other stays worn.
    if (piece == kSword) {
        CHECK_FALSE(v.worn.weapon.isValid());
        CHECK(v.worn.head == kHelm);
    } else {
        CHECK_FALSE(v.worn.head.isValid());
        CHECK(v.worn.weapon == kSword);
    }
}

TEST_CASE("defeat: the worn piece is drawn among every removable slot") {
    u32 swords = 0;
    for (u64 seed = 1; seed <= 400; ++seed) {
        Victim v;
        core::Rng rng { seed };
        const vector<ItemStack> taken =
            robDefeated(v.bag, v.worn, v.looter, v.forms, rng);
        swords += taken.back().item == kSword ? 1u : 0u;
    }
    CHECK(swords > 140);
    CHECK(swords < 260);
}

TEST_CASE("defeat: nothing worn, nothing precious — nothing taken") {
    data::FormDatabase forms;
    addForm<data::MiscItemForm>(forms, kBread, false);
    Inventory bag;
    addItem(bag, kBread, 2);
    Equipment worn;
    Inventory looter;
    core::Rng rng { 1 };
    CHECK(robDefeated(bag, worn, looter, forms, rng).empty());
    CHECK(itemCount(bag, kBread) == 2);
    CHECK(looter.items.empty());
}

TEST_CASE("defeat: the unconscious skip runs until death or waking") {
    ecs::World world;
    registerGameplayComponents(world);
    registerStatsComponents(world);
    DerivedStatRegistry derived;
    registerCoreDerivedStats(derived);
    GameplayTagRegistry tags;
    registerCharacterRuntimeTags(tags);

    SUBCASE("standing: no time passes") {
        StatsTuningForm tuning;
        GameClock clock;
        ecs::Entity e = spawnHumanoid(world, derived, tags);
        const CharacterTickContext ctx { derived, tags, tuning, nullptr };
        const UnconsciousSkip skip = waitOutUnconscious(e, clock, ctx);
        CHECK(skip.hours == doctest::Approx(0.0f));
        CHECK_FALSE(skip.died);
        CHECK(clock.gameSeconds == doctest::Approx(0.0));
    }
    SUBCASE("alone, never stabilized: dies at constitution hours") {
        StatsTuningForm tuning;
        tuning.selfStabilizeChancePerConstitution = 0.0f;
        GameClock clock;
        ecs::Entity e = spawnHumanoid(world, derived, tags);
        StatBlock block { e.get_mut<CoreAttributes>(),
                          e.get_mut<AttributeSet>(),
                          e.get_mut<AbilitySystem>(),
                          e.get_mut<CombatState>() };
        REQUIRE(knockOut(block, tags));
        core::Rng rng { 5 };
        const CharacterTickContext ctx { derived, tags, tuning, &rng };
        const UnconsciousSkip skip = waitOutUnconscious(e, clock, ctx);
        CHECK(skip.died);
        CHECK(holds(e, tags, tags::Dead));
        CHECK_FALSE(holds(e, tags, tags::Downed));
        // constitution 20 × 1 h, to the skip's step.
        CHECK(skip.hours >= 20.0f);
        CHECK(skip.hours <= 20.25f);
        CHECK(clock.gameSeconds ==
              doctest::Approx(static_cast<f64>(skip.hours) * 3600.0));
    }
    SUBCASE("stabilized at the fall: wakes within minutes") {
        StatsTuningForm tuning;
        tuning.selfStabilizeChancePerConstitution = 1.0f; // always
        GameClock clock;
        ecs::Entity e = spawnHumanoid(world, derived, tags);
        StatBlock block { e.get_mut<CoreAttributes>(),
                          e.get_mut<AttributeSet>(),
                          e.get_mut<AbilitySystem>(),
                          e.get_mut<CombatState>() };
        REQUIRE(knockOut(block, tags));
        core::Rng rng { 5 };
        const CharacterTickContext ctx { derived, tags, tuning, &rng };
        const UnconsciousSkip skip = waitOutUnconscious(e, clock, ctx);
        CHECK_FALSE(skip.died);
        CHECK_FALSE(holds(e, tags, tags::Downed));
        CHECK_FALSE(holds(e, tags, tags::Dead));
        CHECK(currentValueOf(e.get<AbilitySystem>(), attr("health")) > 0.0f);
        // Wake clock: max(1, 10 − 20 × 0.5) = 1 game minute -> one step.
        CHECK(skip.hours == doctest::Approx(0.25f));
    }
}
