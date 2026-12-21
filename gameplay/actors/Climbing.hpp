#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

// Climbing a ladder, the sim-pure half (the Swimming pattern): one flat
// function decides where on the ladder the climber is and when the climb
// ends; the controller only executes — it places the body and hands the
// frame back to the ground on the way out.

namespace gameplay {

// A ladder in the world: where it stands, which way the climber faces
// (unit, horizontal — also the way the climber steps off at the top), how
// high it goes.
struct LadderClimb {
    Vec3 foot { 0.0f };
    Vec3 facing { 0.0f, 0.0f, 1.0f };
    f32 height { 0.0f };
};

enum class ClimbExit : u8 {
    None,
    Top,    // stepped off onto the upper floor
    Bottom, // climbed back down to the foot
    LetGo,  // dropped off
};

// Where on the ladder a climber grabbing it at feet height `feetY` starts,
// in meters above its foot.
f32 climbStart(const LadderClimb& ladder, f32 feetY);

// One step: `axis` in [-1, 1] (up is positive) moves `at` at `speed` m/s.
// Past the top the climb ends on the upper floor; back at the foot while
// going down it ends there; letting go ends it at once.
ClimbExit climbStep(const LadderClimb& ladder, f32& at, f32 axis, bool letGo,
                    f32 speed, f32 dt);

// The climber's feet `at` meters up the ladder: just off it, on the side
// it is climbed from.
Vec3 climbPosition(const LadderClimb& ladder, f32 at);

// Where the climber stands after stepping off at the top.
Vec3 climbTopOut(const LadderClimb& ladder);

} // namespace gameplay
