# meadows-runtime — the reusable runtime bridge: the single ECS↔rhi seam (scene
# submission, texture resolution). It sits ABOVE meadows and meadows-world, so
# the engine lib never depends on world/ (DAG stays acyclic). A future editor
# (in-engine or standalone) reuses this without the game executable.
add_library(meadows-runtime STATIC
    Barter.cpp
    InputActions.cpp
    InventoryView.cpp
    LevelEditor.cpp
    MapRaster.cpp
    SaveGame.cpp
    SceneStack.cpp
    SceneSubmit.cpp
    ScreenStack.cpp
    Settings.cpp
    SoundResolver.cpp
    MapBaker.cpp
    TerrainCacheSweep.cpp
    WorldAhead.cpp
    WorldIdentity.cpp
    MapView.cpp
    TerrainGenTuning.cpp
    TerrainBakeStreamer.cpp
    TerrainCollision.cpp
    scenes/DungeonGenTool.cpp
    scenes/TerrainGenTool.cpp
    RendererAssets.cpp
    VegetationCollision.cpp
    WeaponMeshes.cpp
)
target_link_libraries(meadows-runtime PUBLIC meadows-render meadows-world
                      meadows-physics meadows-audio
                      PRIVATE tomlplusplus::tomlplusplus) # settings.toml (C9.2)
# Same no-exceptions toml++ mode as meadows-data (parse_result error path).
target_compile_definitions(meadows-runtime PRIVATE TOML_EXCEPTIONS=0)
meadows_set_warnings(meadows-runtime)
target_precompile_headers(meadows-runtime PRIVATE
        <algorithm> <cmath> <cstdio> <cstring> <functional> <memory>
        <optional> <string> <unordered_map> <vector> <glm/glm.hpp>
        <engine/core/Log.hpp> <engine/ecs/World.hpp>
        <data/forms/FormDatabase.hpp> <data/forms/CoreForms.hpp>
        <data/forms/FormQuery.hpp> <gameplay/ability/AbilitySystem.hpp>
        <world/scene/Components.hpp> <world/worldspace/WorldForms.hpp>)

add_executable(true-adventurer
    main.cpp
    AllForms.cpp
    scenes/WorldDemoScene.cpp
    scenes/CombatArenaScene.cpp
    scenes/StatsScene.cpp
    scenes/EditorScene.cpp
    scenes/FollowerCombat.cpp
    scenes/FollowerController.cpp
    scenes/FollowerSocial.cpp
    scenes/FxDirector.cpp
    scenes/AmbientFxController.cpp
    scenes/FireDirector.cpp
    scenes/GameHud.cpp
    scenes/InteractionController.cpp
    scenes/InteractionBodies.cpp
    scenes/InteractionGrab.cpp
    scenes/InteractionFade.cpp
    scenes/LandscapeScene.cpp
    scenes/MapController.cpp
    scenes/BuildingGenTool.cpp
    scenes/DungeonBench.cpp
    scenes/RockCreationScene.cpp
    scenes/RockGenTool.cpp
    scenes/VillageBuildings.cpp
    scenes/MapDungeons.cpp
    scenes/MiniMapPanel.cpp
    scenes/NpcCombatController.cpp
    scenes/NpcDirector.cpp
    scenes/NpcMovement.cpp
    scenes/NpcScheduleController.cpp
    scenes/LooseProps.cpp
    CharacterLibrary.cpp
    scenes/CharacterBench.cpp
    scenes/FootGround.cpp
    scenes/PlayerBody.cpp
    scenes/ChargenScreen.cpp
    scenes/NewWorldScreen.cpp
    scenes/NpcSpawner.cpp
    scenes/OptionsController.cpp
    scenes/PlayerController.cpp
    scenes/PlayerDefeat.cpp
    scenes/Pickpocket.cpp
    scenes/ProjectileDirector.cpp
    scenes/QuestDirector.cpp
    scenes/RenderTuningIo.cpp
    scenes/RideController.cpp
    scenes/SandboxWorldController.cpp
    scenes/SaveController.cpp
    scenes/SceneConsole.cpp
    scenes/SpiritDirector.cpp
    scenes/SpiritEarth.cpp
    scenes/SpiritFire.cpp
    scenes/SpiritWater.cpp
    scenes/SpiritWind.cpp
    scenes/SceneEditor.cpp
    scenes/StreamingController.cpp
    scenes/TerrainSculptTool.cpp
    scenes/TreeCreationScene.cpp
    scenes/UiRouter.cpp
    scenes/WarmupController.cpp
    scenes/WeatherController.cpp
    ui/AbilityPanel.cpp
    ui/TestActor.cpp
    ui/CharacterStatsPanel.cpp
    ui/AnimGraphPanel.cpp
    ui/AnimPreviewPanel.cpp
    ui/ClipTimelinePanel.cpp
    ui/ConditionBuilder.cpp
    ui/ConsolePanel.cpp
    ui/DialogueGraphPanel.cpp
    ui/EffectPanel.cpp
    ui/EventPicker.cpp
    ui/FieldWidgets.cpp
    ui/FormPicker.cpp
    ui/GraphPanelCommon.cpp
    ui/FxPanel.cpp
    ui/Keywords.cpp
    ui/NodeCanvas.cpp
    ui/PropertyGrid.cpp
    ui/QuestGraphPanel.cpp
    ui/RenderTuningPanels.cpp
)
target_link_libraries(true-adventurer PRIVATE meadows-runtime meadows-data
                      meadows-narrative meadows-script meadows-ui
                      meadows-audio imguizmo imgui-node-editor)
