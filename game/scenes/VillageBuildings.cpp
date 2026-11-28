#include "game/scenes/VillageBuildings.hpp"

#include <imgui.h>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/core/Clock.hpp"
#include "engine/core/Log.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/VisualForms.hpp"
#include "engine/render/MeshCache.hpp"
#include "gameplay/interaction/FurnitureForms.hpp"
#include "world/building/BuildingRecords.hpp"

namespace game {

vector<data::FormHandle> VillageBuildings::setPlan(
    sptr<const world::VillageBuildingPlan> plan, const StageContext& ctx) {
    if (plan == plan_) {
        return {};
    }
    plan_ = std::move(plan);
    meshes_.clear();
    triangles_.clear();
    if (!plan_) {
        return {};
    }
    const core::TimePoint start = core::clockNow();
    const auto& lots = plan_->plan.lots;
    vector<world::LotInterior> interiors(lots.size());
    for (u32 i = 0; i < lots.size(); ++i) {
        building::BuildingBake bake =
            building::bakeBuilding(world::lotBuildingParams(*plan_, lots[i]));
        render::MeshData mesh = building::mergedMesh(bake);
        meshes_.push_back(world::villageBuildingMeshGuid(ctx.mapGuid, i));
        triangles_.push_back(static_cast<u32>(mesh.indices.size() / 3));
        ctx.meshCache.injectProcedural(meshes_.back(), std::move(mesh));
        if (world::lotHasInterior(lots[i])) {
            ctx.meshCache.injectProcedural(
                world::villageInteriorMeshGuid(ctx.mapGuid, i),
                building::interiorFit(bake));
            // Role 2 is an outbuilding: nobody sleeps or eats there.
            interiors[i].furniture = building::furnish(
                bake, lots[i].seed, plan_->types[lots[i].kind].role != 2);
            interiors[i].anchors = std::move(bake.anchors);
        }
    }
    // The furniture kit (building-kit.toml), resolved by editorId.
    world::VillageKit kit;
    const auto piece = [&](building::FurnitureKind kind, const char* id) {
        if (const auto* form =
                data::findByEditorId<gameplay::FurnitureForm>(ctx.forms, id)) {
            kit.forms[static_cast<size_t>(kind)] = form->id;
        }
    };
    piece(building::FurnitureKind::Bed, "HouseBed");
    piece(building::FurnitureKind::Bench, "HouseBench");
    piece(building::FurnitureKind::Stool, "HouseStool");
    piece(building::FurnitureKind::Chest, "HouseChest");
    if (const auto* table =
            data::findByEditorId<data::StaticForm>(ctx.forms, "HouseTable")) {
        kit.forms[static_cast<size_t>(building::FurnitureKind::Table)] =
            table->id;
    } else {
        LOG_WARN("Village buildings: the furniture kit is missing (is "
                 "building-kit.toml in plugins.toml?) — bare interiors");
    }
    bakeMs_ = static_cast<f32>(core::millisecondsSince(start));
    const world::VillageBuildingStage staged = world::stageVillageBuildings(
        nullptr, ctx.forms, ctx.model, ctx.worldspace, ctx.mapGuid,
        ctx.mapName, *plan_, interiors, kit);
    LOG_INFO("Village buildings: {} generated in {:.0f} ms, staged in {} "
             "cell(s) ({} leftover(s) disabled); {} entered by {} door(s), "
             "{} piece(s) of furniture",
             staged.buildings, bakeMs_, staged.cells.size(),
             staged.leftovers, staged.interiors, staged.doors,
             staged.furniture);
    return staged.cells;
}

void VillageBuildings::appendInstances(
    vector<render::RenderSnapshot::MeshInstance>& out, const Vec3& focus) {
    focus_ = focus;
    near_ = far_ = drawnTriangles_ = 0;
    if (!plan_ || !enabled) {
        return;
    }
    // A building's mesh is its own: one already in the frame is a spawned
    // entity's.
    std::unordered_set<core::Guid> spawned;
    for (const auto& instance : out) {
        if (instance.building) {
            spawned.insert(instance.model);
        }
    }
    const auto& lots = plan_->plan.lots;
    for (u32 i = 0; i < lots.size(); ++i) {
        if (spawned.contains(meshes_[i])) {
            ++near_;
            drawnTriangles_ += triangles_[i];
            continue;
        }
        if (glm::distance(lots[i].position, focus) > range) {
            continue;
        }
        out.push_back(
            { meshes_[i], core::Guid {},
              glm::rotate(glm::translate(Mat4 { 1.0f }, lots[i].position),
                          lots[i].yaw, Vec3 { 0.0f, 1.0f, 0.0f }) });
        out.back().building = true;
        ++far_;
        drawnTriangles_ += triangles_[i];
    }
}

void VillageBuildings::drawPanelSection() {
    if (!ImGui::CollapsingHeader("Villages", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    if (!plan_) {
        ImGui::TextDisabled("No baked map with villages here.");
        return;
    }
    ImGui::Checkbox("Show the far buildings", &enabled);
    ImGui::SliderFloat("Range (m)", &range, 150.0f, 2500.0f, "%.0f");
    u32 lived = 0;
    for (const auto& state : plan_->states) {
        lived += state.inhabited ? 1 : 0;
    }
    ImGui::TextDisabled("%zu buildings in %zu villages (%u lived in), "
                        "generated in %.0f ms",
                        plan_->plan.lots.size(), plan_->states.size(), lived,
                        bakeMs_);
    ImGui::TextDisabled("%u placed and solid, %u far: %u triangles, %u draws",
                        near_, far_, drawnTriangles_, near_ + far_);
    i32 nearest = -1;
    f32 nearestDistance = 0.0f;
    for (const auto& lot : plan_->plan.lots) {
        const f32 distance = glm::distance(lot.position, focus_);
        if (nearest < 0 || distance < nearestDistance) {
            nearest = static_cast<i32>(lot.village);
            nearestDistance = distance;
        }
    }
    if (nearest >= 0) {
        const auto& state = plan_->states[static_cast<size_t>(nearest)];
        ImGui::TextDisabled("Nearest: village %d at %.0f m, %s (decay %.2f)",
                            nearest, nearestDistance,
                            state.inhabited ? "lived in" : "abandoned",
                            state.decay);
    }
}

} // namespace game
