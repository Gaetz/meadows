# meadows — the engine BASE library: core, reflection, platform, assets, anim,
# fx. The game links against this; nothing in here may depend on game code.
# The renderer/RHI live in meadows-render below (audit U9-3): the sim libs
# (data/ecs/gameplay/world/script/narrative) link only this base, and the
# meadows-simlink target (tests/) proves at LINK level that no sim object
# references a render/rhi/GL symbol (§2.10). Engine.cpp/Game.cpp stay here
# (they reference render symbols, resolved when the final exe links
# meadows-render — the sim never pulls their objects).
add_library(meadows STATIC
    Engine.cpp
    Game.cpp
    anim/Anim.cpp
    anim/FootPlant.cpp
    anim/GltfSkeleton.cpp
    anim/Inertialize.cpp
    anim/Retarget.cpp
    anim/TwoBoneIk.cpp
    assets/AssetDatabase.cpp
    assets/CookedMesh.cpp
    assets/CookedTexture.cpp
    fx/Particles.cpp
    assets/GltfMesh.cpp
    assets/Image.cpp
    assets/MeshSimplify.cpp
    assets/StbImpl.cpp
    assets/VertexAo.cpp
    assets/VertexAoCache.cpp
    character/CharacterBake.cpp
    character/CookedCharacter.cpp
    character/FittedPart.cpp
    core/Bezier.cpp
    core/DiskCache.cpp
    core/DetMath.cpp
    core/Guid.cpp
    core/Jobs.cpp
    core/Log.cpp
    dungeon/BlockMesh.cpp
    dungeon/CarvePlan.cpp
    dungeon/DensityField.cpp
    building/Building.cpp
    building/Furniture.cpp
    rock/Cliff.cpp
    rock/CliffFracture.cpp
    rock/Rock.cpp
    rock/Solid.cpp
    dungeon/DungeonBake.cpp
    dungeon/DungeonKit.cpp
    dungeon/DungeonMetrics.cpp
    dungeon/DungeonPieces.cpp
    dungeon/DungeonPopulate.cpp
    dungeon/DungeonShade.cpp
    dungeon/DungeonValidate.cpp
    dungeon/MeshExtract.cpp
    dungeon/MissionGraph.cpp
    dungeon/NavGrid.cpp
    dungeon/SpaceCarve.cpp
    dungeon/SpaceGraph.cpp
    reflect/Registry.cpp
    reflect/ValueText.cpp
    terrain/RiverGeometry.cpp
    terrain/WaterBodies.cpp
    terrain/PathField.cpp
    terrain/WaterQuery.cpp
    terrain/FireField.cpp
    terrain/WindField.cpp
    terrain/WaterSim.cpp
    terrain/TerrainNoise.cpp
    terrain/WaterGeometry.cpp
    terrain/WaterSimControl.cpp
    terrain/SandboxTerrain.cpp
    terrain/generation/Authoring.cpp
    terrain/generation/Finalize.cpp
    terrain/generation/FineErosion.cpp
    terrain/generation/FluvialErosion.cpp
    terrain/generation/Hydrology.cpp
    terrain/generation/MapExport.cpp
    terrain/generation/DungeonSites.cpp
    terrain/generation/PoiPlan.cpp
    terrain/generation/MapGrid.cpp
    terrain/generation/ZonePlan.cpp
    terrain/generation/Settlements.cpp
    terrain/generation/RouteField.cpp
    terrain/generation/PathTrace.cpp
    terrain/generation/PathNetwork.cpp
    terrain/generation/PathCarve.cpp
    terrain/generation/VillageLots.cpp
    terrain/generation/MasterNetwork.cpp
    terrain/generation/ContinentGround.cpp
    terrain/generation/TerrainGen.cpp
    terrain/generation/WorldLayer.cpp
    terrain/generation/ThermalErosion.cpp
    terrain/generation/TileBake.cpp
    terrain/generation/MapHydrology.cpp
    terrain/generation/MapLine.cpp
    terrain/generation/WaterSolve.cpp
    platform/common/Input.cpp
    platform/common/Paths.cpp
    platform/common/Window.cpp
)

# Per-OS platform sources are selected here at configure time (§3.1), e.g.:
#   if(WIN32)
#       target_sources(meadows PRIVATE platform/win32/Paths.cpp)
#   elseif(LINUX)
#       target_sources(meadows PRIVATE platform/posix/Paths.cpp)
#   endif()
# Nothing OS-specific is needed yet: SDL3 covers it all so far.

target_include_directories(meadows PUBLIC ${PROJECT_SOURCE_DIR})

