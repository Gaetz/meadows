#include <doctest/doctest.h>

#include "gameplay/combat/WeaponCarry.hpp"

using namespace gameplay;

TEST_CASE("weapon carry: out and away take their time, and turn back halfway") {
    WeaponCarry carry;
    CHECK(carry.ready()); // an adventurer starts with it in hand
    putAway(carry);
    CHECK_FALSE(carry.ready());
    CHECK(carry.out());
    tickCarry(carry, 0.3f, 0.5f, 0.6f);
    CHECK(carry.done == doctest::Approx(0.5f));
    // A change of mind goes back from where it is.
    takeOut(carry);
    CHECK(carry.phase == CarryPhase::Drawing);
    CHECK(carry.done == doctest::Approx(0.5f));
    tickCarry(carry, 0.2f, 0.5f, 0.6f);
    CHECK_FALSE(carry.ready());
    tickCarry(carry, 0.1f, 0.5f, 0.6f);
    CHECK(carry.ready());
    // All the way.
    putAway(carry);
    tickCarry(carry, 1.0f, 0.5f, 0.6f);
    CHECK_FALSE(carry.out());
    putAway(carry); // twice changes nothing
    CHECK(carry.phase == CarryPhase::Away);

    // Another weapon: out is taken out anew, away stays away.
    changeWeapon(carry);
    CHECK_FALSE(carry.out());
    takeOut(carry);
    tickCarry(carry, 0.25f, 0.5f, 0.6f);
    changeWeapon(carry);
    CHECK(carry.phase == CarryPhase::Drawing);
    CHECK(carry.done == 0.0f);
    // One that takes no time (bare hands) is ready at the next tick.
    tickCarry(carry, 0.01f, 0.0f, 0.0f);
    CHECK(carry.ready());
}
