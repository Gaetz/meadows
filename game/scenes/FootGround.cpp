#include "game/scenes/FootGround.hpp"

#include <glm/glm.hpp>

#include "engine/physics/Physics.hpp"

namespace game {

namespace {

constexpr f32 kStepUp = 0.45f;   // m: higher is a wall
constexpr f32 kStepDown = 0.45f; // m: lower is a drop
constexpr f32 kWalkable = 0.5f;  // of the normal's rise

} // namespace

array<anim::FootPlanter::Ground, 2> groundUnderFeet(
    const phys::PhysicsWorld& physics, const Mat4& world, f32 floorY,
    const array<Vec3, 2>& feet) {
    array<anim::FootPlanter::Ground, 2> ground {};
    for (size_t side = 0; side < 2; ++side) {
        Vec3 from { world * Vec4 { feet[side], 1.0f } };
        from.y = floorY + kStepUp;
        const phys::RayHit hit = physics.rayCast(from, { 0.0f, -1.0f, 0.0f },
                                                 kStepUp + kStepDown);
        // A ray that starts inside something hits it where it starts.
        if (!hit.hit || hit.distance < 0.01f) {
            continue;
        }
        ground[side].height = hit.position.y - floorY;
        if (hit.normal.y > kWalkable) {
            ground[side].normal = glm::normalize(
                glm::transpose(Mat3 { world }) * hit.normal);
        }
    }
    return ground;
}

} // namespace game
