#include "game/scenes/RockGenTool.hpp"

#include <cmath>

#include <imgui.h>

#include "data/forms/FormQuery.hpp"
#include "data/forms/RockForms.hpp"
#include "engine/assets/VertexAo.hpp"
#include "engine/render/WorldRenderer.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "game/RendererAssets.hpp"
#include "world/rock/RockTypes.hpp"

namespace game {

namespace {

// The vegetation slot the specimen borrows: the first rock slot.
constexpr u32 kSlot = render::VegetationSystem::kFirstRock;
constexpr i32 kLastStoneSet =
    static_cast<i32>(render::VegetationSystem::kStoneSets) - 1;

} // namespace

f32 TestWall::at(f32 x, f32 z) const {
    const f32 turn = glm::radians(faceTurnDeg);
    const f32 along = x * std::cos(turn) + z * std::sin(turn);
    const f32 across = -x * std::sin(turn) + z * std::cos(turn);
    const f32 swell = bulge * (std::sin(along / 19.0f) +
                               0.45f * std::sin(along / 6.1f + 1.7f));
    const f32 t =
        glm::clamp((across + swell) / glm::max(run, 0.5f) + 0.5f, 0.0f, 1.0f);
    const f32 rise = t * t * (3.0f - 2.0f * t);
    const f32 offset = (along - 14.0f) / 7.0f;
    const f32 notch = gully ? 1.0f - 0.8f * std::exp(-offset * offset) : 1.0f;
    const f32 rough = 0.9f * std::sin(along / 3.1f + across / 2.3f) *
                      std::sin(across / 1.7f + 0.6f) * rise * (1.0f - rise) *
                      4.0f;
    return height * notch * rise + rough;
}

void RockGenTool::setSubject(RockSubject next) {
    subject = next;
    meshStale = true;
}

render::MeshData RockGenTool::bakeSubject() {
    switch (subject) {
    case RockSubject::Rock:
        break;
    case RockSubject::Cliff: {
        rock::CliffMesh built = rock::bakeCliff(
            cliff, { .height = [this](f32 x, f32 z) {
                         return wall.at(x, z);
                     } },
            { { .bevels = true, .fractured = true } });
        if (showStones) {
            built.mesh = std::move(built.forms.front());
        }
        blocks = built.blocks;
        triangles = static_cast<u32>(built.mesh.indices.size() / 3);
        if (showGround) {
            // The wall's own ground, darker: what the blocks must hide.
            constexpr f32 kStep = 2.0f;
            const i32 nx = static_cast<i32>(2.0f * cliff.halfAlong / kStep);
            const i32 nz = static_cast<i32>(2.0f * cliff.halfAcross / kStep);
            const u32 base = static_cast<u32>(built.mesh.vertices.size());
            for (i32 iz = 0; iz <= nz; ++iz) {
                for (i32 ix = 0; ix <= nx; ++ix) {
                    const f32 x =
                        -cliff.halfAlong + static_cast<f32>(ix) * kStep;
                    const f32 z =
                        -cliff.halfAcross + static_cast<f32>(iz) * kStep;
                    render::MeshVertex vertex;
                    vertex.position = { x, wall.at(x, z), z };
                    vertex.normal = glm::normalize(
                        Vec3 { wall.at(x - 0.5f, z) - wall.at(x + 0.5f, z),
                               1.0f,
                               wall.at(x, z - 0.5f) - wall.at(x, z + 0.5f) });
                    vertex.uv = { 0.0f, 0.0f };
                    vertex.color = Vec3 { 0.6f };
                    built.mesh.vertices.push_back(vertex);
                }
            }
            const u32 row = static_cast<u32>(nx + 1);
            for (i32 iz = 0; iz < nz; ++iz) {
                for (i32 ix = 0; ix < nx; ++ix) {
                    const u32 i = base + static_cast<u32>(iz) * row +
                                  static_cast<u32>(ix);
                    for (const u32 corner :
                         { i, i + row, i + 1, i + 1, i + row, i + row + 1 }) {
                        built.mesh.indices.push_back(corner);
                    }
                }
            }
        }
        return std::move(built.mesh);
    }
    }
    render::MeshData mesh =
        rock::bakeRock(params, static_cast<u32>(glm::clamp(detail, 0, 2)));
    triangles = static_cast<u32>(mesh.indices.size() / 3);
    return mesh;
}

void RockGenTool::apply(const RockGenContext& ctx) {
    if (!placed) {
        return;
    }
    render::VegetationSystem& vegetation = ctx.renderer.vegetationSystem();
    if (meshStale) {
        meshStale = false;
        instanceStale = true;
        render::MeshData mesh = bakeSubject();
        bounds = rock::boundsOf(mesh);
        render::VegetationSystem::flagTriplanar(mesh);
        if (occlusion) {
            // Uncached on purpose: every knob move is a new geometry.
            assets::bakeVertexAo(mesh, 0.5f);
        }
        ctx.renderer.overrideVegetationMesh(ctx.device, kSlot,
                                            std::move(mesh));
    }
    if (instanceStale) {
        instanceStale = false;
        // The projection follows the beds: the slot's tilt is their dip.
        vegetation.setRockSlot(ctx.device, kSlot,
                               glm::radians(subject == RockSubject::Cliff
                                                ? cliff.dipDeg
                                                : params.dipDeg),
                               static_cast<u32>(glm::max(stoneSet, 0)),
                               textureScale, subject == RockSubject::Cliff);
        vegetation.setShowcase(
            ctx.device,
            { { .positionScale = { position, subject == RockSubject::Cliff
                                                 ? 1.0f
                                                 : scale },
                // In [0, tau): the shaders pack the matter flag with the
                // yaw (prop_encoding.glsl, barkLane).
                .params = { glm::radians(yawDeg < 0.0f ? yawDeg + 360.0f
                                                       : yawDeg),
                            0.5f,
                            render::propenc::rigidPhase(0.0f), 1.0e6f } } },
            kSlot);
    }
}

bool RockGenTool::drawFromType(const RockGenContext& ctx, const str& name) {
    typeName = name;
    byHand = false;
    meshStale = true;
    const data::RockTypeForm* form =
        data::findByEditorId<data::RockTypeForm>(ctx.forms, name);
    if (form == nullptr) {
        params = rock::paramsFor(rock::baseType(rock::RockShape::Outcrop),
                                 params.seed);
        return false;
    }
    params = rock::paramsFor(world::toRockType(*form), params.seed);
    stoneSet = glm::clamp(form->stoneSet, 0, kLastStoneSet);
    textureScale = form->textureScale;
    return true;
}

void RockGenTool::place(const RockGenContext& ctx, f32 x, f32 z, f32 yaw) {
    position = { x, render::terrain::height(ctx.terrain, x, z), z };
    yawDeg = yaw;
    placed = true;
    meshStale = true;
}

void RockGenTool::drawKnobs(const RockGenContext& ctx) {
    i32 picked = static_cast<i32>(subject);
    if (ImGui::Combo("Subject", &picked, "One rock\0Masoned cliff\0")) {
        setSubject(static_cast<RockSubject>(picked));
    }
    switch (subject) {
    case RockSubject::Rock:
        drawRockKnobs(ctx);
        break;
    case RockSubject::Cliff:
        drawCliffKnobs();
        break;
    }
    drawStoneKnobs(ctx);
}

void RockGenTool::drawCliffKnobs() {
    bool changed = false;
    i32 seed = static_cast<i32>(cliff.seed);
    if (ImGui::InputInt("Seed", &seed)) {
        cliff.seed = static_cast<u32>(glm::max(seed, 0));
        changed = true;
    }
    ImGui::SeparatorText("Blocks");
    changed |= ImGui::SliderFloat("Tallest block (m)", &cliff.bedThickness,
                                  2.0f, 150.0f, "%.1f");
    changed |= ImGui::SliderFloat("Worn crests (0 = as cut)", &cliff.crownWear,
                           0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Ribs: width (m, 0 = whole fronts)",
                           &cliff.ribWidth, 0.0f, 40.0f, "%.0f");
    changed |= ImGui::SliderFloat("Ribs: how far they part",
                           &cliff.ribDepth, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Tallest block of a wall (m)",
                           &cliff.wallThickness, 10.0f, 200.0f, "%.0f");
    changed |= ImGui::SliderFloat("Widest pillar (m)", &cliff.blockLength,
                                  3.0f, 80.0f, "%.1f");
    changed |= ImGui::SliderFloat("A split cuts the height (chance)",
                                  &cliff.bedSplitChance, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Front edge cut off (chance)",
                                  &cliff.edgeCutChance, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Most of the width an edge cut takes",
                                  &cliff.edgeCutShare, 0.0f, 0.49f, "%.2f");
    changed |= ImGui::SliderFloat("Uneven tops (m)", &cliff.topDrop, 0.0f,
                                  20.0f, "%.1f");
    changed |= ImGui::SliderInt("Size levels", &cliff.levels, 0, 4);
    changed |= ImGui::SliderFloat("Split chance", &cliff.splitChance, 0.0f,
                                  1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Dip (deg)", &cliff.dipDeg, 0.0f, 45.0f,
                                  "%.0f");
    changed |= ImGui::SliderFloat("Least relief (m)", &cliff.reliefMin, 0.05f,
                                  8.0f, "%.2f");
    changed |= ImGui::SliderFloat("Most relief (m)", &cliff.reliefMax, 0.1f,
                                  15.0f, "%.2f");
    changed |= ImGui::SliderFloat("Upright fronts (0 lean, 1 vertical)",
                                  &cliff.upright, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderInt("Folds of a front", &cliff.frontFacets, 0, 3);
    changed |= ImGui::SliderFloat("Fold turn (deg)", &cliff.facetBendDeg,
                                  0.0f, 30.0f, "%.0f");
    changed |= ImGui::SliderFloat("Rounded edges (m, 0 = sharp)",
                                  &cliff.bevel, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Rounded top shoulder (m, 0 = sharp)",
                                  &cliff.crownBevel, 0.0f, 2.0f, "%.2f");
    changed |= ImGui::SliderFloat(
        "Crags: rock share on gentle slopes (1 = all rock)",
        &cliff.cragShare, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Crags: size (m)",
                                  &cliff.cragSize, 10.0f, 300.0f, "%.0f");
    changed |= ImGui::SliderFloat("Full wall from this slope",
                                  &cliff.wallSlope, 0.2f, 0.9f, "%.2f");
    changed |= ImGui::SliderFloat(
        "Upright fronts on walls (0 lean, 1 vertical)", &cliff.wallUpright,
        0.0f, 1.0f, "%.2f");
    changed |= ImGui::SliderFloat("Ledges across a buttress (0 = none)",
                                  &cliff.bedStep, 0.0f, 0.9f, "%.2f");
    changed |= ImGui::SliderFloat("Front tilt (deg)", &cliff.facetTiltDeg,
                                  0.0f, 25.0f, "%.0f");
    changed |= ImGui::SliderInt("Weathering cuts per block", &cliff.wearCuts,
                                0, 6);
    changed |= ImGui::SliderFloat("Weathering depth", &cliff.wear, 0.0f, 0.5f,
                                  "%.2f");
    changed |= ImGui::SliderFloat("Starts at slope (1 - normal y)",
                                  &cliff.slopeMin, 0.1f, 0.8f, "%.2f");
    changed |= ImGui::SliderFloat("Ground read every (m)", &cliff.sampleStep,
                                  0.5f, 4.0f, "%.2f");
    ImGui::SeparatorText("Test wall");
    changed |= ImGui::SliderFloat("Wall height (m)", &wall.height, 5.0f,
                                  120.0f, "%.0f");
    changed |= ImGui::SliderFloat("Wall run (m)", &wall.run, 2.0f, 60.0f,
                                  "%.0f");
    changed |= ImGui::SliderFloat("Face turn off the strike (deg)",
                                  &wall.faceTurnDeg, -90.0f, 90.0f, "%.0f");
    changed |= ImGui::SliderFloat("Bulge (m)", &wall.bulge, 0.0f, 15.0f,
                                  "%.1f");
    changed |= ImGui::Checkbox("Gully (gentle ground, left bare)",
                               &wall.gully);
    changed |= ImGui::SliderFloat("Half length (m)", &cliff.halfAlong, 10.0f,
                                  120.0f, "%.0f");
    changed |= ImGui::SliderFloat("Half depth (m)", &cliff.halfAcross, 10.0f,
                                  80.0f, "%.0f");
    ImGui::SeparatorText("Stones (near the eye)");
    changed |= ImGui::Checkbox("Broken into stones", &showStones);
    changed |= ImGui::SliderFloat("Bed (m)", &cliff.fracture.bed, 0.5f, 6.0f,
                                  "%.1f");
    changed |= ImGui::SliderFloat("Joint to joint (m)", &cliff.fracture.width,
                                  1.0f, 10.0f, "%.1f");
    changed |= ImGui::SliderFloat("Set back by up to (m)",
                                  &cliff.fracture.depth, 0.0f, 2.0f, "%.2f");
    changed |= ImGui::SliderFloat("Share of whole rock",
                                  &cliff.fracture.massive, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::Checkbox("Show the ground under the blocks",
                               &showGround);
    changed |= ImGui::Checkbox("Baked occlusion in the creases", &occlusion);
    meshStale |= changed;
    instanceStale |= ImGui::SliderFloat("Strike facing (deg)", &yawDeg,
                                        -180.0f, 180.0f, "%.0f");
    ImGui::TextDisabled("%u blocks  |  %u triangles%s", blocks, triangles,
                        showGround ? " (ground included)" : "");
}

void RockGenTool::drawRockKnobs(const RockGenContext& ctx) {
    bool changed = false;
    bool redraw = false;
    const char* current = byHand ? "(by hand)" : typeName.c_str();
    if (ImGui::BeginCombo("Type", current)) {
        for (u32 f = 0; f < static_cast<u32>(world::RockFamily::Count); ++f) {
            for (const data::RockTypeForm* form : world::rockTypesOf(
                     ctx.forms, static_cast<world::RockFamily>(f))) {
                if (ImGui::Selectable(form->editorId.c_str(),
                                      !byHand &&
                                          form->editorId == typeName)) {
                    typeName = form->editorId;
                    redraw = true;
                }
            }
        }
        ImGui::EndCombo();
    }
    i32 seed = static_cast<i32>(params.seed);
    if (ImGui::InputInt("Seed", &seed)) {
        params.seed = static_cast<u32>(glm::max(seed, 0));
        redraw = !byHand;
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Next")) {
        ++params.seed;
        redraw = !byHand;
        changed = true;
    }
    if (redraw) {
        drawFromType(ctx, typeName);
        changed = true;
    }
    changed |= ImGui::SliderInt("Detail (0 far, 2 near)", &detail, 0, 2);
    // The knobs below override the type's draw until the type or the
    // seed is picked again.
    bool knob = false;
    knob |= ImGui::SliderFloat("Radius along the strike (m)", &params.radius,
                               0.2f, 8.0f, "%.2f");
    knob |= ImGui::SliderFloat("Elongation", &params.elongation, 0.6f, 2.5f,
                               "%.2f");
    knob |= ImGui::SliderFloat("Height (m)", &params.height, 0.1f, 12.0f,
                               "%.2f");
    knob |= ImGui::SliderFloat("Root depth (m)", &params.rootDepth, 0.0f,
                               8.0f, "%.2f");
    knob |= ImGui::SliderFloat("Dip (deg)", &params.dipDeg, 0.0f, 55.0f,
                               "%.0f");
    knob |= ImGui::SliderInt("Beds", &params.beds, 1, 8);
    knob |= ImGui::SliderFloat("Bed thickness variation",
                               &params.bedVariation, 0.0f, 1.0f, "%.2f");
    knob |= ImGui::SliderFloat("Setback per bed", &params.setback, 0.0f,
                               0.5f, "%.2f");
    knob |= ImGui::SliderFloat("Scarp bias (0 centred, 1 flush)",
                               &params.scarpBias, 0.0f, 1.0f, "%.2f");
    knob |= ImGui::SliderFloat("Overhang (share of a bed)", &params.overhang,
                               0.0f, 1.0f, "%.2f");
    knob |= ImGui::SliderFloat("Split chance", &params.splitChance, 0.0f,
                               1.0f, "%.2f");
    knob |= ImGui::SliderFloat("Joint jitter (deg)", &params.jointJitterDeg,
                               0.0f, 30.0f, "%.0f");
    knob |= ImGui::SliderFloat("Joint lean (deg)", &params.jointLeanDeg, 0.0f,
                               25.0f, "%.0f");
    knob |= ImGui::SliderInt("Oblique joints per bed", &params.corners, 0, 3);
    knob |= ImGui::SliderInt("Weathering cuts per block", &params.wearCuts, 0,
                             16);
    knob |= ImGui::SliderFloat("Weathering depth", &params.wear, 0.0f, 0.6f,
                               "%.2f");
    knob |= ImGui::SliderInt("Hull facets (0 = bare stack)",
                             &params.hullFacets, 0, 16);
    knob |= ImGui::SliderFloat("Hull tightness", &params.hullTightness, 0.5f,
                               1.5f, "%.2f");
    if (knob) {
        byHand = true;
        changed = true;
    }
    changed |= ImGui::Checkbox("Baked occlusion in the creases", &occlusion);
    meshStale |= changed;

    ImGui::SeparatorText("Instance");
    instanceStale |=
        ImGui::SliderFloat("Scale", &scale, 0.05f, 3.0f, "%.2f");
    instanceStale |= ImGui::SliderFloat("Strike facing (deg)", &yawDeg,
                                        -180.0f, 180.0f, "%.0f");
    ImGui::TextDisabled("%u triangles  |  %.1f m wide, %.1f m tall",
                        triangles, 2.0f * bounds.radius * scale,
                        bounds.height * scale);
}

void RockGenTool::drawStoneKnobs(const RockGenContext& ctx) {
    // The look is the vegetation system's own state: every generated
    // rock of the world will read these.
    ImGui::SeparatorText("Stone");
    render::VegetationSystem& vegetation = ctx.renderer.vegetationSystem();
    render::VegetationSystem::RockLook& look = vegetation.rockLook;
    if (!vegetation.stoneLoaded()) {
        ImGui::TextDisabled("Stone textures not found: plain rock.");
    }
    instanceStale |= ImGui::Combo("Stone set", &stoneSet, "Grey (masses)\0Brown (masses)\0Slate (ground rock)\0Cliff (ground cliff)\0");
    instanceStale |= ImGui::SliderFloat("Texture scale (this type)",
                                        &textureScale, 0.25f, 12.0f, "%.2f");
    render::VegetationSystem::StoneLook& stone =
        look.stones[static_cast<size_t>(glm::clamp(stoneSet, 0, kLastStoneSet))];
    ImGui::SliderFloat("Tiles per metre", &stone.tilesPerMeter, 0.03f, 1.0f,
                       "%.2f");
    ImGui::SliderFloat("Band turn (deg)", &stone.bandTurnDeg, -90.0f, 90.0f,
                       "%.0f");
    ImGui::ColorEdit3("Tint", &stone.tint.x,
                      ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
    ImGui::SliderFloat("Relief depth", &look.parallax, 0.0f, 0.15f, "%.3f");
    ImGui::SliderFloat("Hex cell (uv)", &look.hexCell, 0.2f, 3.0f, "%.2f");
    ImGui::SliderFloat("Hex seam sharpness", &look.hexSharpness, 1.0f, 12.0f,
                       "%.1f");
    ImGui::SeparatorText("Deposits on the ledges");
    ImGui::SliderFloat("Strength", &look.depositStrength, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Starts at slope (normal y)", &look.depositSlope, 0.3f,
                       1.0f, "%.2f");
    ImGui::SliderFloat("Moss share", &look.mossShare, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Snow", &look.snowStrength, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Softens the relief", &look.depositSoften, 0.0f, 1.0f,
                       "%.2f");
    ImGui::SeparatorText("Form of the large faces (cliffs)");
    ImGui::SliderFloat("Form scale (x the grain, 0 = none)", &look.formScale,
                       0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Form turns the normal", &look.formNormal, 0.0f, 10.0f,
                       "%.1f");
    ImGui::SliderFloat("Form darkens the hollows", &look.formShade, 0.0f,
                       1.5f, "%.2f");
    ImGui::SliderFloat("Turf on the tops", &look.cliffTurf, 0.0f, 1.0f,
                       "%.2f");
    ImGui::SliderFloat("Cliff faces: streaks (0 = none)", &look.cliffStreaks,
                       0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Cliff faces: patches (0 = none)", &look.cliffPatches,
                       0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Cliff faces: strata (0 = none)", &look.cliffStrata,
                       0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Cliffs meet the ground over (m, 0 = none)",
                       &look.cliffContact, 0.0f, 4.0f, "%.2f");
    ImGui::Checkbox("Cliff turf is the ground's own grass",
                    &look.cliffGroundGrass);
    if (ImGui::Button("Save the look (mods/rock-look.toml)")) {
        saveRockLook(ctx.renderer, ctx.forms, ctx.formTypes);
    }
    ImGui::TextDisabled("(types: rocks.toml — shapes are not saved here)");
}

} // namespace game
