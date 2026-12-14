#include "gameplay/inventory/Pickpocket.hpp"

#include <glm/glm.hpp>

#include "gameplay/stats/StatsTuning.hpp"

namespace gameplay {

f32 pickpocketChance(const PickpocketOdds& odds,
                     const GameTuning& tuning) {
    f32 chance = tuning.feel.pickpocketBaseChance +
                 (odds.stealth - odds.perception) * tuning.feel.pickpocketPerStealth -
                 odds.weight * tuning.feel.pickpocketPerKg -
                 odds.value * tuning.feel.pickpocketPerValue;
    if (odds.faced) {
        chance *= tuning.feel.pickpocketFacedFactor;
    }
    return glm::clamp(chance, tuning.feel.pickpocketMinChance,
                      tuning.feel.pickpocketMaxChance);
}

} // namespace gameplay
