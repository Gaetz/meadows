#pragma once

#include "engine/core/Defines.hpp"

// Whether the player's weapon is in his hand (docs/PERSONNAGES.md): taking it
// out and putting it away take the time the weapon says
// (WeaponForm.drawSeconds, sheatheSeconds), and nothing is struck, parried or
// shot meanwhile. The body plays it from share().

namespace gameplay {

enum class CarryPhase : u8 { Away, Drawing, Ready, Sheathing };

struct WeaponCarry {
    CarryPhase phase { CarryPhase::Ready };
    f32 done { 1.0f }; // 0..1 through Drawing or Sheathing

    bool ready() const { return phase == CarryPhase::Ready; }
    // The weapon is shown, or on its way.
    bool out() const { return phase != CarryPhase::Away; }
};

// Changes of mind keep the way already made: a weapon half out goes back
// from there.
void takeOut(WeaponCarry& carry);
void putAway(WeaponCarry& carry);
// Another weapon in hand: it is taken out from the start, if one was out.
void changeWeapon(WeaponCarry& carry);
void tickCarry(WeaponCarry& carry, f32 dt, f32 drawSeconds,
               f32 sheatheSeconds);

} // namespace gameplay
