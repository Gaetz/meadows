#include <doctest/doctest.h>

#include "gameplay/actors/Climbing.hpp"

using namespace gameplay;

namespace {

LadderClimb ladder() {
    return { { 10.0f, -11.0f, 4.0f }, { 1.0f, 0.0f, 0.0f }, 11.0f };
}

} // namespace

TEST_CASE("climbing: a climber goes up at the given speed and steps off") {
    const LadderClimb l = ladder();
    f32 at = climbStart(l, l.foot.y);
    CHECK(at == 0.0f);
    i32 steps = 0;
    ClimbExit exit = ClimbExit::None;
    while (exit == ClimbExit::None && steps < 10000) {
        exit = climbStep(l, at, 1.0f, false, 2.0f, 0.1f);
        ++steps;
    }
    CHECK(exit == ClimbExit::Top);
    CHECK(steps == doctest::Approx(55).epsilon(0.05)); // 11 m at 2 m/s
    // Off the top: on the upper floor, past the ladder the way he faced.
    const Vec3 top = climbTopOut(l);
    CHECK(top.y == doctest::Approx(0.0f));
    CHECK(top.x > l.foot.x + 1.0f);
    CHECK(top.z == l.foot.z);
}

TEST_CASE("climbing: back at the foot going down ends the climb there") {
    const LadderClimb l = ladder();
    f32 at = 0.5f;
    CHECK(climbStep(l, at, -1.0f, false, 2.0f, 0.1f) == ClimbExit::None);
    CHECK(at == doctest::Approx(0.3f));
    CHECK(climbStep(l, at, -1.0f, false, 2.0f, 0.1f) == ClimbExit::None);
    CHECK(climbStep(l, at, -1.0f, false, 2.0f, 0.1f) == ClimbExit::Bottom);
    CHECK(at == 0.0f);
    // Standing still at the foot is still being on the ladder.
    CHECK(climbStep(l, at, 0.0f, false, 2.0f, 0.1f) == ClimbExit::None);
}

TEST_CASE("climbing: letting go drops the climber where he is") {
    const LadderClimb l = ladder();
    f32 at = 6.0f;
    CHECK(climbStep(l, at, 1.0f, true, 2.0f, 0.1f) == ClimbExit::LetGo);
    CHECK(at == 6.0f);
}

TEST_CASE("climbing: the climber hangs off the ladder on its climbing side") {
    const LadderClimb l = ladder();
    const Vec3 mid = climbPosition(l, 5.0f);
    CHECK(mid.y == doctest::Approx(-6.0f));
    CHECK(mid.x < l.foot.x);
    // Grabbed half way up, the climb starts half way up.
    CHECK(climbStart(l, -5.5f) == doctest::Approx(5.5f));
    CHECK(climbStart(l, 40.0f) == l.height);
    CHECK(climbStart(l, -40.0f) == 0.0f);
}
