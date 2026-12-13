#include <memory>

#include <doctest/doctest.h>

#include "data/forms/CoreForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/stats/CharacterStats.hpp"
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/EquipmentStats.hpp"

using namespace gameplay;

TEST_CASE("equipment: armor folds its mitigation % into the modifiers") {
    data::ArmorForm armor;
    armor.armorSlash = 20.0f;
    armor.resistFire = 10.0f;
    StatModifiers mods;
    armorModifiers(armor, mods);
    CHECK(mods.add[attr("armorSlash")] == doctest::Approx(20.0f));
    CHECK(mods.add[attr("resistFire")] == doctest::Approx(10.0f));
}

TEST_CASE("equipment: armor stacks onto the attribute-derived stat at recompute") {
    DerivedStatRegistry reg;
    registerCoreDerivedStats(reg);
    CoreAttributes core; // strength 6 → armorSlash = 0.5 × 6 = 3
    AttributeSet vitals;
    AbilitySystem sys;

    data::ArmorForm armor;
    armor.armorSlash = 20.0f;
    StatModifiers mods;
    armorModifiers(armor, mods);

    const AttrSetRef sets[] = {
        { &CoreAttributes::staticTypeInfo(), &core },
        { &AttributeSet::staticTypeInfo(), &vitals },
    };
    recomputeCurrent(sys, sets, &reg, &mods);
    CHECK(currentValueOf(sys, attr("armorSlash")) == doctest::Approx(23.0f)); // 3+20
}

TEST_CASE("equipment: armor raises a status-buildup endurance threshold") {
    DerivedStatRegistry reg;
    registerCoreDerivedStats(reg);
    CoreAttributes core; // dexterity 6 → endurancePoison = 100 + 6×0.5 = 103
    AttributeSet vitals;
    AbilitySystem sys;

    data::ArmorForm armor;
    armor.endurancePoison = 40.0f;
    StatModifiers mods;
    armorModifiers(armor, mods);
    CHECK(mods.add[attr("endurancePoison")] == doctest::Approx(40.0f));

    const AttrSetRef sets[] = {
        { &CoreAttributes::staticTypeInfo(), &core },
        { &AttributeSet::staticTypeInfo(), &vitals },
    };
    recomputeCurrent(sys, sets, &reg, &mods);
    CHECK(currentValueOf(sys, attr("endurancePoison")) == doctest::Approx(143.0f));
}

TEST_CASE("equipment: negative lightning resistance lowers electrocution endurance") {
    DerivedStatRegistry reg;
    registerCoreDerivedStats(reg);
    CoreAttributes core; // insight 0 → resistLightning 0 → enduranceElectrocution 100
    AttributeSet vitals;
    AbilitySystem sys;

    // Iron-like: resistLightning −22 → enduranceElectrocution follows it (§1).
    data::ArmorForm armor;
    armor.resistLightning = -22.0f;
    StatModifiers mods;
    armorModifiers(armor, mods);

    const AttrSetRef sets[] = {
        { &CoreAttributes::staticTypeInfo(), &core },
        { &AttributeSet::staticTypeInfo(), &vitals },
    };
    recomputeCurrent(sys, sets, &reg, &mods);
    CHECK(currentValueOf(sys, attr("resistLightning")) == doctest::Approx(-22.0f));
    CHECK(currentValueOf(sys, attr("enduranceElectrocution")) == doctest::Approx(78.0f));
}

TEST_CASE("equipment: weaponDamageEvent scales by the attacker's attribute") {
    data::WeaponForm weapon;
    weapon.slashAttack = 50.0f;
    weapon.scalingAttribute = "strength";
    weapon.scalingK = 2.0f;
    weapon.postureDamage = 10.0f;

    AbilitySystem sys;
    sys.current[attr("strength")] = 20.0f; // seed overlay directly (test only); scale = 1 + 2 × 20/100 = 1.4

    const DamageEvent event = weaponDamageEvent(weapon, sys);
    REQUIRE(event.channels.size() == 1);
    CHECK(event.channels[0].type == DamageType::Slash);
    CHECK(event.channels[0].amount == doctest::Approx(70.0f));  // 50 × 1.4
    // No postureDamageScale stat on this bare system: raw weapon posture.
    CHECK(event.postureAmount == doctest::Approx(10.0f));
}

