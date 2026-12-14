#include <doctest/doctest.h>

#include "gameplay/inventory/Pickpocket.hpp"
#include "gameplay/stats/StatsTuning.hpp"

using gameplay::PickpocketOdds;
using gameplay::pickpocketChance;

TEST_CASE("pickpocket: even stats and a weightless trifle give the base chance") {
    const gameplay::GameTuning tuning;
    const PickpocketOdds odds { 6.0f, 6.0f, 0.0f, 0.0f, false };
    CHECK(pickpocketChance(odds, tuning) ==
          doctest::Approx(tuning.feel.pickpocketBaseChance));
}

TEST_CASE("pickpocket: stealth helps, weight and value hurt, a gaze halves") {
    const gameplay::GameTuning tuning;
    const PickpocketOdds even { 6.0f, 6.0f, 1.0f, 20.0f, false };
    const f32 base = pickpocketChance(even, tuning);

    PickpocketOdds sly = even;
    sly.stealth = 10.0f;
    CHECK(pickpocketChance(sly, tuning) > base);

    PickpocketOdds heavy = even;
    heavy.weight = 5.0f;
    CHECK(pickpocketChance(heavy, tuning) < base);

    PickpocketOdds dear = even;
    dear.value = 200.0f;
    CHECK(pickpocketChance(dear, tuning) < base);

    PickpocketOdds faced = even;
    faced.faced = true;
    CHECK(pickpocketChance(faced, tuning) ==
          doctest::Approx(base * tuning.feel.pickpocketFacedFactor));
}

TEST_CASE("pickpocket: the chance stays within its bounds") {
    const gameplay::GameTuning tuning;
    const PickpocketOdds hopeless { 0.0f, 20.0f, 50.0f, 5000.0f, true };
    CHECK(pickpocketChance(hopeless, tuning) ==
          doctest::Approx(tuning.feel.pickpocketMinChance));
    const PickpocketOdds certain { 40.0f, 0.0f, 0.0f, 0.0f, false };
    CHECK(pickpocketChance(certain, tuning) ==
          doctest::Approx(tuning.feel.pickpocketMaxChance));
}