# imgui is PUBLIC: the game emits its own dev-UI widgets in Game::drawUi.
# glad moved to meadows-render with the GL backend (audit U9-3).
target_link_libraries(meadows
    PUBLIC spdlog::spdlog glm::glm imgui
    PRIVATE SDL3::SDL3 stb cgltf meshoptimizer core-math
)

# Compile LOG_TRACE/LOG_DEBUG out of release builds.
target_compile_definitions(meadows PUBLIC
    $<$<CONFIG:Debug>:SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_TRACE>
    $<$<NOT:$<CONFIG:Debug>>:SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_INFO>
)

meadows_set_warnings(meadows)
# Precompiled headers: the STL/glm/log band every TU pays for. Only headers
# that are stable and macro-neutral belong here; the *_IMPLEMENTATION TUs
# keep their own include order.
target_precompile_headers(meadows PRIVATE
        <algorithm> <cmath> <cstdio> <cstring> <functional> <memory>
        <optional> <string> <unordered_map> <vector> <glm/glm.hpp>
        <engine/core/Log.hpp> <engine/core/Jobs.hpp>)
set_source_files_properties(assets/StbImpl.cpp assets/GltfMesh.cpp
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

# meadows-render — the renderer + RHI, split out of the base lib (audit U9-3)
# so the sim can be link-proven render-free (§2.10). Same sources, same flags:
# behavior is identical by construction; only archive membership changed.
# GlContext lives here (the GL half of the platform layer), ImGuiLayer too
# (the assumed dev-UI GL exception, §3).
add_library(meadows-render STATIC
    platform/common/GlContext.cpp
    render/FlyCamera.cpp
    render/FrameComposer.cpp
    render/landscape/FrameLanes.cpp
    render/GpuProbe.cpp
    render/MeshBuilder.cpp
    render/MeshCache.cpp
    render/ShaderLibrary.cpp
    render/SpriteRenderer.cpp
    render/TextureCache.cpp
    render/WorldRenderer.cpp
    render/landscape/ChunkOcclusion.cpp
    render/landscape/FarTerrain.cpp
    render/landscape/TreeImpostorAtlas.cpp
    render/landscape/FxRenderer.cpp
    render/landscape/GpuOcclusion.cpp
    render/landscape/GrassSystem.cpp
    render/landscape/HeightField.cpp
    render/landscape/LightClusters.cpp
    render/landscape/MistMap.cpp
    render/landscape/NoiseVolume.cpp
    render/landscape/FrameCapture.cpp
    render/landscape/PostFx.cpp
    render/landscape/SsdmChain.cpp
    render/landscape/LocalExposure.cpp
    render/landscape/TemporalAa.cpp
    render/landscape/FrameDecisions.cpp
    render/landscape/RadianceCascades.cpp
    render/landscape/ShadowMapper.cpp
    render/landscape/Atmosphere.cpp
    render/landscape/SkyAmbient.cpp
    render/landscape/SkySystem.cpp
    render/landscape/SplatTextures.cpp
    render/landscape/TerrainLightMap.cpp
    render/landscape/TerrainShadeMap.cpp
    render/landscape/TerrainPathMap.cpp
    render/landscape/BuildingMaterials.cpp
    render/landscape/FireScorchMap.cpp
    render/landscape/TerrainSystem.cpp
    render/landscape/TreeWood.cpp
    render/landscape/TreeGrowth.cpp
    render/landscape/VegetationAssets.cpp
    render/landscape/StoneMesh.cpp
    render/landscape/VegetationCliffs.cpp
    render/landscape/VegetationFarCliffs.cpp
    render/landscape/CliffDressing.cpp
    render/landscape/VegetationScatter.cpp
    render/landscape/VegetationStreaming.cpp
    render/landscape/VegetationSystem.cpp
    render/landscape/WaterSystem.cpp
    render/landscape/WaterRenderer.cpp
    rhi/Device.cpp
    rhi/UniqueHandle.cpp
    rhi/backends/gl/GlDevice.cpp
    rhi/backends/gl/GlDeviceBase.cpp
    rhi/backends/gl/GlDevice46.cpp
    rhi/backends/gl/GlDevice41.cpp
    ui/ImGuiLayer.cpp
)
if(APPLE)
    # §3.1 first per-OS source: Cocoa activation (keyboard needs the app to
    # be ACTIVE — see platform/macos/Activation.mm).
    target_sources(meadows-render PRIVATE platform/macos/Activation.mm)
    # Objective-C++ cannot consume the C++ PCH below.
    set_source_files_properties(platform/macos/Activation.mm
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_link_libraries(meadows-render PUBLIC "-framework AppKit")
endif()
target_link_libraries(meadows-render
    PUBLIC meadows
    PRIVATE SDL3::SDL3 glad stb
)

# Vulkan RHI backend (docs/RENDERING.md), gated by the top-level compile-time
# switch. Vulkan types stay confined to the backend directory (pimpl, §3.1:
# VulkanInternal.hpp is the backend-private header shared by its TUs); SDL3
# (already linked) provides the Vulkan surface + loader glue.
if(MEADOWS_RHI_VULKAN)
    # VulkanSurface.cpp is the Vulkan half of the platform layer, and lives
    # here for the same reason GlContext.cpp does: it needs the graphics API's
    # headers, which the base lib must stay free of.
    target_sources(meadows-render PRIVATE
        platform/common/VulkanSurface.cpp
        rhi/backends/vulkan/VulkanDevice.cpp
        rhi/backends/vulkan/VulkanCommandBuffer.cpp
        rhi/backends/vulkan/VulkanShader.cpp
        rhi/backends/vulkan/VulkanTransfer.cpp
        rhi/backends/vulkan/VulkanFrame.cpp
        rhi/backends/vulkan/VulkanResources.cpp)
    target_link_libraries(meadows-render PRIVATE Vulkan::Vulkan
        ${MEADOWS_SHADERC_LIBRARY} spirv-reflect-static)
    target_compile_definitions(meadows-render PRIVATE MEADOWS_RHI_VULKAN)
    target_include_directories(meadows-render SYSTEM PRIVATE
        ${VulkanMemoryAllocator_SOURCE_DIR}/include)
endif()

# Debug builds hot-reload shaders straight from the repo's source directory
# (editing a .vert/.frag reloads live); other builds read <exe>/data/shaders.
target_compile_definitions(meadows-render PRIVATE
    $<$<CONFIG:Debug>:MEADOWS_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/render/landscape/shaders">
)

meadows_set_warnings(meadows-render)
target_precompile_headers(meadows-render PRIVATE
        <algorithm> <cmath> <cstdio> <cstring> <functional> <memory>
        <optional> <string> <unordered_map> <vector> <glm/glm.hpp>
        <engine/core/Log.hpp> <engine/core/Jobs.hpp> <engine/rhi/Device.hpp>
        <engine/rhi/CommandBuffer.hpp> <engine/render/ShaderLibrary.hpp>)

# meadows-physics — the Jolt seam (horizontal pass H3). A separate lib so
# Jolt stays PRIVATE: consumers see only the phys:: facade (engine/physics/
# Physics.hpp, pimpl — §3.1). Headless: the sim side owns physics.
add_library(meadows-physics STATIC
    physics/Physics.cpp
)
target_link_libraries(meadows-physics
    PUBLIC meadows
    PRIVATE Jolt
)
meadows_set_warnings(meadows-physics)

# meadows-ui — the RmlUi seam (horizontal pass H4). RmlUi/FreeType stay
# PRIVATE; consumers see only ui::UiSystem (engine/ui/UiSystem.hpp).
add_library(meadows-ui STATIC
    ui/UiSystem.cpp
)
target_link_libraries(meadows-ui
    PUBLIC meadows-render # UiSystem renders through the RHI
    PRIVATE RmlUi::RmlUi
)
meadows_set_warnings(meadows-ui)

# meadows-audio — the miniaudio seam (horizontal pass H6). miniaudio stays
# PRIVATE; consumers see only audio::AudioSystem.
add_library(meadows-audio STATIC
    audio/Audio.cpp
)
target_link_libraries(meadows-audio
    PUBLIC meadows
    PRIVATE miniaudio
)
meadows_set_warnings(meadows-audio)

# meadows-ecs — the ECS layer (flecs). Kept a separate target so flecs stays
# confined to the runtime: meadows (base engine) and meadows-data both remain
# flecs-free. Components are plain reflected structs; flecs only appears in
# ecs/world/system TUs, never in component-data headers.
add_library(meadows-ecs STATIC
    ecs/World.cpp
)
target_link_libraries(meadows-ecs PUBLIC meadows flecs::flecs_static)

# flecs' component-registration template trips C4702 (unreachable code) under
# MSVC /W4; the SYSTEM include doesn't cover warnings raised while instantiating
# a template in our TUs. It is benign and internal to flecs — suppress it for
# every flecs consumer (PUBLIC), not in our own warning baseline.
target_compile_options(meadows-ecs PUBLIC $<$<CXX_COMPILER_ID:MSVC>:/wd4702>)

meadows_set_warnings(meadows-ecs)