TEST_CASE("equipment: posture damage scales with strength, not the weapon's attribute") {
    data::WeaponForm dagger;
    dagger.slashAttack = 50.0f;
    dagger.scalingAttribute = "dexterity";
    dagger.scalingK = 2.0f;
    dagger.postureDamage = 10.0f;

    DerivedStatRegistry reg;
    registerCoreDerivedStats(reg);
    AttributeSet vitals;
    const auto postureFor = [&](f32 strength, f32 dexterity) {
        CoreAttributes core;
        core.strength = strength;
        core.dexterity = dexterity;
        AbilitySystem sys;
        recomputeStats(core, vitals, sys, reg, nullptr);
        return weaponDamageEvent(dagger, sys).postureAmount;
    };
    // 10 + 10 × (strength − 5)%: dexterity changes nothing.
    CHECK(postureFor(20.0f, 6.0f) == doctest::Approx(11.5f));
    CHECK(postureFor(20.0f, 20.0f) == doctest::Approx(11.5f));
    CHECK(postureFor(5.0f, 20.0f) == doctest::Approx(10.0f));
}

TEST_CASE("equipment: the heavy's motion values and the headshot multiplier") {
    data::WeaponForm sword;
    sword.heavyDamageMult = 1.5f;
    sword.heavyPostureMult = 2.0f;
    DamageEvent event;
    event.channels = { { DamageType::Slash, 20.0f } };
    event.postureAmount = 10.0f;
    event.criticalMultiplier = 1.8f;
    DamageEvent heavy = event;
    applyHeavyMotion(heavy, sword);
    CHECK(heavy.heavy);
    CHECK(heavy.channels[0].amount == doctest::Approx(30.0f));
    CHECK(heavy.postureAmount == doctest::Approx(20.0f));

    // Headshot: channels × the critical multiplier, never an execution.
    applyHeadshot(event);
    CHECK(event.channels[0].amount == doctest::Approx(36.0f));
    CHECK(event.postureAmount == doctest::Approx(10.0f));
    CHECK_FALSE(event.critical);
}

TEST_CASE("derived: energy regen delay, sneak speed, maxPosture (docs/STATS.md §3)") {
    DerivedStatRegistry reg;
    registerCoreDerivedStats(reg);
    CoreAttributes core; // 6 everywhere
    AttributeSet vitals;
    AbilitySystem sys;
    recomputeStats(core, vitals, sys, reg, nullptr);
    // Delay = max(0.5, 1.75 − alacrity × 0.05); sneak = 60 + 2·ala + dex + grace.
    CHECK(currentValueOf(sys, attr("energyRegenDelay")) == doctest::Approx(1.45f));
    CHECK(currentValueOf(sys, attr("sneakSpeed")) == doctest::Approx(84.0f));
    CHECK(currentValueOf(sys, attr("maxPosture")) == doctest::Approx(56.0f));

    core.alacrity = 30.0f;
    recomputeStats(core, vitals, sys, reg, nullptr);
    CHECK(currentValueOf(sys, attr("energyRegenDelay")) == doctest::Approx(0.5f));

    // maxPosture reads the CURRENT alacrity: a +4 alacrity bonus raises it.
    core.alacrity = 6.0f;
    StatModifiers bonus;
    bonus.add[attr("alacrity")] = 4.0f;
    recomputeStats(core, vitals, sys, reg, &bonus);
    CHECK(currentValueOf(sys, attr("maxPosture")) == doctest::Approx(60.0f));
}

