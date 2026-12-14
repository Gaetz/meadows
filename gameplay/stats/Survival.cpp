#include "gameplay/stats/Survival.hpp"

#include <algorithm>

#include "gameplay/ability/Attributes.hpp" // AttributeSet

namespace gameplay {

namespace {

static const char* kSurvivalAmberTag  = "Internal.SurvivalAmber";
static const char* kSurvivalGarnetTag = "Internal.SurvivalGarnet";

// Linear contribution: 0 at/above threshold, down to survivalResonanceAtEmpty at 0.
f32 needResonance(f32 value, const GameTuning& t) {
    if (value >= t.stats.survivalThreshold) {
        return 0.0f;
    }
    return (t.stats.survivalThreshold - value) / t.stats.survivalThreshold *
           t.stats.survivalResonanceAtEmpty;
}

// One need slot: a single infinite resonance offset, none at magnitude 0.
void applySurvivalEffect(const char* tagName, const char* attribute, f32 magnitude,
                         AbilitySystem& system, AttributeSet& vitals,
                         const GameplayTagRegistry& tags) {
    const TaggedModifier wanted { attribute, ModifierOp::Add, magnitude };
    syncTaggedEffects(vitals, system, tags, tagName,
                      magnitude == 0.0f ? std::span<const TaggedModifier> {}
                                        : std::span<const TaggedModifier> { &wanted, 1 });
}

} // namespace

void tickSurvival(Survival& survival, f64 gameDt, const GameTuning& tuning,
                  bool resting) {
    const f64 hours = gameDt / 3600.0;
    const f64 hungerFactor = resting ? static_cast<f64>(tuning.stats.restingHungerFactor) : 1.0;
    const f64 thirstFactor = resting ? static_cast<f64>(tuning.stats.restingThirstFactor) : 1.0;
    survival.hunger = std::max(
        0.0f, survival.hunger -
                  static_cast<f32>(hours * hungerFactor / tuning.stats.hungerHoursPerPoint));
    survival.thirst = std::max(
        0.0f, survival.thirst -
                  static_cast<f32>(hours * thirstFactor / tuning.stats.thirstHoursPerPoint));
    survival.sleep = std::max(
        0.0f, survival.sleep - static_cast<f32>(hours / tuning.stats.sleepHoursPerPoint));
}

void updateSurvivalEffects(Survival& survival, AbilitySystem& system,
                           AttributeSet& vitals, const GameplayTagRegistry& tags,
                           const GameTuning& tuning) {
    const f32 amberDelta = needResonance(survival.hunger, tuning)
                         + needResonance(survival.thirst, tuning);
    const f32 garnetDelta = needResonance(survival.sleep, tuning);

    applySurvivalEffect(kSurvivalAmberTag, "amber", amberDelta,
                        system, vitals, tags);
    applySurvivalEffect(kSurvivalGarnetTag, "garnet", garnetDelta,
                        system, vitals, tags);
}

void registerSurvivalTags(GameplayTagRegistry& tags) {
    tags.registerTag(kSurvivalAmberTag);
    tags.registerTag(kSurvivalGarnetTag);
}

} // namespace gameplay
