#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/ecs/World.hpp"       // ecs::Entity
#include "engine/physics/Physics.hpp" // phys::BodyId

namespace render {
class MeshCache;
struct TerrainParams;
} // namespace render

namespace game {

// Props turned physical: a rock a spirit seized, an object the player
// grabbed. Each keeps its entity and gets a dynamic convex body cooked
// from its CPU mesh; its static collider leaves the world (the body stands
// in for it), the entity follows the body every frame, and
// world::Displaced makes the save capture where it came to rest (its Y
// over the terrain outdoors, where the ground snap adds it back; absolute
// in an interior, which has no terrain and no snap — terrain null). Whoever
// drives a body (kinematic hold, throw) owns that; this registry owns the
// bodies' lifetime.
class LooseProps {
public:
    // The prop's body, cooked on the first call from its mesh's convex
    // hull (mass = bounding box volume × density, kg/m³) and returned as
    // is afterwards. 0 when it has no mesh or the mesh is not resident yet.
    phys::BodyId loosen(phys::PhysicsWorld& physics,
                        const render::MeshCache& meshes,
                        const render::TerrainParams* terrain, ecs::Entity prop,
                        f32 density,
                        const std::function<void(ecs::Entity)>& retireCollider);
    // The prop's body, 0 when it is not loose.
    phys::BodyId bodyOf(ecs::Entity prop) const;
    // Right after the physics tick: each entity takes its body's pose; a
    // prop whose entity is gone (picked up, its cell unloaded) loses its
    // body.
    void sync(phys::PhysicsWorld& physics, const render::TerrainParams* terrain);
    // The world goes (map swap, scene exit): every body with it.
    void clear(phys::PhysicsWorld* physics);

private:
    struct Prop {
        ecs::Entity entity;
        phys::BodyId body { 0 };
    };
    vector<Prop> props_;
};

} // namespace game
