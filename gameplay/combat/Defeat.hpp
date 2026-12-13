#pragma once

#include <optional>
#include <span>

#include "engine/core/Defines.hpp"
#include "engine/core/Rng.hpp"
#include "gameplay/inventory/Inventory.hpp"

namespace data {
class FormDatabase;
}

// The defeated player (docs/STATS.md §4): the enemies standing over him
// decide his fate — one may finish him, otherwise one robs him and they
// all lose interest. Pure and headless; the scene picks the enemies and
// applies the outcome.

namespace gameplay {

// Each enemy rolls its finish chance (ActorForm.finishChance) on `rng`,
// in the caller's order (deterministic, §8); the first success finishes
// him. Returns that enemy's index, nullopt when every one spared him.
std::optional<size_t> rollFinisher(std::span<const f32> finishChances,
                                   core::Rng& rng);

// Robs a defeated actor into `looter`: every precious stack
// (ItemForm.precious) first, then ONE worn piece drawn on `rng` among the
// equipped slots, whose slot is emptied. Unremovable items stay, and no
// slot is left naming an item the victim no longer carries. Returns what
// was taken, in taking order.
vector<ItemStack> robDefeated(Inventory& victim, Equipment& equipment,
                              Inventory& looter,
                              const data::FormDatabase& forms,
                              core::Rng& rng);

} // namespace gameplay
