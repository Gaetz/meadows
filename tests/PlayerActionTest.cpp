#include <doctest/doctest.h>
#include "gameplay/combat/PlayerAction.hpp"

using gameplay::decidePlayerAction;
using gameplay::PlayerAction;
using gameplay::PlayerActionInputs;

TEST_CASE("player action: plain frames are Idle") {
    // Nothing pressed, nothing in flight: Idle, drawn or sheathed.
    PlayerActionInputs in;
    CHECK(decidePlayerAction(in) == PlayerAction::Idle);
    in.weaponDrawn = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Idle);
}

TEST_CASE("player action: the guard needs a DRAWN melee weapon") {
    // RMB with the weapon sheathed raises nothing...
    PlayerActionInputs in;
    in.blockHeld = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Idle);
    // ...drawn, it is the raised guard.
    in.weaponDrawn = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Blocking);
}

TEST_CASE("player action: a bow raises no guard") {
    // RMB with a ranged weapon grants no guard — a bow is not a
    // shield.
    PlayerActionInputs in;
    in.weaponDrawn = true;
    in.rangedWeapon = true;
    in.blockHeld = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Idle);
    // A charge in flight stays a draw even with RMB held.
    in.drawingBow = true;
    CHECK(decidePlayerAction(in) == PlayerAction::DrawingBow);
}

TEST_CASE("player action: a stagger drops the guard, cuts the draw and "
          "refuses the dodge (STATS.md §4)") {
    PlayerActionInputs in;
    in.weaponDrawn = true;
    in.staggered = true;
    in.blockHeld = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Idle); // guard drops
    in.blockHeld = false;
    in.dodgeRequested = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Idle); // no dodge
    in.dodgeRequested = false;
    in.drawingBow = true;
    in.rangedWeapon = true;
    // Idle while a charge is up = the controller releases it (the
    // arrow stays nocked).
    CHECK(decidePlayerAction(in) == PlayerAction::Idle);
}

TEST_CASE("player action: a swing in flight outlasts everything") {
    // The guard waits for the swing to land...
    PlayerActionInputs in;
    in.weaponDrawn = true;
    in.swingInFlight = true;
    in.blockHeld = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Swinging);
    // ...a stagger doesn't cancel the arc already travelling...
    in.blockHeld = false;
    in.staggered = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Swinging);
    // ...and a dodge tap mid-swing is refused.
    in.staggered = false;
    in.dodgeRequested = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Swinging);
}

TEST_CASE("player action: the dodge tap wins an otherwise idle frame") {
    PlayerActionInputs in;
    in.weaponDrawn = true;
    in.dodgeRequested = true;
    CHECK(decidePlayerAction(in) == PlayerAction::Dodging);
    // Exclusive actions: an in-flight draw keeps the frame.
    in.drawingBow = true;
    in.rangedWeapon = true;
    CHECK(decidePlayerAction(in) == PlayerAction::DrawingBow);
}

TEST_CASE("body control: the life state, then the hands, then the knock-down, "
          "then the reel") {
    using gameplay::BodyControl;
    using gameplay::decideBodyControl;
    gameplay::BodyControlInputs in;
    CHECK(decideBodyControl(in) == BodyControl::Free);
    in.staggered = true;
    CHECK(decideBodyControl(in) == BodyControl::Staggered);
    in.prostrate = true;
    CHECK(decideBodyControl(in) == BodyControl::Prostrate);
    in.grabbing = true;
    CHECK(decideBodyControl(in) == BodyControl::Grabbing);
    in.carrying = true;
    CHECK(decideBodyControl(in) == BodyControl::Carrying);
    in.kneeling = true;
    CHECK(decideBodyControl(in) == BodyControl::Kneeling);
    in.outOfFight = true;
    CHECK(decideBodyControl(in) == BodyControl::Fallen);
}

TEST_CASE("body control: what each state allows") {
    using gameplay::BodyControl;
    using gameplay::traitsOf;
    // Free does everything; a reel only refuses the dodge and the action.
    CHECK(traitsOf(BodyControl::Free).canDodge);
    CHECK_FALSE(traitsOf(BodyControl::Free).reeling);
    CHECK(traitsOf(BodyControl::Staggered).reeling);
    CHECK(traitsOf(BodyControl::Staggered).canMove);
    CHECK_FALSE(traitsOf(BodyControl::Staggered).canDodge);
    CHECK_FALSE(traitsOf(BodyControl::Staggered).losesSwing);
    // On the ground: the swing is lost, no jump, no sprint.
    for (const BodyControl down : { BodyControl::Prostrate, BodyControl::Fallen }) {
        CHECK(traitsOf(down).losesSwing);
        CHECK(traitsOf(down).lying);
        CHECK_FALSE(traitsOf(down).canJump);
        CHECK_FALSE(traitsOf(down).canSprint);
    }
    CHECK_FALSE(traitsOf(BodyControl::Fallen).canMove);
    // Busy hands: no weapon action; a carried body also pins the feet to
    // a walk, a held object does not.
    for (const BodyControl busy : { BodyControl::Fallen, BodyControl::Kneeling,
                                    BodyControl::Carrying, BodyControl::Grabbing }) {
        CHECK(traitsOf(busy).handsBusy);
    }
    CHECK_FALSE(traitsOf(BodyControl::Kneeling).canMove);
    CHECK_FALSE(traitsOf(BodyControl::Carrying).canSprint);
    CHECK_FALSE(traitsOf(BodyControl::Carrying).canJump);
    CHECK(traitsOf(BodyControl::Grabbing).canSprint);
    CHECK(traitsOf(BodyControl::Grabbing).canJump);
}

TEST_CASE("player action: only an unshaken body stays on a ladder") {
    using gameplay::BodyControl;
    using gameplay::decideBodyControl;
    using gameplay::traitsOf;
    gameplay::BodyControlInputs in;
    in.climbing = true;
    CHECK(decideBodyControl(in) == BodyControl::Climbing);
    // Hands on the rungs: no weapon, no dodge, the ladder moves him.
    CHECK(traitsOf(BodyControl::Climbing).handsBusy);
    CHECK_FALSE(traitsOf(BodyControl::Climbing).canMove);
    CHECK_FALSE(traitsOf(BodyControl::Climbing).canDodge);
    in.staggered = true;
    CHECK(decideBodyControl(in) == BodyControl::Staggered);
    in.staggered = false;
    in.prostrate = true;
    CHECK(decideBodyControl(in) == BodyControl::Prostrate);
}
