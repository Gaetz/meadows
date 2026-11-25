#include "game/scenes/BuildingGenTool.hpp"

#include <imgui.h>

#include <algorithm>

#include <glm/gtc/matrix_transform.hpp>

#include "data/forms/BuildingForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "engine/core/Guid.hpp"
#include "engine/render/MeshCache.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "game/scenes/VillageBuildings.hpp"
#include "world/building/BuildingTypes.hpp"

namespace game {

namespace {

// The preview's three runtime meshes (walls, roof, timber): re-injected
// under the same ids on every regeneration.
const core::Guid& previewGuid(u32 part) {
    static const core::Guid guids[3] = {
        *core::Guid::fromString("b0171d00-0000-4000-8000-0000000b0001"),
        *core::Guid::fromString("b0171d00-0000-4000-8000-0000000b0002"),
        *core::Guid::fromString("b0171d00-0000-4000-8000-0000000b0003"),
    };
    return guids[part];
}

} // namespace

void BuildingGenTool::regenerate(const BuildingGenContext& ctx) {
    building::BuildingBake bake = building::bakeBuilding(params);
    triangles = static_cast<u32>((bake.walls.indices.size() +
                                  bake.roof.indices.size() +
                                  bake.timber.indices.size()) /
                                 3);
    render::MeshData* parts[3] = { &bake.walls, &bake.roof, &bake.timber };
    for (u32 part = 0; part < 3; ++part) {
        present[part] = !parts[part]->indices.empty();
        if (present[part]) {
            ctx.meshCache.injectProcedural(previewGuid(part),
                                           std::move(*parts[part]));
        }
    }
}

bool BuildingGenTool::drawFromType(const BuildingGenContext& ctx,
                                   const str& name) {
    const data::BuildingTypeForm* form =
        data::findByEditorId<data::BuildingTypeForm>(ctx.forms, name);
    if (form == nullptr) {
        return false;
    }
    const f32 step = params.meshStep;
    const f32 foundation = params.foundationDepth;
    params = building::paramsFor(world::toBuildingType(*form), params.seed,
                                 params.age, params.ruin);
    params.meshStep = step;
    params.foundationDepth = foundation;
    typeName = name;
    return true;
}

void BuildingGenTool::place(const BuildingGenContext& ctx, f32 x, f32 z,
                            f32 yaw) {
    position = { x, render::terrain::height(ctx.terrain, x, z), z };
    yawDeg = yaw;
    placed = true;
    regenerate(ctx);
}

void BuildingGenTool::appendInstances(
    vector<render::RenderSnapshot::MeshInstance>& out) const {
    if (!placed) {
        return;
    }
    const Mat4 transform =
        glm::rotate(glm::translate(Mat4 { 1.0f }, position),
                    glm::radians(yawDeg), Vec3 { 0.0f, 1.0f, 0.0f });
    for (u32 part = 0; part < 3; ++part) {
        if (!present[part]) {
            continue;
        }
        out.push_back({ previewGuid(part), core::Guid {}, transform });
        out.back().building = true;
    }
}

void BuildingGenTool::drawPanel(const BuildingGenContext& ctx, bool* open) {
    ImGui::SetNextWindowSize(ImVec2(340.0f, 330.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Buildings", open)) {
        ImGui::End();
        return;
    }
    if (ctx.villages != nullptr) {
        ctx.villages->drawPanelSection();
        ImGui::SeparatorText("One building");
    }
    if (ImGui::Button("Stand one in front of the camera")) {
        const Vec3 flat = glm::normalize(
            Vec3 { ctx.cameraForward.x, 0.0f, ctx.cameraForward.z } +
            Vec3 { 0.0f, 0.0f, 1.0e-4f });
        const Vec3 at = ctx.cameraPos + flat * 16.0f;
        // The façade (-z in the building's frame) turned to the camera.
        place(ctx, at.x, at.z, glm::degrees(std::atan2(flat.x, flat.z)));
    }
    bool changed = false;
    // The type: its ranges, drawn by the seed. Any knob below then
    // overrides the draw until the seed or the type changes.
    vector<str> types;
    data::forEach<data::BuildingTypeForm>(
        ctx.forms, [&](const data::BuildingTypeForm& form) {
            types.push_back(form.editorId);
        });
    std::sort(types.begin(), types.end());
    bool redraw = false;
    if (ImGui::BeginCombo("Type", typeName.empty() ? "(by hand)"
                                                   : typeName.c_str())) {
        if (ImGui::Selectable("(by hand)", typeName.empty())) {
            typeName.clear();
        }
        for (const str& name : types) {
            if (ImGui::Selectable(name.c_str(), name == typeName)) {
                typeName = name;
                redraw = true;
            }
        }
        ImGui::EndCombo();
    }
    i32 seed = static_cast<i32>(params.seed);
    if (ImGui::InputInt("Seed", &seed)) {
        params.seed = static_cast<u32>(glm::max(seed, 0));
        changed = true;
        redraw = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Next")) {
        ++params.seed;
        changed = true;
        redraw = true;
    }
    if (redraw && !typeName.empty()) {
        changed |= drawFromType(ctx, typeName);
    }
    changed |= ImGui::SliderFloat("Age", &params.age, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Ruin", &params.ruin, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderInt("Added volumes (-1 = by seed)", &params.wings,
                                -1, 3);
    changed |= ImGui::SliderInt("Storeys (-1 = by seed)", &params.storeys, -1,
                                3);
    changed |= ImGui::SliderInt("First floor (-1 seed, frame, boards, lime)",
                                &params.upperWalls, -1, 2);
    changed |= ImGui::SliderFloat("Wooden part under the roof (m, <0 seed)",
                                  &params.loftHeight, -1.0f, 4.0f, "%.1f");
    changed |= ImGui::SliderInt("Wooden gables (-1 = by seed)",
                                &params.woodenGables, -1, 1);
    changed |= ImGui::SliderInt(
        "Ground walls (masonry, frame, boards, stone, render)",
        &params.groundWalls, 0, 4);
    changed |= ImGui::SliderFloat("Hip, far end (0 gable, 1 full)",
                                  &params.hipStart, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Hip, chimney end (0 gable, 1 full)",
                                  &params.hipEnd, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Corner radius (m, 0 = square)",
                                  &params.cornerRadius, 0.0f, 6.0f, "%.1f");
    changed |= ImGui::SliderFloat("Roof profile (+ domed, - hollow)",
                                  &params.roofBulge, -0.15f, 0.25f, "%.2f");
    changed |= ImGui::Checkbox("Eyebrows over the windows", &params.eyebrows);
    changed |= ImGui::Checkbox("Catslide (back slope over an aisle)",
                               &params.catslide);
    changed |= ImGui::SliderInt("Row of gabled cells (0 = one body)",
                                &params.gableRow, 0, 5);
    changed |= ImGui::SliderInt(
        "Roof (-1 seed, tiles, slates, thatch, boards, stone)",
        &params.roofCover, -1, 4);
    changed |= ImGui::Checkbox("Chimney", &params.chimney);
    changed |= ImGui::SliderFloat("Windows cut (share)", &params.windows, 0.0f,
                                  1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Barn share of the length",
                                  &params.barnShare, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Cart door width (m)", &params.cartDoorWidth,
                                  1.5f, 4.0f, "%.1f");
    changed |= ImGui::SliderFloat("Cart door height (m)",
                                  &params.cartDoorHeight, 1.8f, 4.0f, "%.1f");
    changed |= ImGui::SliderFloat("Yard depth (m, 0 = none)", &params.yardDepth,
                                  0.0f, 12.0f, "%.1f");
    changed |= ImGui::SliderFloat("Length (m)", &params.length, 3.5f, 18.0f,
                                  "%.1f");
    changed |= ImGui::SliderFloat("Depth (m)", &params.depth, 3.0f, 11.0f,
                                  "%.1f");
    changed |= ImGui::SliderFloat("Wall height (m)", &params.wallHeight, 1.2f,
                                  4.5f, "%.2f");
    changed |= ImGui::SliderFloat("Wall thickness (m)", &params.wallThickness,
                                  0.16f, 1.2f, "%.2f");
    changed |= ImGui::SliderFloat("Plinth height (m, 0 = none)",
                                  &params.plinthHeight, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Foundation depth (m)",
                                  &params.foundationDepth, 0.0f, 3.0f, "%.1f");
    changed |= ImGui::SliderFloat("Roof pitch (deg)", &params.roofPitchDeg,
                                  25.0f, 68.0f, "%.0f");
    changed |= ImGui::SliderFloat("Roof overhang (m)", &params.roofOverhang,
                                  -0.8f, 1.6f, "%.2f");
    changed |= ImGui::SliderFloat("Mesh step (m)", &params.meshStep, 1.2f,
                                  6.0f, "%.2f");
    changed |= ImGui::Checkbox("Dressings (quoins, jambs, sills)",
                               &params.dressings);
    if (placed) {
        changed |= ImGui::SliderFloat("Facing (deg)", &yawDeg, -180.0f, 180.0f,
                                      "%.0f");
        ImGui::TextDisabled("%u triangles, 3 draws", triangles);
    } else {
        ImGui::TextDisabled("Nothing placed yet.");
    }
    if (changed && placed) {
        regenerate(ctx);
    }
    ImGui::End();
}

} // namespace game
