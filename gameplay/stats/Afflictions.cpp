#include "gameplay/stats/Afflictions.hpp"

namespace gameplay {

bool inflictEffect(AttributeSet& vitals, AbilitySystem& system,
                   const EffectForm& effect, f32 channelResonance,
                   f64 baseChance, core::Rng& rng,
                   const GameplayTagRegistry& tags) {
    if (!rollUnderDissonance(baseChance, channelResonance, rng)) {
        return false;
    }
    // Re-infliction refreshes the timer: remove any existing effect with the same
    // grantedTag, then apply fresh.
    if (!effect.grantedTag.empty()) {
        if (const auto tag = tags.find(effect.grantedTag)) {
            removeEffectsByGrantedTag(system, *tag, tags);
        }
    }
    applyEffect(vitals, system, effect, tags);
    return true;
}

} // namespace gameplay