TEST_CASE("encumbrance: weight sum, categories, and speed penalties (C3)") {
    // inventoryWeight sums stacks across form types.
    data::FormDatabase forms;
    auto weapon = std::make_unique<data::WeaponForm>();
    weapon->id = *core::Guid::fromString("a4000000-0000-4000-8000-000000000010");
    weapon->weight = 8.0f;
    const core::Guid weaponId = weapon->id;
    forms.add(std::move(weapon), data::WeaponForm::staticTypeInfo());
    auto misc = std::make_unique<data::MiscItemForm>();
    misc->id = *core::Guid::fromString("a4000000-0000-4000-8000-000000000011");
    misc->weight = 0.5f;
    const core::Guid miscId = misc->id;
    forms.add(std::move(misc), data::MiscItemForm::staticTypeInfo());

    Inventory bag;
    addItem(bag, weaponId, 1);
    addItem(bag, miscId, 4);
    CHECK(inventoryWeight(forms, bag) == doctest::Approx(10.0f)); // 8 + 4×0.5

    // Default sheet: max = 50 + 6·10 + 6·2 = 122.
    DerivedStatRegistry reg;
    registerCoreDerivedStats(reg);
    CoreAttributes core;
    AttributeSet vitals;
    AbilitySystem sys;
    const AttrSetRef sets[] = {
        { &CoreAttributes::staticTypeInfo(), &core },
        { &AttributeSet::staticTypeInfo(), &vitals },
    };
    recomputeCurrent(sys, sets, &reg, nullptr);
    const f32 maxEnc = currentValueOf(sys, attr("maxEncumbrance"));
    CHECK(maxEnc == doctest::Approx(122.0f));
    CHECK(currentValueOf(sys, attr("jumpPower")) == doctest::Approx(104.0f));

    CHECK(encumbranceCategory(10.0f, maxEnc) == EncumbranceCategory::Light);
    CHECK(encumbranceCategory(61.0f, maxEnc) == EncumbranceCategory::Medium);
    CHECK(encumbranceCategory(100.0f, maxEnc) == EncumbranceCategory::Heavy);
    CHECK(encumbranceCategory(130.0f, maxEnc) ==
          EncumbranceCategory::Overencumbered);
    CHECK(encumbranceCategory(10.0f, 0.0f) == EncumbranceCategory::Light);

    // Heavy: −50% speed, −75% accel, folded as ×-modifiers.
    StatModifiers mods;
    encumbranceModifiers(EncumbranceCategory::Heavy, mods);
    recomputeCurrent(sys, sets, &reg, &mods);
    // movementSpeed base = 90 + alacrity 6 + strength 6 = 102.
    CHECK(currentValueOf(sys, attr("movementSpeed")) == doctest::Approx(51.0f));
    CHECK(currentValueOf(sys, attr("acceleration")) ==
          doctest::Approx((90.0f + 12.0f) * 0.25f));
    // sneakSpeed = 60 + 12 + 6 + 6 = 84, slowed like the jog.
    CHECK(currentValueOf(sys, attr("sneakSpeed")) == doctest::Approx(42.0f));

    StatModifiers none;
    encumbranceModifiers(EncumbranceCategory::Light, none);
    CHECK(none.mul.empty());
}

TEST_CASE("equipment: applyEquipmentModifiers resolves slots from the database") {
    data::FormDatabase forms;
    auto armor = std::make_unique<data::ArmorForm>();
    armor->id = *core::Guid::fromString("a4000000-0000-4000-8000-000000000001");
    armor->armorBlunt = 15.0f;
    const core::Guid guid = armor->id;
    forms.add(std::move(armor), data::ArmorForm::staticTypeInfo());

    Equipment equipment;
    equipment.torso = guid;
    StatModifiers mods;
    applyEquipmentModifiers(equipment, forms, mods);
    CHECK(mods.add[attr("armorBlunt")] == doctest::Approx(15.0f));
}

// ---- Follower base-kit lock + the auto-equip comparison -----------------------

namespace {

core::Guid e7guid(const char* text) { return *core::Guid::fromString(text); }

// A small item shelf: base sword (unremovable, power 12), better sword
// (power 18), weaker sword (power 5), torso armor (power = armorSlash 10).
struct GearShelf {
    data::FormDatabase forms;
    core::Guid baseSword = e7guid("e7000000-0000-4000-8000-000000000001");
    core::Guid betterSword = e7guid("e7000000-0000-4000-8000-000000000002");
    core::Guid weakSword = e7guid("e7000000-0000-4000-8000-000000000003");
    core::Guid torso = e7guid("e7000000-0000-4000-8000-000000000004");
    core::Guid ration = e7guid("e7000000-0000-4000-8000-000000000005");

