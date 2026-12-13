#include "gameplay/combat/Defeat.hpp"

#include "data/forms/CoreForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "gameplay/stats/EquipmentStats.hpp" // gearSlotRef, itemUnremovable

namespace gameplay {

namespace {

bool itemPrecious(const data::FormDatabase& forms, const core::Guid& item) {
    const auto* form = forms.find<data::ItemForm>(item);
    return form && form->precious;
}

constexpr GearSlot kGearSlots[] = { GearSlot::Weapon, GearSlot::Head,
                                    GearSlot::Torso, GearSlot::Arms,
                                    GearSlot::Legs };

} // namespace

std::optional<size_t> rollFinisher(std::span<const f32> finishChances,
                                   core::Rng& rng) {
    for (size_t i = 0; i < finishChances.size(); ++i) {
        if (rng.chance(static_cast<f64>(finishChances[i]))) {
            return i;
        }
    }
    return std::nullopt;
}

vector<ItemStack> robDefeated(Inventory& victim, Equipment& equipment,
                              Inventory& looter,
                              const data::FormDatabase& forms,
                              core::Rng& rng) {
    vector<ItemStack> taken;
    // A copy: the transfer edits the victim's stacks under the loop.
    const vector<ItemStack> carried = victim.items;
    for (const ItemStack& stack : carried) {
        if (stack.count <= 0 || !itemPrecious(forms, stack.item) ||
            itemUnremovable(forms, stack.item)) {
            continue;
        }
        if (removeItem(victim, stack.item, stack.count)) {
            addItem(looter, stack.item, stack.count);
            taken.push_back(stack);
        }
    }
    vector<GearSlot> worn;
    for (const GearSlot slot : kGearSlots) {
        const core::Guid item = gearSlotRef(equipment, slot);
        if (item.isValid() && itemCount(victim, item) > 0 &&
            !itemUnremovable(forms, item)) {
            worn.push_back(slot);
        }
    }
    if (!worn.empty()) {
        const GearSlot slot = worn[static_cast<size_t>(
            rng.range(0, static_cast<i32>(worn.size()) - 1))];
        const core::Guid item = gearSlotRef(equipment, slot);
        removeItem(victim, item, 1);
        addItem(looter, item, 1);
        taken.push_back({ item, 1 });
    }
    for (const GearSlot slot : kGearSlots) {
        core::Guid& item = gearSlotRef(equipment, slot);
        if (item.isValid() && itemCount(victim, item) <= 0) {
            item = core::Guid {};
        }
    }
    return taken;
}

} // namespace gameplay
