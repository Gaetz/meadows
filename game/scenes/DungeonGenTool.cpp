#include "game/scenes/DungeonGenTool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include <imgui.h>

#include "data/forms/CoreForms.hpp"
#include "data/forms/DungeonForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/VisualForms.hpp"
#include "engine/assets/CookedMesh.hpp"
#include "engine/core/Log.hpp"
#include "engine/platform/Paths.hpp"
#include "world/dungeon/DungeonRecords.hpp"
#include "world/dungeon/DungeonTheme.hpp"
#include "world/worldspace/WorldForms.hpp"

namespace game {

namespace {

// The generated-records guid family, next slot after terrain's 7e88a111:
// stable across re-Accepts (re-bake = patch). The caller combines it with
// the theme.
core::Guid dungeonGuidFor(u32 seed) {
    char text[40];
    std::snprintf(text, sizeof(text), "7e88a112-0000-4000-8000-%012llx",
                  static_cast<unsigned long long>(seed));
    return *core::Guid::fromString(text);
}

core::Guid cellMeshAssetGuid(const core::Guid& dungeonId, i32 cx, i32 cz) {
    const u64 key = (static_cast<u64>(static_cast<u32>(cx)) << 32) |
                    static_cast<u64>(static_cast<u32>(cz));
    return core::Guid::combine(dungeonId,
                               core::Guid { key, 0x636D657368617373ull });
}

core::Guid pieceMeshAssetGuid(const core::Guid& dungeonId, i32 piece) {
    return core::Guid::combine(
        dungeonId,
        core::Guid { static_cast<u64>(piece), 0x7069656365617373ull });
}

core::Guid navAssetGuid(const core::Guid& dungeonId) {
    return core::Guid::combine(dungeonId,
                               core::Guid { 1, 0x6E76676173736574ull });
}

} // namespace

void DungeonGenTool::drawPanel(const DungeonGenContext& ctx) {
    if (!ImGui::CollapsingHeader("Dungeon generation")) {
        return;
    }
    if (!seedInit) {
        seed = ctx.defaultSeed;
        seedInit = true;
    }
    Baked finished;
    while (done->tryPop(finished)) {
        baking = false;
        baked = std::move(finished);
    }

    vector<const data::DungeonThemeForm*> themes;
    data::forEach<data::DungeonThemeForm>(
        ctx.forms,
        [&](const data::DungeonThemeForm& theme) { themes.push_back(&theme); });
    if (themes.empty()) {
        ImGui::TextDisabled("No DungeonThemeForm in the plugin stack "
                            "(base/dungeons.toml).");
        return;
    }
    themeIndex = std::clamp(themeIndex, 0, static_cast<i32>(themes.size()) - 1);
    const data::DungeonThemeForm& theme =
        *themes[static_cast<size_t>(themeIndex)];
    if (ImGui::BeginCombo("Theme", theme.editorId.c_str())) {
        for (i32 i = 0; i < static_cast<i32>(themes.size()); ++i) {
            if (ImGui::Selectable(
                    themes[static_cast<size_t>(i)]->editorId.c_str(),
                    i == themeIndex)) {
                themeIndex = i;
            }
        }
        ImGui::EndCombo();
    }
    int seedInt = static_cast<int>(seed);
    if (ImGui::InputInt("Dungeon seed", &seedInt)) {
        seed = static_cast<u32>(seedInt);
    }
    ImGui::Checkbox("Override the theme's layout", &overrideLayout);
    if (overrideLayout) {
        ImGui::SliderInt("Floors", &floors, 1, 4);
        ImGui::SliderInt("Grid (size)", &gridXZ, 8, 14);
        ImGui::SliderInt("Voids (chasms, chambers)", &voids, 0, 3);
    }
    if (baking) {
        ImGui::TextDisabled("Baking on a worker...");
    } else if (ImGui::Button("Bake dungeon")) {
        baking = true;
        baked.reset();
        world::DungeonThemeBuild build =
            world::buildDungeonTheme(ctx.forms, theme, seed);
        if (overrideLayout) {
            build.params.space.floors = floors;
            build.params.space.gridX = gridXZ;
            build.params.space.gridZ = gridXZ;
            build.params.space.spaces = voids;
        }
        const auto work = [build = std::move(build), queue = done,
                           jobsRef = ctx.jobs, themeId = theme.id,
                           themeName = theme.editorId, bakeSeed = seed] {
            if (jobsRef && jobsRef->isStopping()) {
                return; // abandonable at shutdown
            }
            queue->push({ dungeon::bakeDungeon(build.params), build.palette,
                          themeId, themeName, bakeSeed });
        };
        if (ctx.jobs) {
            ctx.jobs->enqueue(work);
        } else {
            work();
        }
    }
    if (baked) {
        const dungeon::DungeonBakeResult& result = baked->result;
        if (result.empty()) {
            ImGui::TextColored({ 1.0f, 0.5f, 0.4f, 1.0f },
                               "Bake failed: no layout passed (bigger grid, "
                               "fewer voids?)");
        } else {
            ImGui::Text("%s, seed %u: %zu stations, %zu cells, %zu torches",
                        baked->themeName.c_str(), baked->seed,
                        result.space.stations.size(),
                        result.cellMeshes.size(), result.torches.size());
            ImGui::TextWrapped("%s", dungeon::toText(result.metrics).c_str());
            if (ImGui::Button("Accept -> records (door here)")) {
                accept(ctx);
            }
        }
    }
    ImGui::TextDisabled("Output = ordinary records; retouch with the level "
                        "editor, Export ships the mod.");
}

core::Guid DungeonGenTool::generateNow(const DungeonGenContext& ctx,
                                       const str& theme, u32 newSeed,
                                       str& message) {
    const auto* form =
        data::findByEditorId<data::DungeonThemeForm>(ctx.forms, theme);
    if (!form) {
        message = "no dungeon theme named '" + theme + "'";
        return {};
    }
    world::DungeonThemeBuild build =
        world::buildDungeonTheme(ctx.forms, *form, newSeed);
    baked = Baked { dungeon::bakeDungeon(build.params), build.palette,
                    form->id, form->editorId, newSeed };
    seed = newSeed;
    if (baked->result.empty()) {
        message = theme + " seed " + std::to_string(newSeed) +
                  ": no layout passed";
        return {};
    }
    const core::Guid arrival = accept(ctx);
    message = theme + " seed " + std::to_string(newSeed) + ": " +
              dungeon::toText(baked->result.metrics);
    return arrival;
}

core::Guid DungeonGenTool::accept(const DungeonGenContext& ctx) {
    if (!baked || baked->result.empty()) {
        return {};
    }
    const auto* activeWs = static_cast<const world::WorldspaceForm*>(
        ctx.forms.get(ctx.activeWorldspace));
    if (!activeWs) {
        LOG_ERROR("Dungeon gen: no active worldspace for the door");
        return {};
    }
    const dungeon::DungeonBakeResult* result = &baked->result;
    const u32 bakedSeed = baked->seed;
    // One identity per (seed, theme): the same seed in another theme is
    // another dungeon, not an overwrite of the first.
    const core::Guid dungeonId =
        core::Guid::combine(dungeonGuidFor(bakedSeed), baked->theme);
    const bool acceptedBefore =
        std::find(accepted.begin(), accepted.end(), dungeonId) !=
        accepted.end();
    // Records for this dungeon already RESOLVED (a mod exported by an
    // earlier session): staging updates them in place, so this session
    // plays THIS bake — but the mod on disk still carries the old one.
    if (ctx.forms.find(dungeonId) && !acceptedBefore) {
        LOG_WARN("Dungeon gen: {} seed {} was exported by a previous "
                 "session — its records are updated live to this bake. "
                 "Export again or the next session reloads the old version.",
                 baked->themeName, bakedSeed);
    }
    // Assets: write EVERY file first, register nothing until all of them
    // landed — a failed write must leave no half-registered state (the
    // seed stays un-accepted, so Accept can simply be retried; orphan
    // files from the failed run are rewritten then).
    char dirName[96];
    std::snprintf(dirName, sizeof(dirName), "%s_%u", baked->themeName.c_str(),
                  bakedSeed);
    const auto modsDir = platform::executableDir() / "data" / "mods";
    const auto dir = modsDir / "dungeons" / dirName;
    std::error_code errc;
    std::filesystem::create_directories(dir, errc);

    vector<std::pair<core::Guid, str>> writtenAssets;
    writtenAssets.reserve(result->cellMeshes.size() +
                          result->pieces.size() + 1);
    for (const auto& cellMesh : result->cellMeshes) {
        char name[64];
        std::snprintf(name, sizeof(name), "cell_%d_%d.cmesh", cellMesh.cx,
                      cellMesh.cz);
        if (!assets::saveCookedMesh(dir / name, cellMesh.mesh,
                                    dungeon::kDungeonBakeVersion)) {
            LOG_ERROR("Dungeon gen: writing {} failed — accept aborted, "
                      "nothing registered (retry Accept)",
                      (dir / name).string());
            return {};
        }
        writtenAssets.emplace_back(
            cellMeshAssetGuid(dungeonId, cellMesh.cx, cellMesh.cz),
            str { "dungeons/" } + dirName + "/" + name);
    }
    for (size_t i = 0; i < result->pieces.size(); ++i) {
        const str name = result->pieces[i].name + ".cmesh";
        if (!assets::saveCookedMesh(dir / name, result->pieces[i].mesh,
                                    dungeon::kDungeonBakeVersion)) {
            LOG_ERROR("Dungeon gen: writing {} failed — accept aborted, "
                      "nothing registered (retry Accept)",
                      (dir / name).string());
            return {};
        }
        writtenAssets.emplace_back(
            pieceMeshAssetGuid(dungeonId, static_cast<i32>(i)),
            str { "dungeons/" } + dirName + "/" + name);
    }
    if (!dungeon::writeNvgFile(dir / "nav.nvg", result->navGrid,
                               dungeon::kDungeonBakeVersion)) {
        LOG_ERROR("Dungeon gen: writing {} failed — accept aborted, "
                  "nothing registered (retry Accept)",
                  (dir / "nav.nvg").string());
        return {};
    }
    writtenAssets.emplace_back(navAssetGuid(dungeonId),
                               str { "dungeons/" } + dirName + "/nav.nvg");

    if (!acceptedBefore) {
        accepted.push_back(dungeonId);
    }
    for (const auto& [asset, relative] : writtenAssets) {
        ctx.assetDb.add(asset, modsDir, relative);
        ctx.levelEditor.addExportAsset(asset, relative);
    }
    const core::Guid navAsset = navAssetGuid(dungeonId);

    // The outside door: at the camera, in the active worldspace's cell
    // (materialized live + shipped, the ensureCell pattern).
    const f32 cellSize = activeWs->cellSize;
    const i32 gx = static_cast<i32>(std::floor(ctx.cameraPos.x / cellSize));
    const i32 gz = static_cast<i32>(std::floor(ctx.cameraPos.z / cellSize));
    world::DungeonAnchor anchor;
    anchor.cell = ctx.levelEditor.ensureCell(ctx.worldModel, ctx.forms,
                                             ctx.activeWorldspace, gx, gz);
    anchor.doorPos = ctx.cameraPos;
    anchor.yawDeg = ctx.cameraYawDeg;

    // Dress the doors with whatever door leaf the data already ships
    // (first DoorForm with a model): no asset guid hardcoded, and a
    // data-less session degrades to the placeholder box.
    core::Guid doorModel;
    core::Guid doorMaterial;
    data::forEach<world::DoorForm>(ctx.forms, [&](const world::DoorForm& d) {
        if (!doorModel.isValid() && d.model.isValid()) {
            doorModel = d.model;
            doorMaterial = d.material;
        }
    });

    char dungeonName[96];
    std::snprintf(dungeonName, sizeof(dungeonName), "%s_%u",
                  baked->themeName.c_str(), bakedSeed);
    const str name = dungeonName;
    const std::function<core::Guid(i32, i32)> cellAsset = [&](i32 cx, i32 cz) {
        return cellMeshAssetGuid(dungeonId, cx, cz);
    };
    const std::function<core::Guid(i32)> pieceAsset = [&](i32 piece) {
        return pieceMeshAssetGuid(dungeonId, piece);
    };
    const vector<world::DungeonAnchor> anchors { anchor };
    const world::DungeonStageResult staged =
        world::stageDungeonRecords(world::DungeonStageInputs {
            ctx.levelEditor.editSession(), ctx.forms, ctx.worldModel, *result,
            dungeonId, name, cellAsset, navAsset, anchors, baked->palette,
            &pieceAsset, doorModel, doorMaterial });
    LOG_INFO("Dungeon gen: '{}' staged ({} cells, {} torches) — door at "
             "({:.1f}, {:.1f}, {:.1f}); Export writes the mod",
             dungeonName, staged.cellCount, staged.torchCount,
             ctx.cameraPos.x, ctx.cameraPos.y, ctx.cameraPos.z);
    return staged.insideArrivalRefs.empty() ? core::Guid {}
                                            : staged.insideArrivalRefs[0];
}

} // namespace game
