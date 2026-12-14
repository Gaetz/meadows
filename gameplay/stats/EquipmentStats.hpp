#pragma once

#include <iterator>
#include <optional>
#include <string_view>

#include "data/forms/CoreForms.hpp"           // WeaponForm, ArmorForm
#include "gameplay/ability/AbilitySystem.hpp"  // AbilitySystem, attr
#include "gameplay/ability/DerivedStats.hpp"   // StatModifiers
#include "gameplay/inventory/Inventory.hpp"    // Equipment
#include "gameplay/stats/Damage.hpp"           // DamageEvent

// The stats↔items seam (docs/STATS.md §3): armor contributes its mitigation % to
// the derived stats (through StatModifiers, folded into the recompute), and a
// weapon builds the raw typed damage it deals (scaled by the attacker).

namespace data {
class FormDatabase;
}

namespace gameplay {

// Folds one armor piece's mitigation % into `mods`, so the derived armor/
// resistance stats include it on the next recompute.
void armorModifiers(const data::ArmorForm& armor, StatModifiers& mods);

// Resolves each equipped armor slot from the database and folds its modifiers in.
void applyEquipmentModifiers(const Equipment& equipment,
                             const data::FormDatabase& forms, StatModifiers& mods);

// The raw typed damage a weapon deals: each channel = base × (1 + scalingK ·
// <scalingAttribute> %), read from the attacker's current attacker attribute.
DamageEvent weaponDamageEvent(const data::WeaponForm& weapon,
                              const AbilitySystem& attacker);

// A charged heavy swing (docs/STATS.md §4): the weapon's two motion values
// multiply the damage channels and the posture hit, and the event is
// marked heavy — the only strike that can execute a critical.
void applyHeavyMotion(DamageEvent& event, const data::WeaponForm& weapon);

// An arrow headshot (docs/STATS.md §4): the damage channels × the
// shooter's critical multiplier, mitigated as usual — no execution.
void applyHeadshot(DamageEvent& event);

// Encumbrance (docs/STATS.md §3 Utility). Categories gate
// movement: penalties fold through StatModifiers (the §2.9-sanctioned
// channel), never by writing a stat directly.
enum class EncumbranceCategory { Light, Medium, Heavy, Overencumbered };

// One item's unit weight, whatever its form type (0 if unknown).
f32 itemWeight(const data::FormDatabase& forms, const core::Guid& item);

// Total carried weight: Σ stacks (weight × count).
f32 inventoryWeight(const data::FormDatabase& forms, const Inventory& inventory);

// light < 40% of max ≤ medium < 70% ≤ heavy ≤ 100% < overencumbered.
// A non-positive max reads as Light (stats not computed yet).
EncumbranceCategory encumbranceCategory(f32 weight, f32 maxEncumbrance);

// Display label ("light" / "medium" / "heavy" / "overencumbered").
const char* encumbranceLabel(EncumbranceCategory category);

// Folds the category's speed/acceleration penalties into `mods`
// (medium −25%/−44%, heavy −50%/−75%, overencumbered −75%/−75%).
void encumbranceModifiers(EncumbranceCategory category, StatModifiers& mods);

// ---- Follower base-kit lock + the auto-equip comparison ---------------------

// The item's `unremovable` flag, whatever its form type (the itemWeight
// resolution pattern). Unknown guid = false.
bool itemUnremovable(const data::FormDatabase& forms, const core::Guid& item);

// The item's headline power — the SAME datum the inventory UI's Power
// column shows (weapon: strongest typed channel, legacy `damage` as the
// 2D-era fallback; armor: slash mitigation). 0 for everything else.
f32 gearPower(const data::FormDatabase& forms, const core::Guid& item);

// The Equipment slot an item goes to (weapon, or the ArmorForm.slot name).
enum class GearSlot : u8 { Weapon, Head, Torso, Arms, Legs };

// The slot `item` would upgrade: its gearPower must STRICTLY beat the
// current occupant's (an empty slot counts 0 — any positive-power item
// beats it). nullopt = not equippable gear, an unknown slot name, or not
// better. The strict compare is what lets an unremovable base item act as
// a FLOOR, not a lock: only a genuinely better piece replaces it in-slot
// (the base item itself stays in the inventory — the transfer guard is
// separate).
std::optional<GearSlot> isUpgrade(const data::FormDatabase& forms,
                                  const core::Guid& item,
                                  const Equipment& equipment);

// The Equipment field for a slot (the toggleEquip slot mapping, shared).
core::Guid& gearSlotRef(Equipment& equipment, GearSlot slot);
const core::Guid& gearSlotRef(const Equipment& equipment, GearSlot slot);

// The ArmorForm.slot names, in GearSlot order after Weapon.
inline constexpr std::string_view kArmorSlotNames[] = { "head", "torso", "arms",
                                                        "legs" };
static_assert(std::size(kArmorSlotNames) == static_cast<size_t>(GearSlot::Legs),
              "kArmorSlotNames must mirror GearSlot after Weapon");

// The slot an ArmorForm.slot name designates; nullopt for an unknown name.
std::optional<GearSlot> armorSlotOf(std::string_view name);

// The status endurances an attribute drives: the derived threshold stat,
// its source attribute and the armor bonus that raises it. The elemental
// endurances follow the resist* stats instead (CharacterStats).
struct AttributeEndurance {
    const char* stat;
    const char* attribute;
    f32 data::ArmorForm::* armor;
};
inline constexpr AttributeEndurance kAttributeEndurances[] = {
    { "endurancePoison",  "dexterity",  &data::ArmorForm::endurancePoison },
    { "enduranceBleed",   "dexterity",  &data::ArmorForm::enduranceBleed },
    { "enduranceMental",  "alacrity",   &data::ArmorForm::enduranceMental },
    { "enduranceDisease", "alacrity",   &data::ArmorForm::enduranceDisease },
    { "enduranceCurse",   "perception", &data::ArmorForm::enduranceCurse },
    { "enduranceDeath",   "perception", &data::ArmorForm::enduranceDeath },
};

} // namespace gameplay