meadows_set_warnings(true-adventurer)
# The scene TUs pull the whole engine through their headers: this band is
# what turns a 30 s scene compile into a header-cache hit.
target_precompile_headers(true-adventurer PRIVATE
        <algorithm> <cmath> <cstdio> <cstring> <functional> <memory>
        <optional> <string> <unordered_map> <vector> <glm/glm.hpp>
        <glm/gtc/quaternion.hpp> <imgui.h>
        <engine/core/Log.hpp> <engine/ecs/World.hpp>
        <engine/render/landscape/TerrainNoise.hpp>
        <data/forms/FormDatabase.hpp> <data/forms/CoreForms.hpp>
        <data/forms/FormQuery.hpp> <gameplay/ability/AbilitySystem.hpp>
        <gameplay/ability/GameplayEffects.hpp>
        <world/scene/Components.hpp> <world/worldspace/WorldForms.hpp>)

# Game data (plugins + assets) and engine shaders ship next to the
# executable — as a custom target the exe DEPENDS on, so it runs on EVERY
# build (a POST_BUILD only fired when the exe relinked: a data-only edit
# left the build dir stale — the 2026-07-12 lesson). `_if_different`
# (CMake 3.26) only rewrites what changed.
# Terrain material auto-cook: when the CC0 source maps are present
# (the maps the manifest names are tracked under assets-src/terrain;
# without them the committed .mtex simply ship as-is), re-run the cooker
# whenever the
# manifest or any source PNG is newer than the cooked arrays. Runs
# BEFORE game-data so the fresh .mtex are what gets copied.
set(TERRAIN_MATERIALS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/data/base/textures/terrain)
set(TERRAIN_MATERIALS_MANIFEST
    ${CMAKE_CURRENT_SOURCE_DIR}/data/base/terrain/materials.toml)
# A machine with a PARTIAL assets-src/ (travel laptop) opts out with
# -DMEADOWS_COOK_TERRAIN_MATERIALS=OFF and ships the committed .mtex,
# exactly like a fresh clone.
option(MEADOWS_COOK_TERRAIN_MATERIALS
       "Re-cook terrain .mtex when assets-src/terrain is present" ON)
