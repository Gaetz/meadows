#pragma once

#include "engine/anim/Anim.hpp"

// Changing clips without stopping: a cross-fade freezes the pose it leaves,
// so a limb in full swing halts for the length of the fade. Here the new
// clip plays at once, and what set the shown pose apart from it — the gap
// AND the speed at which it was opening — dies out over it. A limb cut off
// in mid-motion coasts, bends round and joins the new one.
//
// The gap follows a quintic from (gap, speed, 0) to rest: no jump in place,
// speed or acceleration at the end. Headless, plain math.

namespace anim {

class Inertializer {
public:
    // `shown` = the pose on screen, `before` = the one `dt` earlier, `target`
    // = the new clip's pose now. dt <= 0 or a size mismatch: no speed known.
    void start(const Pose& shown, const Pose& before, f32 dt,
               const Pose& target, f32 seconds);
    // Adds what is left of the gap to the new clip's pose, `dt` later.
    void apply(Pose& pose, f32 dt);
    void stop() { gaps_.clear(); }
    bool active() const { return !gaps_.empty(); }

private:
    struct Gap {
        Vec3 position { 0.0f };
        Vec3 positionSpeed { 0.0f };
        Vec3 turn { 0.0f }; // axis x angle, before the clip's own rotation
        Vec3 turnSpeed { 0.0f };
    };
    vector<Gap> gaps_;
    f32 time_ { 0.0f };
    f32 seconds_ { 0.0f };
};

} // namespace anim
