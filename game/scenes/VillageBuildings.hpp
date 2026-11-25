#pragma once

#include <unordered_set>

#include "data/forms/FormDatabase.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Guid.hpp"
#include "engine/render/SceneView.hpp"
#include "world/building/VillagePlan.hpp"

namespace render {
class MeshCache;
}
namespace world {
class WorldModel;
}

namespace game {

// The villages' buildings in the sandbox world (docs/BATI.md). When a map's
// plan arrives, every building is generated once into the mesh cache and
// staged as ordinary records (world::stageVillageBuildings): near the
// player the cell streamer spawns them — drawn and solid like any placed
// static. Past the loaded cells this class draws the same meshes itself,
// so a village is seen from afar. Nothing is saved: the plan is a pure
// function of the map, the same buildings come back.
class VillageBuildings {
public:
    struct StageContext {
        render::MeshCache& meshCache;
        data::FormDatabase& forms;
        world::WorldModel& model;
        data::FormHandle worldspace; // the one the map plays in
        core::Guid mapGuid;
        str mapName;
    };

    // The plan to show (null = none). A new plan generates and stages its
    // buildings; returns the cells that gained or lost one, for the
    // caller to reload where resident.
    vector<data::FormHandle> setPlan(
        sptr<const world::VillageBuildingPlan> plan, const StageContext& ctx);

    // The buildings within range of `focus` that no spawned entity
    // already draws (`out` holds the frame's extracted meshes).
    void appendInstances(vector<render::RenderSnapshot::MeshInstance>& out,
                         const Vec3& focus);

    // The dev knobs and counts, inside the Buildings window.
    void drawPanelSection();

    const world::VillageBuildingPlan* plan() const { return plan_.get(); }

    bool enabled { true };
    f32 range { 900.0f }; // m around the focus within which buildings stand

private:
    sptr<const world::VillageBuildingPlan> plan_;
    vector<core::Guid> meshes_; // one per lot
    vector<u32> triangles_;     // one per lot
    Vec3 focus_ { 0.0f };
    // Last frame's counts, for the panel.
    u32 near_ { 0 };
    u32 far_ { 0 };
    u32 drawnTriangles_ { 0 };
    f32 bakeMs_ { 0.0f };
};

} // namespace game
