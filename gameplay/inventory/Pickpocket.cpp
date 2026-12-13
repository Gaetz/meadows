#include "gameplay/inventory/Pickpocket.hpp"

#include <glm/glm.hpp>

#include "gameplay/stats/StatsTuning.hpp"

namespace gameplay {

f32 pickpocketChance(const PickpocketOdds& odds,
                     const StatsTuningForm& tuning) {
    f32 chance = tuning.pickpocketBaseChance +
                 (odds.stealth - odds.perception) * tuning.pickpocketPerStealth -
                 odds.weight * tuning.pickpocketPerKg -
                 odds.value * tuning.pickpocketPerValue;
    if (odds.faced) {
        chance *= tuning.pickpocketFacedFactor;
    }
    return glm::clamp(chance, tuning.pickpocketMinChance,
                      tuning.pickpocketMaxChance);
}

} // namespace gameplay
