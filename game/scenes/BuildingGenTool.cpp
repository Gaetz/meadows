#include "game/scenes/BuildingGenTool.hpp"

#include <imgui.h>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/core/Guid.hpp"
#include "engine/render/MeshCache.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"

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
    if (ImGui::Button("Stand one in front of the camera")) {
        const Vec3 flat = glm::normalize(
            Vec3 { ctx.cameraForward.x, 0.0f, ctx.cameraForward.z } +
            Vec3 { 0.0f, 0.0f, 1.0e-4f });
        const Vec3 at = ctx.cameraPos + flat * 16.0f;
        // The façade (-z in the building's frame) turned to the camera.
        place(ctx, at.x, at.z, glm::degrees(std::atan2(flat.x, flat.z)));
    }
    bool changed = false;
    i32 seed = static_cast<i32>(params.seed);
    if (ImGui::InputInt("Seed", &seed)) {
        params.seed = static_cast<u32>(glm::max(seed, 0));
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Next")) {
        ++params.seed;
        changed = true;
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
    changed |= ImGui::SliderFloat("Length (m)", &params.length, 3.5f, 14.0f,
                                  "%.1f");
    changed |= ImGui::SliderFloat("Depth (m)", &params.depth, 3.0f, 8.0f,
                                  "%.1f");
    changed |= ImGui::SliderFloat("Wall height (m)", &params.wallHeight, 2.1f,
                                  3.6f, "%.2f");
    changed |= ImGui::SliderFloat("Wall thickness (m)", &params.wallThickness,
                                  0.3f, 1.2f, "%.2f");
    changed |= ImGui::SliderFloat("Plinth height (m, 0 = none)",
                                  &params.plinthHeight, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Foundation depth (m)",
                                  &params.foundationDepth, 0.0f, 3.0f, "%.1f");
    changed |= ImGui::SliderFloat("Roof pitch (deg)", &params.roofPitchDeg,
                                  25.0f, 62.0f, "%.0f");
    changed |= ImGui::SliderFloat("Roof overhang (m)", &params.roofOverhang,
                                  0.1f, 1.0f, "%.2f");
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
