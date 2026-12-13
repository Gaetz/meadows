#include "game/scenes/Pickpocket.hpp"

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp> // the victim's facing

#include "data/forms/CoreForms.hpp" // ItemForm
#include "data/forms/FormDatabase.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/inventory/Pickpocket.hpp"
#include "gameplay/stats/StatsTuning.hpp"
#include "world/scene/Components.hpp" // world::Transform

namespace game {

std::optional<f32> pickpocketChanceFor(const data::FormDatabase& forms,
                                       const gameplay::StatsTuningForm& tuning,
                                       ecs::Entity thief, ecs::Entity victim,
                                       const core::Guid& item) {
    if (!thief.is_alive() || !victim.is_alive() ||
        !thief.has<gameplay::AbilitySystem>() ||
        !victim.has<gameplay::AbilitySystem>() ||
        !victim.has<gameplay::Inventory>() ||
        !thief.has<world::Transform>() || !victim.has<world::Transform>()) {
        return std::nullopt;
    }
    if (victim.has<gameplay::Equipment>() &&
        gameplay::wears(victim.get<gameplay::Equipment>(), item)) {
        return std::nullopt; // what he wears stays on him
    }
    const i32 count =
        gameplay::itemCount(victim.get<gameplay::Inventory>(), item);
    if (count <= 0) {
        return std::nullopt;
    }
    gameplay::PickpocketOdds odds;
    odds.stealth = gameplay::currentValueOf(
        thief.get<gameplay::AbilitySystem>(), gameplay::attr("stealth"));
    odds.perception = gameplay::currentValueOf(
        victim.get<gameplay::AbilitySystem>(), gameplay::attr("perception"));
    if (const auto* form = forms.find<data::ItemForm>(item)) {
        odds.weight = form->weight * static_cast<f32>(count);
        odds.value = static_cast<f32>(form->goldValue) * static_cast<f32>(count);
    }
    // He looks toward the thief: the thief stands inside his facing cone.
    const auto& victimTransform = victim.get<world::Transform>();
    Vec3 toThief = thief.get<world::Transform>().position -
                   victimTransform.position;
    toThief.y = 0.0f;
    if (glm::length(toThief) > 1.0e-3f) {
        const Vec3 facing = victimTransform.rotation * Vec3 { 0.0f, 0.0f, 1.0f };
        const f32 halfCone =
            glm::radians(tuning.pickpocketFacedDegrees) * 0.5f;
        odds.faced = glm::dot(glm::normalize(toThief),
                              glm::normalize(Vec3 { facing.x, 0.0f,
                                                    facing.z })) >=
                     std::cos(halfCone);
    }
    return gameplay::pickpocketChance(odds, tuning);
}

} // namespace game
