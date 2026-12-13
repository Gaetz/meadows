#include "gameplay/combat/Combat.hpp"

#include "gameplay/ability/Tags.hpp"
#include "gameplay/stats/Damage.hpp" // CombatState

namespace gameplay {

namespace {

void dropTag(AbilitySystem& system, const GameplayTagRegistry& registry,
             std::string_view name) {
    if (const auto tag = registry.find(name); tag && system.tags.has(*tag)) {
        system.tags.remove(*tag, registry);
    }
}

void grantTag(AbilitySystem& system, const GameplayTagRegistry& registry,
              std::string_view name) {
    if (const auto tag = registry.find(name); tag && !system.tags.has(*tag)) {
        system.tags.add(*tag, registry);
    }
}

} // namespace

void updateLifeState(AbilitySystem& system, const GameplayTagRegistry& registry,
                     CombatState* combat) {
    const auto dead = registry.find(tags::Dead);
    if (!dead) {
        return;
    }
    const bool atZero = currentValueOf(system, attr("health")) <= 0.0f;
    if (!atZero) {
        dropTag(system, registry, tags::Dead);
        dropTag(system, registry, tags::Downed);
        dropTag(system, registry, tags::Stabilized);
        if (combat) {
            combat->dead = false;
            combat->unconsciousHours = 0.0f;
            combat->wakeHours = 0.0f;
            combat->selfStabilizeRollHours = 0.0f;
        }
        return;
    }
    if (system.tags.has(*dead) || (combat && combat->dead)) {
        // A corpse is never also down (the dead-edge consumers rely on it).
        killActor(system, registry, combat);
        return;
    }
    grantTag(system, registry, tags::Downed);
}

bool downedOrDead(const AbilitySystem& system,
                  const GameplayTagRegistry& registry) {
    const auto downed = registry.find(tags::Downed);
    const auto dead = registry.find(tags::Dead);
    return (downed && system.tags.has(*downed)) ||
           (dead && system.tags.has(*dead));
}

void killActor(AbilitySystem& system, const GameplayTagRegistry& registry,
               CombatState* combat) {
    grantTag(system, registry, tags::Dead);
    dropTag(system, registry, tags::Downed);
    dropTag(system, registry, tags::Stabilized);
    if (combat) {
        combat->dead = true;
        combat->unconsciousHours = 0.0f;
        combat->wakeHours = 0.0f;
        combat->selfStabilizeRollHours = 0.0f;
    }
}

bool performAttack(const AbilityForm& ability,
                   AttributeSet& casterSet, AbilitySystem& casterSystem,
                   AttributeSet& targetSet, AbilitySystem& targetSystem,
                   StatusBuildup* targetBuildup, const AbilityContext& ctx) {
    const auto downed = ctx.tags.find(tags::Downed);
    const bool wasDowned = downed && targetSystem.tags.has(*downed);
    const bool activated = tryActivate(ability, casterSet, casterSystem,
                                       targetSet, targetSystem, targetBuildup,
                                       ctx);
    if (activated && wasDowned) {
        killActor(targetSystem, ctx.tags, nullptr); // finishing (§4)
    } else if (activated) {
        updateLifeState(targetSystem, ctx.tags);
    }
    return activated;
}

} // namespace gameplay
