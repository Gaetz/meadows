#include <doctest/doctest.h>

#include "gameplay/combat/CombatAi.hpp"
#include "world/ai/Perception.hpp" // alertTo (the call-for-help intel)

// The combat move decision (one flat sim-pure function)
// and the call-for-help intel handoff.

using gameplay::chooseCombatMove;
using gameplay::CombatMove;
using gameplay::CombatSituation;

TEST_CASE("the combat move follows range, cooldown, sight and courage") {
    CombatSituation s;
    s.attackRange = 1.7f;
    s.preferredRange = 3.0f;
    s.canSee = true;

    // In range, ready: strike.
    s.distance = 1.5f;
    CHECK(chooseCombatMove(s) == CombatMove::Strike);

    // In range but cooling: circle instead of standing still.
    s.cooldownSeconds = 1.0f;
    CHECK(chooseCombatMove(s) == CombatMove::Strafe);
    // Still cooling inside the preferred band: keep circling.
    s.distance = 2.6f;
    CHECK(chooseCombatMove(s) == CombatMove::Strafe);

    // Ready again there, out of reach: step in, for the circle runs just
    // out of reach of a target that stands still.
    s.cooldownSeconds = 0.0f;
    CHECK(chooseCombatMove(s) == CombatMove::Approach);
    s.cooldownSeconds = 1.0f;

    // Beyond the band: close in (cooling or not).
    s.distance = 6.0f;
    CHECK(chooseCombatMove(s) == CombatMove::Approach);
    s.cooldownSeconds = 0.0f;
    CHECK(chooseCombatMove(s) == CombatMove::Approach);

    // No sight: investigate, regardless of ranges.
    s.distance = 1.0f;
    s.canSee = false;
    CHECK(chooseCombatMove(s) == CombatMove::Approach);
    s.canSee = true;

    // A swing in flight plays out on the spot.
    s.swinging = true;
    s.distance = 5.0f;
    CHECK(chooseCombatMove(s) == CombatMove::Strike);
    s.swinging = false;

    // Courage 0.75: fights at 30% health, breaks below 25% — even
    // mid-strike-range, even blind.
    s.distance = 1.0f;
    s.healthFraction = 0.30f;
    CHECK(chooseCombatMove(s) == CombatMove::Strike);
    s.healthFraction = 0.20f;
    CHECK(chooseCombatMove(s) == CombatMove::Flee);
    // A braver soul (0.9) still fights at 20%.
    s.courage = 0.9f;
    CHECK(chooseCombatMove(s) == CombatMove::Strike);

    // A prostrate target in range: charge the heavy (the execution).
    s.targetOpen = true;
    CHECK(chooseCombatMove(s) == CombatMove::Heavy);
    s.cooldownSeconds = 1.0f; // cooling: still circles
    CHECK(chooseCombatMove(s) == CombatMove::Strafe);
}

TEST_CASE("a comrade's call is fresh intel: straight to Alert at the "
          "reported position") {
    world::Perception p;
    p.memorySeconds = 2.0f;
    CHECK(world::awareState(p) == world::AwareState::Calm);

    world::alertTo(p, { 12.0f, 0.0f, -4.0f });
    CHECK(world::awareState(p) == world::AwareState::Alert);
    CHECK(p.lastKnownPos.x == doctest::Approx(12.0f));

    // The report counts as a sighting: full memory before the hunt
    // degrades into a search.
    world::updatePerception(p, false, {}, 1.5f);
    CHECK(world::awareState(p) == world::AwareState::Alert);
    world::updatePerception(p, false, {}, 1.0f);
    CHECK(world::awareState(p) == world::AwareState::Searching);
}

TEST_CASE("brain move names map back to moves; anything else falls "
          "through") {
    CHECK(gameplay::parseCombatMove("approach") == CombatMove::Approach);
    CHECK(gameplay::parseCombatMove("strike") == CombatMove::Strike);
    CHECK(gameplay::parseCombatMove("strafe") == CombatMove::Strafe);
    CHECK(gameplay::parseCombatMove("flee") == CombatMove::Flee);
    CHECK(gameplay::parseCombatMove("heavy") == CombatMove::Heavy);
    CHECK(!gameplay::parseCombatMove("").has_value());
    CHECK(!gameplay::parseCombatMove("Strike").has_value()); // exact names
    CHECK(!gameplay::parseCombatMove("dance").has_value());
}

TEST_CASE("combat role: the finisher, the support band and bare hands have "
          "the last word on the brain's move") {
    using gameplay::resolveCombatMove;
    CombatSituation s;
    s.distance = 1.0f;
    s.attackRange = 1.8f;
    // No role: the brain's move stands, whatever it is.
    for (const CombatMove move : { CombatMove::Approach, CombatMove::Strike,
                                   CombatMove::Strafe, CombatMove::Flee,
                                   CombatMove::Heavy }) {
        CHECK(resolveCombatMove(move, s) == move);
    }

    // A support band never closes in: inside three quarters of the band
    // it backs off, else it circles; a strafe or a flee stays as it is.
    s.supportBand = true;
    s.supportDistance = 8.0f;
    s.distance = 5.0f;
    CHECK(resolveCombatMove(CombatMove::Strike, s) == CombatMove::Flee);
    CHECK(resolveCombatMove(CombatMove::Approach, s) == CombatMove::Flee);
    s.distance = 7.0f;
    CHECK(resolveCombatMove(CombatMove::Heavy, s) == CombatMove::Strafe);
    CHECK(resolveCombatMove(CombatMove::Approach, s) == CombatMove::Strafe);
    CHECK(resolveCombatMove(CombatMove::Flee, s) == CombatMove::Flee);
    s.supportBand = false;

    // Bare hands run from a weapon, and fight bare hands with fists.
    s.bareHanded = true;
    CHECK(resolveCombatMove(CombatMove::Strike, s) == CombatMove::Strike);
    s.targetArmed = true;
    CHECK(resolveCombatMove(CombatMove::Strike, s) == CombatMove::Flee);
    CHECK(resolveCombatMove(CombatMove::Approach, s) == CombatMove::Flee);
    CHECK(resolveCombatMove(CombatMove::Strafe, s) == CombatMove::Strafe);

    // The finisher walks up and strikes the heavy, whatever else holds.
    s.finishing = true;
    s.distance = 6.0f;
    CHECK(resolveCombatMove(CombatMove::Flee, s) == CombatMove::Approach);
    s.distance = 1.0f;
    CHECK(resolveCombatMove(CombatMove::Strafe, s) == CombatMove::Heavy);
    s.supportBand = true;
    CHECK(resolveCombatMove(CombatMove::Strike, s) == CombatMove::Heavy);
}
