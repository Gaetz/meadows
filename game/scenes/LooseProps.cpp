#include "game/scenes/LooseProps.hpp"

#include <glm/glm.hpp>

#include "engine/render/MeshCache.hpp"
#include "engine/terrain/TerrainNoise.hpp"
#include "world/scene/Components.hpp" // Transform, MeshRender, Displaced

namespace game {

namespace {

// The Y the save keeps (world::Displaced): over the terrain, or absolute.
f32 displacedY(const render::TerrainParams* terrain, const Vec3& position) {
    return terrain ? position.y - render::terrain::height(*terrain, position.x,
                                                          position.z)
                   : position.y;
}

} // namespace

phys::BodyId LooseProps::loosen(
    phys::PhysicsWorld& physics, const render::MeshCache& meshes,
    const render::TerrainParams* terrain, ecs::Entity prop, f32 density,
    const std::function<void(ecs::Entity)>& retireCollider) {
    if (const phys::BodyId body = bodyOf(prop)) {
        return body;
    }
    if (!prop.is_alive() || !prop.has<world::Transform>() ||
        !prop.has<world::MeshRender>()) {
        return 0;
    }
    const render::MeshCache::CpuMesh* cpu =
        meshes.cpuMesh(prop.get<world::MeshRender>().model);
    if (!cpu || cpu->positions.empty()) {
        return 0;
    }
    const auto& transform = prop.get<world::Transform>();
    const Vec3 extent = (cpu->boundsMax - cpu->boundsMin) * transform.scale;
    const f32 mass =
        glm::max(extent.x * extent.y * extent.z, 0.001f) * density;
    const phys::BodyId body = physics.addDynamicConvex(
        cpu->positions.data(), static_cast<u32>(cpu->positions.size()),
        transform.position, transform.rotation, transform.scale, mass);
    if (body == 0) {
        return 0;
    }
    if (retireCollider) {
        retireCollider(prop);
    }
    prop.set<world::Displaced>({ displacedY(terrain, transform.position) });
    props_.push_back({ prop, body });
    return body;
}

phys::BodyId LooseProps::bodyOf(ecs::Entity prop) const {
    for (const Prop& loose : props_) {
        if (loose.entity == prop) {
            return loose.body;
        }
    }
    return 0;
}

void LooseProps::sync(phys::PhysicsWorld& physics,
                      const render::TerrainParams* terrain) {
    for (auto it = props_.begin(); it != props_.end();) {
        if (!it->entity.is_alive()) {
            physics.removeBody(it->body);
            it = props_.erase(it);
            continue;
        }
        const phys::PhysicsWorld::BodyPose pose = physics.bodyPose(it->body);
        auto& transform = it->entity.get_mut<world::Transform>();
        transform.position = pose.position;
        transform.rotation = pose.rotation;
        if (it->entity.has<world::Displaced>()) {
            it->entity.get_mut<world::Displaced>().groundOffsetY =
                displacedY(terrain, pose.position);
        }
        ++it;
    }
}

void LooseProps::clear(phys::PhysicsWorld* physics) {
    if (physics) {
        for (const Prop& loose : props_) {
            physics->removeBody(loose.body);
        }
    }
    props_.clear();
}

} // namespace game
