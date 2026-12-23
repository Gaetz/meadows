#pragma once

#include "engine/anim/FootPlant.hpp"

namespace phys {
class PhysicsWorld;
}

namespace game {

// What the collision world has under a body's two feet (anim::FootPlanter::
// feet, model space). `world` = the body's placement, `floorY` = the world
// height its own feet stand at. Nothing there, or something too high to be
// stepped on: level ground, the pose as animated.
array<anim::FootPlanter::Ground, 2> groundUnderFeet(
    const phys::PhysicsWorld& physics, const Mat4& world, f32 floorY,
    const array<Vec3, 2>& feet);

} // namespace game
