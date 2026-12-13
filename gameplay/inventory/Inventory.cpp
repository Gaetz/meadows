#include "gameplay/inventory/Inventory.hpp"

#include "engine/core/Assert.hpp"
#include "engine/ecs/World.hpp"

namespace gameplay {

void registerInventoryComponents(ecs::World& world) {
    world.handle().component<Inventory>(); // runtime-only (container)
    world.registerComponent<Equipment>();  // reflected
}

void addItem(Inventory& inventory, const core::Guid& item, i32 count) {
    ENGINE_ASSERT_MSG(count > 0, "addItem: count {} must be positive", count);
    if (count <= 0) {
        return;
    }
    for (ItemStack& stack : inventory.items) {
        if (stack.item == item) {
            stack.count += count;
            return;
        }
    }
    inventory.items.push_back({ item, count });
}

bool removeItem(Inventory& inventory, const core::Guid& item, i32 count) {
    ENGINE_ASSERT_MSG(count > 0, "removeItem: count {} must be positive",
                      count);
    if (count <= 0) {
        return false;
    }
    for (auto it = inventory.items.begin(); it != inventory.items.end(); ++it) {
        if (it->item == item) {
            if (it->count < count) {
                return false;
            }
            it->count -= count;
            if (it->count == 0) {
                inventory.items.erase(it);
            }
            return true;
        }
    }
    return false;
}

i32 itemCount(const Inventory& inventory, const core::Guid& item) {
    for (const ItemStack& stack : inventory.items) {
        if (stack.item == item) {
            return stack.count;
        }
    }
    return 0;
}

void transferAllItems(Inventory& from, Inventory& to) {
    // The burial transfer. Route through addItem so a stack
    // of an item the target already holds merges instead of doubling.
    for (const ItemStack& stack : from.items) {
        if (stack.count > 0) {
            addItem(to, stack.item, stack.count);
        }
    }
    from.items.clear();
}

void equip(Equipment& equipment, const core::Guid& weapon) {
    equipment.weapon = weapon;
}

bool wears(const Equipment& equipment, const core::Guid& item) {
    return item.isValid() &&
           (equipment.weapon == item || equipment.head == item ||
            equipment.torso == item || equipment.arms == item ||
            equipment.legs == item);
}

void unequip(Equipment& equipment) {
    equipment.weapon = {};
}

} // namespace gameplay