if(MEADOWS_COOK_TERRAIN_MATERIALS
   AND EXISTS ${PROJECT_SOURCE_DIR}/assets-src/terrain)
    file(GLOB_RECURSE TERRAIN_MATERIAL_SOURCES
         ${PROJECT_SOURCE_DIR}/assets-src/terrain/*.png)
    add_custom_command(
        OUTPUT ${TERRAIN_MATERIALS_DIR}/terrain_albedo.mtex
               ${TERRAIN_MATERIALS_DIR}/terrain_normal.mtex
               ${TERRAIN_MATERIALS_DIR}/terrain_orm.mtex
               ${TERRAIN_MATERIALS_DIR}/terrain_height.mtex
        COMMAND $<TARGET_FILE:cooker> cook-terrain-materials
                ${TERRAIN_MATERIALS_MANIFEST} ${TERRAIN_MATERIALS_DIR}
        DEPENDS ${TERRAIN_MATERIALS_MANIFEST}
                ${TERRAIN_MATERIAL_SOURCES}
        COMMENT "Cooking terrain material arrays (.mtex)"
        VERBATIM
    )
    add_custom_target(terrain-materials
        DEPENDS ${TERRAIN_MATERIALS_DIR}/terrain_albedo.mtex
                ${TERRAIN_MATERIALS_DIR}/terrain_normal.mtex
                ${TERRAIN_MATERIALS_DIR}/terrain_orm.mtex
                ${TERRAIN_MATERIALS_DIR}/terrain_height.mtex)
    # Order-only: the cooker must EXIST to cook, but a relinked cooker
    # (every engine change) must not re-cook a minute of BC7 — only the
    # manifest and the source maps above make the arrays stale.
    add_dependencies(terrain-materials cooker)
else()
    add_custom_target(terrain-materials)
endif()

# The buildings' material arrays (docs/BATI.md): the same cook, a second
# manifest, under the same opt-out and the same order-only rule.
set(BUILDING_MATERIALS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/data/base/textures/buildings)
set(BUILDING_MATERIALS_MANIFEST
    ${CMAKE_CURRENT_SOURCE_DIR}/data/base/buildings/materials.toml)
if(MEADOWS_COOK_TERRAIN_MATERIALS
   AND EXISTS ${PROJECT_SOURCE_DIR}/assets-src/buildings)
    file(GLOB_RECURSE BUILDING_MATERIAL_SOURCES
         ${PROJECT_SOURCE_DIR}/assets-src/buildings/*.png)
    add_custom_command(
        OUTPUT ${BUILDING_MATERIALS_DIR}/building_albedo.mtex
               ${BUILDING_MATERIALS_DIR}/building_normal.mtex
               ${BUILDING_MATERIALS_DIR}/building_orm.mtex
               ${BUILDING_MATERIALS_DIR}/building_height.mtex
        COMMAND $<TARGET_FILE:cooker> cook-terrain-materials
                ${BUILDING_MATERIALS_MANIFEST} ${BUILDING_MATERIALS_DIR}
                building
        DEPENDS ${BUILDING_MATERIALS_MANIFEST}
                ${BUILDING_MATERIAL_SOURCES}
        COMMENT "Cooking building material arrays (.mtex)"
        VERBATIM
    )
    add_custom_target(building-materials
        DEPENDS ${BUILDING_MATERIALS_DIR}/building_albedo.mtex
                ${BUILDING_MATERIALS_DIR}/building_normal.mtex
                ${BUILDING_MATERIALS_DIR}/building_orm.mtex
                ${BUILDING_MATERIALS_DIR}/building_height.mtex)
    add_dependencies(building-materials cooker)
else()
    add_custom_target(building-materials)
endif()

add_custom_target(game-data
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/data
            $<TARGET_FILE_DIR:true-adventurer>/data
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            ${PROJECT_SOURCE_DIR}/engine/render/landscape/shaders
            $<TARGET_FILE_DIR:true-adventurer>/data/shaders
    COMMENT "Syncing game data + shaders"
    VERBATIM
)
add_dependencies(game-data terrain-materials building-materials)
add_dependencies(true-adventurer game-data)
