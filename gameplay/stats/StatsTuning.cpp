#include "gameplay/stats/StatsTuning.hpp"

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "gameplay/ability/Tags.hpp"
#include "gameplay/stats/Injuries.hpp" // registerInjuryTags
#include "gameplay/stats/Survival.hpp" // registerSurvivalTags

namespace gameplay {

namespace {
const core::Guid kStatsTuningGuid =
    *core::Guid::fromString("57a70000-0000-4000-8000-000000000001");
const core::Guid kCombatTuningGuid =
    *core::Guid::fromString("57a70000-0000-4000-8000-000000000002");
const core::Guid kFollowerTuningGuid =
    *core::Guid::fromString("57a70000-0000-4000-8000-000000000003");
const core::Guid kPlayerFeelTuningGuid =
    *core::Guid::fromString("57a70000-0000-4000-8000-000000000004");
const core::Guid kNpcTuningGuid =
    *core::Guid::fromString("57a70000-0000-4000-8000-000000000005");
} // namespace

void registerStatsFormTypes(data::FormTypeRegistry& registry) {
    registry.registerFormType<StatsTuningForm>();
    registry.registerFormType<CombatTuningForm>();
    registry.registerFormType<NpcTuningForm>();
    registry.registerFormType<FollowerTuningForm>();
    registry.registerFormType<PlayerFeelTuningForm>();
    // Afflictions and drugs are EffectForms: nothing to register for them.
}

void registerStatsRuntimeTags(GameplayTagRegistry& tags) {
    registerInjuryTags(tags);
    registerSurvivalTags(tags);
}

void registerCharacterRuntimeTags(GameplayTagRegistry& tags) {
    // The vocabulary tickCharacter / the buildup / the damage path assume:
    // life state, the combat statuses, the ten buildup tags, exhaustion,
    // plus the stats runtime tags (injuries, survival). Registration is
    // idempotent, so scenes freely add their own vocabulary on top.
    for (std::string_view tag :
         { tags::Dead, tags::Staggered, tags::Paralyzed,
           tags::Downed,            // 0 HP: unconscious (updateLifeState)
           tags::Stabilized,        // unconscious, no longer dying
           tags::Tending,           // kneeling by an unconscious ally
           tags::FollowerProtected, // the followerActive mirror
           tags::Exhausted, tags::Shaken, tags::CriticalWeakness,
           tags::Blocking,  // the raised guard
           tags::Dodging,   // dodge i-frames (grantedTag — a tag the
                            // registry doesn't know is granted SILENTLY
                            // as nothing)
           tags::Resting,   // furniture effects (SeatRest...)
           tags::Sneaking,  // sneak toggle (detection + step audio)
           std::string_view { "Cooldown.Dodge" },
           std::string_view { "Cooldown.Attack" } }) {
        tags.registerTag(tag);
    }
    for (std::string_view statusTag :
         { tags::Poisoned, tags::Bleeding, tags::Mental,
           tags::Diseased, tags::Cursed, tags::Dying,
           tags::HarmonyBroken, tags::Ignited, tags::Glaciated,
           tags::Electrocuted }) {
        tags.registerTag(statusTag);
    }
    registerStatsRuntimeTags(tags);
}

GameTuning resolveGameTuning(const data::FormDatabase& forms) {
    return {
        data::resolveSingleton<StatsTuningForm>(forms, kStatsTuningGuid),
        data::resolveSingleton<CombatTuningForm>(forms, kCombatTuningGuid),
        data::resolveSingleton<NpcTuningForm>(forms, kNpcTuningGuid),
        data::resolveSingleton<FollowerTuningForm>(forms, kFollowerTuningGuid),
        data::resolveSingleton<PlayerFeelTuningForm>(forms, kPlayerFeelTuningGuid),
    };
}

} // namespace gameplay
