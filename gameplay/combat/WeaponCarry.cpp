#include "gameplay/combat/WeaponCarry.hpp"

#include <algorithm>

namespace gameplay {

void takeOut(WeaponCarry& carry) {
    switch (carry.phase) {
    case CarryPhase::Away:
        carry = { CarryPhase::Drawing, 0.0f };
        break;
    case CarryPhase::Sheathing:
        carry = { CarryPhase::Drawing, 1.0f - carry.done };
        break;
    case CarryPhase::Drawing:
    case CarryPhase::Ready:
        break;
    }
}

void putAway(WeaponCarry& carry) {
    switch (carry.phase) {
    case CarryPhase::Ready:
        carry = { CarryPhase::Sheathing, 0.0f };
        break;
    case CarryPhase::Drawing:
        carry = { CarryPhase::Sheathing, 1.0f - carry.done };
        break;
    case CarryPhase::Sheathing:
    case CarryPhase::Away:
        break;
    }
}

void changeWeapon(WeaponCarry& carry) {
    if (carry.phase == CarryPhase::Ready ||
        carry.phase == CarryPhase::Drawing) {
        carry = { CarryPhase::Drawing, 0.0f };
    } else {
        carry = { CarryPhase::Away, 1.0f };
    }
}

void tickCarry(WeaponCarry& carry, f32 dt, f32 drawSeconds,
               f32 sheatheSeconds) {
    const bool drawing = carry.phase == CarryPhase::Drawing;
    if (!drawing && carry.phase != CarryPhase::Sheathing) {
        return;
    }
    const f32 seconds = drawing ? drawSeconds : sheatheSeconds;
    carry.done = seconds > 0.0f ? std::min(carry.done + dt / seconds, 1.0f)
                                : 1.0f;
    if (carry.done >= 1.0f) {
        carry = { drawing ? CarryPhase::Ready : CarryPhase::Away, 1.0f };
    }
}

} // namespace gameplay
