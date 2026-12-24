# meadows-world — the world layer: world data model (worldspace/cell/reference
# Forms), scene representation and the reference→entity spawner. Depends on the
# data model and (from brick b onward) the ECS. Never pulls in rhi/render (§4);
# the ECS↔rhi seam lives above, in the game/runtime layer.
add_library(meadows-world STATIC
    worldspace/WorldForms.cpp
    worldspace/FormCategory.cpp
    worldspace/WorldModel.cpp
    building/BuildingRecords.cpp
    building/BuildingTypes.cpp
    building/VillagePlan.cpp
    rock/RockTypes.cpp
    dungeon/DungeonRecords.cpp
    dungeon/DungeonTheme.cpp
    dungeon/DungeonMapSites.cpp
    scene/AnimBridge.cpp
    scene/CharacterBridge.cpp
    scene/Components.cpp
    scene/Spawner.cpp
    scene/Movement.cpp
    scene/Collision.cpp
    scene/KillZ.cpp
    scene/Floaters.cpp
    scene/TriggerSystem.cpp
    scene/SpatialIndex.cpp
    ai/Pathfinding.cpp
    ai/Perception.cpp
    ai/GridNavigator.cpp
    ai/InteriorNavigator.cpp
    ai/TerrainNavigator.cpp
    streaming/CellLoader.cpp
    streaming/CellStreamer.cpp
    terrain/BiomeMapBuilder.cpp
    terrain/GrassFloraBuilder.cpp
    terrain/TreeFloraBuilder.cpp
    spirit/SpiritRules.cpp
    spirit/SpiritJets.cpp
    spirit/SpiritFire.cpp
    spirit/Spells.cpp
    spirit/SpiritWaterMesh.cpp
    spirit/WaterReading.cpp
    spirit/SpiritSources.cpp
    terrain/MapRecords.cpp
    terrain/TerrainBrush.cpp
    terrain/TerrainPatches.cpp
    terrain/TerrainRegions.cpp
    terrain/WaterBodiesBuilder.cpp
)

# meadows-gameplay: the Actor spawner wires the mandatory GAS components (§2.7).
target_link_libraries(meadows-world PUBLIC meadows-data meadows-ecs meadows-gameplay)

meadows_set_warnings(meadows-world)
target_precompile_headers(meadows-world PRIVATE
        <algorithm> <cmath> <cstdio> <cstring> <functional> <memory>
        <optional> <string> <unordered_map> <vector> <glm/glm.hpp>
        <engine/core/Log.hpp> <engine/ecs/World.hpp>
        <data/forms/FormQuery.hpp> <world/worldspace/WorldForms.hpp>
        <world/scene/Components.hpp>)
