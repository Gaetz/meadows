#include "gameplay/actors/Climbing.hpp"

#include <algorithm>

namespace gameplay {

namespace {

// How far off the ladder the climber's feet hang, and how far past it the
// step off the top lands. The second matches the generator's own
// (dungeon::ladderTop): a ladder is validated against that floor.
constexpr f32 kHangBack = 0.35f;
constexpr f32 kStepOff = 1.3f;

} // namespace

f32 climbStart(const LadderClimb& ladder, f32 feetY) {
    return std::clamp(feetY - ladder.foot.y, 0.0f, ladder.height);
}

ClimbExit climbStep(const LadderClimb& ladder, f32& at, f32 axis, bool letGo,
                    f32 speed, f32 dt) {
    if (letGo) {
        return ClimbExit::LetGo;
    }
    at += std::clamp(axis, -1.0f, 1.0f) * speed * dt;
    if (at >= ladder.height) {
        at = ladder.height;
        return ClimbExit::Top;
    }
    if (at <= 0.0f) {
        at = 0.0f;
        return axis < 0.0f ? ClimbExit::Bottom : ClimbExit::None;
    }
    return ClimbExit::None;
}

Vec3 climbPosition(const LadderClimb& ladder, f32 at) {
    return ladder.foot - ladder.facing * kHangBack +
           Vec3 { 0.0f, at, 0.0f };
}

Vec3 climbTopOut(const LadderClimb& ladder) {
    return ladder.foot + ladder.facing * kStepOff +
           Vec3 { 0.0f, ladder.height, 0.0f };
}

} // namespace gameplay
