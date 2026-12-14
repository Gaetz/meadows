#include "gameplay/stats/EquipmentStats.hpp"

#include "gameplay/stats/StatusBuildup.hpp"

#include "data/forms/FormDatabase.hpp"

namespace gameplay {

void armorModifiers(const data::ArmorForm& armor, StatModifiers& mods) {
    // One add per damage type (the map accumulation is order-independent).
    for (const DamageTypeTraits& row : kDamageTypes) {
        mods.add[attr(row.mitigationAttr)] += armor.*row.mitigation;
    }
    // Status-buildup endurances (ignition/glaciation/electrocution follow the
    // resist* fields above via the derived-stat formulas — not folded here).
    for (const AttributeEndurance& row : kAttributeEndurances) {
        mods.add[attr(row.stat)] += armor.*row.armor;
    }
    // weight → encumbrance, exposure → temperature: both deferred to a later pass.
}

void applyEquipmentModifiers(const Equipment& equipment,
                             const data::FormDatabase& forms, StatModifiers& mods) {
    const auto slot = [&](const core::Guid& guid) {
        if (const data::ArmorForm* armor = forms.find<data::ArmorForm>(guid)) {
            armorModifiers(*armor, mods);
        }
    };
    slot(equipment.head);
    slot(equipment.torso);
    slot(equipment.arms);
    slot(equipment.legs);
}

DamageEvent weaponDamageEvent(const data::WeaponForm& weapon,
                              const AbilitySystem& attacker) {
    const f32 scale = 1.0f + weapon.scalingK *
                                 currentValueOf(attacker, attr(weapon.scalingAttribute)) /
                                 100.0f;
    DamageEvent event;
    // Channels come out in enum order — the weapon's physical type first.
    for (size_t i = 0; i < std::size(kDamageTypes); ++i) {
        const DamageTypeTraits& row = kDamageTypes[i];
        if (row.attack == nullptr) {
            continue; // no weapon channel for this type
        }
        const f32 base = weapon.*row.attack;
        if (base > 0.0f) {
            event.channels.push_back({ static_cast<DamageType>(i), base * scale });
        }
    }
    // Posture scales with strength, not with the weapon's attribute; an
    // attacker without derived stats deals the weapon's raw posture.
    const auto postureScale = attacker.current.find(attr("postureDamageScale"));
    event.postureAmount =
        weapon.postureDamage *
        (postureScale != attacker.current.end() ? postureScale->second : 1.0f);
    if (!weapon.buildupType.empty() && weapon.buildupAmount > 0.0f) {
        event.buildupType = weapon.buildupType;
        event.buildupAmount = scaledStatusDamage(
            weapon.buildupAmount,
            currentValueOf(attacker, attr(weapon.scalingAttribute)));
    }

    // The attacker's flat `attack` folds into the
    // strongest PHYSICAL channel (a weapon's physical type is exclusive
    // per swing, docs/STATS.md §3); bare fists get a blunt channel.
    const f32 attack = currentValueOf(attacker, attr("attack"));
    if (attack > 0.0f) {
        DamageChannel* strongest = nullptr;
        for (DamageChannel& channel : event.channels) {
            const bool physical = damageTraits(channel.type).physical;
            if (physical && (!strongest || channel.amount > strongest->amount)) {
                strongest = &channel;
            }
        }
        if (strongest) {
            strongest->amount += attack;
        } else {
            event.channels.push_back({ DamageType::Blunt, attack });
        }
    }
    // Pens + crit multiplier ride the event; the attack site decides
    // `critical` (target in its critical window).
    event.armorPenetration =
        currentValueOf(attacker, attr("armorPenetration"));
    event.resistPenetration =
        currentValueOf(attacker, attr("resistPenetration"));
    const f32 critical = currentValueOf(attacker, attr("criticalDamage"));
    if (critical > 0.0f) {
        event.criticalMultiplier = critical;
    }
    return event;
}

void applyHeavyMotion(DamageEvent& event, const data::WeaponForm& weapon) {
    for (DamageChannel& channel : event.channels) {
        channel.amount *= weapon.heavyDamageMult;
    }
    event.postureAmount *= weapon.heavyPostureMult;
    event.heavy = true;
}

void applyHeadshot(DamageEvent& event) {
    for (DamageChannel& channel : event.channels) {
        channel.amount *= event.criticalMultiplier;
    }
}

f32 itemWeight(const data::FormDatabase& forms, const core::Guid& item) {
    // Every carryable derives from ItemForm; find<> checks isA.
    const auto* form = forms.find<data::ItemForm>(item);
    return form ? form->weight : 0.0f;
}

f32 inventoryWeight(const data::FormDatabase& forms, const Inventory& inventory) {
    f32 total = 0.0f;
    for (const ItemStack& stack : inventory.items) {
        if (stack.count > 0) {
            total += itemWeight(forms, stack.item) * static_cast<f32>(stack.count);
        }
    }
    return total;
}

namespace {

// One row per category, in enum order: the load ratio it ends at and the
// factors it puts on speed and acceleration.
struct EncumbranceRow {
    f32 maxRatio;
    f32 speed;
    f32 acceleration;
};
constexpr EncumbranceRow kEncumbrance[] = {
    { 0.4f, 1.00f, 1.00f }, // Light (ends below the ratio)
    { 0.7f, 0.75f, 0.56f }, // Medium (ends below the ratio)
    { 1.0f, 0.50f, 0.25f }, // Heavy (the full load included)
    { 0.0f, 0.25f, 0.25f }, // Overencumbered (no upper bound)
};
static_assert(std::size(kEncumbrance) ==
              static_cast<size_t>(EncumbranceCategory::Overencumbered) + 1);

} // namespace

EncumbranceCategory encumbranceCategory(f32 weight, f32 maxEncumbrance) {
    if (maxEncumbrance <= 0.0f) {
        return EncumbranceCategory::Light;
    }
    const f32 ratio = weight / maxEncumbrance;
    if (ratio < kEncumbrance[0].maxRatio)  return EncumbranceCategory::Light;
    if (ratio < kEncumbrance[1].maxRatio)  return EncumbranceCategory::Medium;
    if (ratio <= kEncumbrance[2].maxRatio) return EncumbranceCategory::Heavy;
    return EncumbranceCategory::Overencumbered;
}

const char* encumbranceLabel(EncumbranceCategory category) {
    switch (category) {
    case EncumbranceCategory::Light:  return "light";
    case EncumbranceCategory::Medium: return "medium";
    case EncumbranceCategory::Heavy:  return "heavy";
    case EncumbranceCategory::Overencumbered: return "overencumbered";
    }
    return "light";
}

void encumbranceModifiers(EncumbranceCategory category, StatModifiers& mods) {
    if (category == EncumbranceCategory::Light) {
        return; // no effect
    }
    const EncumbranceRow& row = kEncumbrance[static_cast<size_t>(category)];
    const f32 speed = row.speed;
    const f32 accel = row.acceleration;
    // Multiplicative fold: stacks with any other ×-modifier on the stat.
    auto fold = [&](const char* stat, f32 factor) {
        auto [it, inserted] = mods.mul.try_emplace(attr(stat), factor);
        if (!inserted) {
            it->second *= factor;
        }
    };
    fold("movementSpeed", speed);
    fold("sneakSpeed", speed);
    fold("acceleration", accel);
}

// ---- Follower base-kit lock + auto-equip ------------------------------------

bool itemUnremovable(const data::FormDatabase& forms, const core::Guid& item) {
    const auto* form = forms.find<data::ItemForm>(item);
    return form ? form->unremovable : false;
}

f32 gearPower(const data::FormDatabase& forms, const core::Guid& item) {
    if (const auto* weapon = forms.find<data::WeaponForm>(item)) {
        f32 power = weapon->damage; // legacy 2D-era fallback channel
        for (const DamageTypeTraits& row : kDamageTypes) {
            if (row.attack != nullptr && power < weapon->*row.attack) {
                power = weapon->*row.attack;
            }
        }
        return power;
    }
    if (const auto* armor = forms.find<data::ArmorForm>(item)) {
        return armor->armorSlash;
    }
    return 0.0f;
}

std::optional<GearSlot> isUpgrade(const data::FormDatabase& forms,
                                  const core::Guid& item,
                                  const Equipment& equipment) {
    std::optional<GearSlot> slot;
    if (forms.find<data::WeaponForm>(item)) {
        slot = GearSlot::Weapon;
    } else if (const auto* armor = forms.find<data::ArmorForm>(item)) {
        slot = armorSlotOf(armor->slot);
    }
    if (!slot) {
        return std::nullopt; // not gear / unknown slot name
    }
    const core::Guid* current = &gearSlotRef(equipment, *slot);
    if (*current == item) {
        return std::nullopt; // already worn
    }
    const f32 incumbent =
        current->isValid() ? gearPower(forms, *current) : 0.0f;
    return gearPower(forms, item) > incumbent ? slot : std::nullopt;
}

std::optional<GearSlot> armorSlotOf(std::string_view name) {
    for (size_t i = 0; i < std::size(kArmorSlotNames); ++i) {
        if (kArmorSlotNames[i] == name) {
            return static_cast<GearSlot>(i + 1); // Weapon is slot 0
        }
    }
    return std::nullopt;
}

const core::Guid& gearSlotRef(const Equipment& equipment, GearSlot slot) {
    return gearSlotRef(const_cast<Equipment&>(equipment), slot);
}

core::Guid& gearSlotRef(Equipment& equipment, GearSlot slot) {
    switch (slot) {
    case GearSlot::Weapon: return equipment.weapon;
    case GearSlot::Head:   return equipment.head;
    case GearSlot::Torso:  return equipment.torso;
    case GearSlot::Arms:   return equipment.arms;
    case GearSlot::Legs:   return equipment.legs;
    }
    return equipment.weapon; // unreachable
}

} // namespace gameplay
