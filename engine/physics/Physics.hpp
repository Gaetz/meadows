#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "engine/core/Defines.hpp"

// The physics seam (docs/ARCHITECTURE.md): a narrow facade over Jolt. NO
// Jolt type crosses this header (§3.1 pimpl rule) — swapping or upgrading
// the physics engine stays a .cpp affair. Headless by nature: the physics
// world belongs to the SIM side and is doctested without any renderer.
//
// Planned extension points:
//  - cook cell collision (static meshes from placed StaticForms) into
//    addStaticMesh calls at cell load, remove on unload;
//  - drive the player/NPCs through CharacterBody::move from the intent
//    system (in-place animation: the controller owns motion);
//  - hook trigger volumes (TriggerForm) via sensor bodies + the callback;
//  - interaction/combat raycasts go through rayCast/shapeCast here, never
//    straight into Jolt.

namespace phys {

using BodyId = u64; // opaque (never a raw Jolt id); 0 = invalid

struct RayHit {
    bool hit { false };
    Vec3 position {};
    Vec3 normal {};
    f32 distance { 0.0f };
    BodyId body { 0 };
};

class PhysicsWorld {
public:
    PhysicsWorld();
    ~PhysicsWorld();
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    // Fixed-step simulation (accumulates internally, 60 Hz substeps —
    // deterministic step count for a given dt sequence, §8).
    void tick(f32 dt);

    // Static colliders (world geometry). Boxes cover kit modules and
    // prototyping; triangle meshes arrive with the cell-cooking vertical.
    BodyId addStaticBox(const Vec3& halfExtents, const Vec3& position,
                        const Quat& rotation = { 1.0f, 0.0f, 0.0f, 0.0f });

    // A square terrain tile: sampleCount x sampleCount
    // heights, row-major with x fastest and rows along +Z, world corner at
    // `origin`, one sample every `spacing` meters — covers
    // (sampleCount-1) * spacing meters per side. Keep sampleCount a power
    // of two (Jolt blocks the field internally). Returns 0 on failure.
    BodyId addHeightField(const f32* samples, u32 sampleCount,
                          const Vec3& origin, f32 spacing);

    // A static triangle mesh: world geometry from authored
    // models (kit modules, rocks). `indices` are triangles (count = 3n);
    // `scale` is baked into the vertices CPU-side (meshes are small).
    // Returns 0 on failure (degenerate/empty mesh).
    BodyId addStaticMesh(const Vec3* vertices, u32 vertexCount,
                         const u32* indices, u32 indexCount,
                         const Vec3& position,
                         const Quat& rotation = { 1.0f, 0.0f, 0.0f, 0.0f },
                         const Vec3& scale = { 1.0f, 1.0f, 1.0f });

    // The same in two steps, for a mesh too heavy to build in a frame: the
    // shape on any thread (null = degenerate), its body on the main one.
    struct CookedMesh;
    static sptr<const CookedMesh> cookStaticMesh(const Vec3* vertices,
                                                 u32 vertexCount,
                                                 const u32* indices,
                                                 u32 indexCount,
                                                 const Vec3& scale = {
                                                     1.0f, 1.0f, 1.0f });
    BodyId addStaticMesh(const CookedMesh& mesh, const Vec3& position,
                         const Quat& rotation = { 1.0f, 0.0f, 0.0f, 0.0f });

    void removeBody(BodyId body);

    // --- Dynamic bodies (the earth spirit's controlled rocks) ---------
    // A convex hull of the model's vertices (scale baked in) on the
    // MOVING layer: gravity, friction, sleep — it rolls, rests and pushes
    // what it meets. `mass` in kg. Returns 0 on failure.
    BodyId addDynamicConvex(const Vec3* vertices, u32 vertexCount,
                            const Vec3& position, const Quat& rotation,
                            const Vec3& scale, f32 mass);
    // Kinematic (held: driven to a target, moves through the world and
    // shoves what it meets) vs dynamic (free: gravity, collisions).
    // Turning a body dynamic ends its hold.
    void setKinematic(BodyId body, bool kinematic);
    // A kinematic body held at a pose: every fixed step of tick() drives
    // it there over that step, so it sits exactly on the pose whatever the
    // frame rate (a frame runs 0, 1 or 2 steps). Called again to move it.
    void holdKinematic(BodyId body, const Vec3& position,
                       const Quat& rotation);
    void setLinearVelocity(BodyId body, const Vec3& velocity);
    struct BodyPose {
        Vec3 position { 0.0f };
        Quat rotation { 1.0f, 0.0f, 0.0f, 0.0f };
        bool active { false }; // false once the body sleeps
    };
    BodyPose bodyPose(BodyId body) const;

    // First hit along a ray (interaction, camera, combat traces).
    RayHit rayCast(const Vec3& from, const Vec3& direction,
                   f32 maxDistance) const;

    // First hit of a swept SPHERE: the melee arc sweep
    // (hit windows) and projectile thickness. The sphere of `radius`
    // travels from `from` along `direction` for `maxDistance`; hit
    // position = contact point on the struck surface.
    RayHit sphereCast(const Vec3& from, const Vec3& direction,
                      f32 maxDistance, f32 radius) const;

    struct Impl;
    Impl& impl() { return *pimpl; }

private:
    uptr<Impl> pimpl;
};

// A kinematic capsule character (Jolt CharacterVirtual): the controller
// OWNS motion (no root motion). Gravity and ground
// snapping are handled inside move().
class CharacterBody {
public:
    // `height` = total capsule height including caps; feet at `position`.
    CharacterBody(PhysicsWorld& world, f32 radius, f32 height,
                  const Vec3& position);
    ~CharacterBody();
    CharacterBody(const CharacterBody&) = delete;
    CharacterBody& operator=(const CharacterBody&) = delete;

    // Desired HORIZONTAL velocity (m/s); jumps add vertical impulse.
    // While SWIMMING the desired velocity is taken in FULL 3D instead
    // (gravity off — the controller owns buoyancy and surface clamping).
    void move(const Vec3& desiredVelocity, f32 dt);
    void jump(f32 speed);
    // A horizontal velocity added to every move() (a gust): set each
    // frame by the caller, zero = none.
    void setExternalVelocity(const Vec3& velocity);

    // Swim mode — gravity off, vertical control to the caller.
    void setSwimming(bool swimming);
    bool isSwimming() const;

    // Sneak: swaps the capsule for a HALF-height one (and back). False
    // when standing back up is blocked (a low ceiling) — the caller
    // stays crouched.
    bool setCrouched(bool crouched);
    bool isCrouched() const;

    Vec3 position() const; // feet position
    // Teleports the feet (a rising ground lifting the character out of
    // the terrain): no sweep, the next move() resolves from there.
    void setPosition(const Vec3& feet);
    bool onGround() const;

private:
    struct Impl;
    uptr<Impl> pimpl;
};

} // namespace phys
