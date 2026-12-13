#pragma once

#include <optional>

#include "engine/core/Defines.hpp"
#include "engine/core/Guid.hpp"
#include "engine/ecs/World.hpp" // ecs::Entity

namespace data {
class FormDatabase;
}
namespace gameplay {
struct StatsTuningForm;
}

namespace game {

// The thief's odds on one stack of the victim's bag (docs/STATS.md §4,
// gameplay::pickpocketChance): his stealth against the victim's
// perception, the whole stack's weight and value, and whether the victim
// looks toward him. Nullopt when the stack cannot be lifted: worn, gone,
// or either party missing.
std::optional<f32> pickpocketChanceFor(const data::FormDatabase& forms,
                                       const gameplay::StatsTuningForm& tuning,
                                       ecs::Entity thief, ecs::Entity victim,
                                       const core::Guid& item);

} // namespace game