    GearShelf() {
        const auto weapon = [&](const core::Guid& id, f32 slash,
                                bool unremovable) {
            auto form = std::make_unique<data::WeaponForm>();
            form->id = id;
            form->damage = 0.0f; // no legacy fallback: slash IS the power
            form->slashAttack = slash;
            form->unremovable = unremovable;
            forms.add(std::move(form), data::WeaponForm::staticTypeInfo());
        };
        weapon(baseSword, 12.0f, true);
        weapon(betterSword, 18.0f, false);
        weapon(weakSword, 5.0f, false);
        auto armor = std::make_unique<data::ArmorForm>();
        armor->id = torso;
        armor->slot = "torso";
        armor->armorSlash = 10.0f;
        forms.add(std::move(armor), data::ArmorForm::staticTypeInfo());
        auto food = std::make_unique<data::ConsumableForm>();
        food->id = ration;
        food->unremovable = true; // an unremovable consumable, why not
        forms.add(std::move(food), data::ConsumableForm::staticTypeInfo());
    }
};

} // namespace

TEST_CASE("itemUnremovable reads the flag across item form types") {
    GearShelf shelf;
    CHECK(itemUnremovable(shelf.forms, shelf.baseSword));
    CHECK_FALSE(itemUnremovable(shelf.forms, shelf.betterSword));
    CHECK(itemUnremovable(shelf.forms, shelf.ration));
    CHECK_FALSE(itemUnremovable(shelf.forms, core::Guid {})); // unknown
}

TEST_CASE("gearPower — strongest weapon channel, armor slash, else 0") {
    GearShelf shelf;
    CHECK(gearPower(shelf.forms, shelf.baseSword) == doctest::Approx(12.0f));
    CHECK(gearPower(shelf.forms, shelf.torso) == doctest::Approx(10.0f));
    CHECK(gearPower(shelf.forms, shelf.ration) == doctest::Approx(0.0f));
    // The legacy 2D `damage` field still counts as a channel.
    auto legacy = std::make_unique<data::WeaponForm>();
    legacy->id = e7guid("e7000000-0000-4000-8000-000000000006");
    legacy->damage = 25.0f;
    const core::Guid id = legacy->id;
    shelf.forms.add(std::move(legacy), data::WeaponForm::staticTypeInfo());
    CHECK(gearPower(shelf.forms, id) == doctest::Approx(25.0f));
}

TEST_CASE("isUpgrade — strictly better fills the right slot") {
    GearShelf shelf;
    Equipment equipment;
    equipment.weapon = shelf.baseSword; // his unremovable floor, power 12

    // Strictly better beats the base kit (floor, not lock)...
    auto slot = isUpgrade(shelf.forms, shelf.betterSword, equipment);
    REQUIRE(slot.has_value());
    CHECK(*slot == GearSlot::Weapon);
    // ...weaker or equal never replaces it.
    CHECK_FALSE(isUpgrade(shelf.forms, shelf.weakSword, equipment));
    CHECK_FALSE(isUpgrade(shelf.forms, shelf.baseSword, equipment));

    // An EMPTY armor slot: any positive-power piece is an upgrade.
    slot = isUpgrade(shelf.forms, shelf.torso, equipment);
    REQUIRE(slot.has_value());
    CHECK(*slot == GearSlot::Torso);
    equipment.torso = shelf.torso;
    CHECK_FALSE(isUpgrade(shelf.forms, shelf.torso, equipment)); // worn

    // Not gear at all.
    CHECK_FALSE(isUpgrade(shelf.forms, shelf.ration, equipment));

    // gearSlotRef maps every slot to its Equipment field.
    gearSlotRef(equipment, GearSlot::Weapon) = shelf.betterSword;
    CHECK(equipment.weapon == shelf.betterSword);
    gearSlotRef(equipment, GearSlot::Head) = shelf.torso;
    CHECK(equipment.head == shelf.torso);
}
