#pragma once

#include <iterator>

#include "engine/core/Defines.hpp"

// The player's ACTION arbiter, the sim-pure half: WHICH
// exclusive action the frame gets. Same pattern as decideMoveMode:
// the state is an enum and ONE flat function owns every
// transition/exclusion — guard vs swing, stagger, bow draw, dodge — and
// the controller only executes (guard clock, viewmodel, burst, effects).

namespace gameplay {

enum class PlayerAction : u8 { Idle, Swinging, Blocking, DrawingBow,
                               Dodging };

// What holds the player's body this frame — the state the action is
// decided UNDER. One value, decided by decideBodyControl; what each state
// allows is its row of kBodyControlTraits, never a test at the call site.
enum class BodyControl : u8 {
    Free,
    Staggered, // reeling (State.Staggered): no act, parry or dodge, slow
    Prostrate, // knocked down (State.CriticalWeakness): on the ground
    Fallen,    // unconscious or dead: no control at all
    Kneeling,  // stabilizing a body: held still, hands busy
    Carrying,  // a body on the shoulder: slow, hands full, standing
    Grabbing,  // an object in hand: hands full
    Climbing,  // on a ladder: hands on the rungs, the ladder moves him
};

struct BodyControlInputs {
    bool outOfFight { false }; // unconscious or dead (LifeState)
    bool kneeling { false };   // kneeling by a body (the interaction owns it)
    bool carrying { false };   // a body on the shoulder
    bool grabbing { false };   // an object held
    bool prostrate { false };  // State.CriticalWeakness
    bool staggered { false };  // State.Staggered
    bool climbing { false };   // on a ladder (the controller owns it)
};

// THE decision. Priority: the life state, then what the hands hold (the
// interaction ends those on a blow), then the knock-down, then the reel —
// and only an unshaken body stays on a ladder (the controller lets go the
// frame the verdict is anything else).
BodyControl decideBodyControl(const BodyControlInputs& in);

struct BodyControlTraits {
    bool handsBusy;  // no weapon action at all: guard, swing and draw drop
    bool losesSwing; // a swing in flight is lost (a mere reel lets it land)
    bool reeling;    // the action arbiter reads it as staggered
    bool canMove;
    bool canJump;
    bool canSprint;
    bool canDodge;
    bool lying;      // the eye is on the ground
};
inline constexpr BodyControlTraits kBodyControlTraits[] = {
    // busy  loses  reel   move   jump   sprint dodge  lying
    { false, false, false, true,  true,  true,  true,  false }, // Free
    { false, false, true,  true,  true,  true,  false, false }, // Staggered
    { false, true,  true,  true,  false, false, false, true  }, // Prostrate
    { true,  true,  true,  false, false, false, false, true  }, // Fallen
    { true,  true,  false, false, false, false, false, false }, // Kneeling
    { true,  true,  false, true,  false, false, false, false }, // Carrying
    { true,  true,  false, true,  true,  true,  true,  false }, // Grabbing
    { true,  true,  false, false, false, false, false, false }, // Climbing
};
static_assert(std::size(kBodyControlTraits) ==
              static_cast<size_t>(BodyControl::Climbing) + 1);
constexpr const BodyControlTraits& traitsOf(BodyControl control) {
    return kBodyControlTraits[static_cast<size_t>(control)];
}

// The frame's raw facts, gathered by the controller. All booleans on
// purpose: the arbiter decides, it never reads components or input.
struct PlayerActionInputs {
    bool weaponDrawn { false };   // R-toggle state
    bool rangedWeapon { false };  // equipped weapon has projectileSpeed > 0
    bool staggered { false };     // State.Staggered (§4: can't act/parry/dodge)
    bool blockHeld { false };     // RMB down
    bool swingInFlight { false }; // MeleeSwing.phase != Idle
    bool drawingBow { false };    // a charge is in flight (bowCharge >= 0)
    bool dodgeRequested { false };// sprint-key tap detected this frame
};

// THE decision (one function owns every transition). Priority:
// a swing in flight outlasts everything; a stagger cuts everything else
// (the controller releases a cut bow draw); then guard, draw, dodge.
// A ranged weapon raises NO guard — RMB does nothing with a bow in hand.
PlayerAction decidePlayerAction(const PlayerActionInputs& in);

} // namespace gameplay
