add_executable(meadows-tests
    Main.cpp
    AbilitySystemTest.cpp
    AfflictionsTest.cpp
    AiTest.cpp
    AnimTest.cpp
    AudioTest.cpp
    AssetsTest.cpp
    BarterTest.cpp
    CharacterTest.cpp
    BrainScriptTest.cpp
    BezierTest.cpp
    DetMathTest.cpp
    BiomeMapTest.cpp
    CellDeltaTest.cpp
    CellLoaderTest.cpp
    CellStreamerTest.cpp
    ChunkOcclusionTest.cpp
    ChunkStreamerTest.cpp
    CollisionTest.cpp
    CombatAiTest.cpp
    CombatTest.cpp
    CookedMeshTest.cpp
    CookedTextureTest.cpp
    ConcurrentQueueTest.cpp
    ConditionTest.cpp
    CookerTest.cpp
    ClimbingTest.cpp
    CsvImportTest.cpp
    CuesSchedulesTest.cpp
    DeathPersistenceTest.cpp
    DerivedStatsTest.cpp
    DialogueTest.cpp
    DrugsTest.cpp
    DungeonBakeTest.cpp
    DungeonBlockTest.cpp
    DungeonDensityTest.cpp
    DungeonKitTest.cpp
    DungeonMeshTest.cpp
    DungeonMetricsTest.cpp
    DungeonMissionTest.cpp
    DungeonNavTest.cpp
    DungeonRecordsTest.cpp
    DungeonSitesTest.cpp
    DungeonSpaceTest.cpp
    DungeonThemeTest.cpp
    EcsTest.cpp
    EditorLayoutsTest.cpp
    EditSessionTest.cpp
    EnergyExhaustionTest.cpp
    EquipmentStatsTest.cpp
    EventBusTest.cpp
    FactionsTest.cpp
    FollowerFormsTest.cpp
    FollowersTest.cpp
    UnconsciousTest.cpp
    DefeatTest.cpp
    PickpocketTest.cpp
    FormsTest.cpp
    FormIndexTest.cpp
    HeightFieldTest.cpp
    FinalizeTest.cpp
    FineErosionTest.cpp
    FluvialErosionTest.cpp
    FrameComposerTest.cpp
    SkyAmbientTest.cpp
    AtmosphereTest.cpp
    TemporalAaTest.cpp
    FrustumTest.cpp
    GameClockTest.cpp
    GameplayAbilityTest.cpp
    GameplayEffectsTest.cpp
    GameplayTagsTest.cpp
    GltfMeshTest.cpp
    GraphLayoutTest.cpp
    GuidTest.cpp
    HorizontalFormsTest.cpp
    HydrologyTest.cpp
    DiskCacheTest.cpp
    StoneMeshTest.cpp
    InjuriesTest.cpp
    InputActionsTest.cpp
    InputTest.cpp
    InventoryTest.cpp
    InventoryViewTest.cpp
    JobsTest.cpp
    KillZTest.cpp
    FloatersTest.cpp
    RiverGeometryTest.cpp
    WaterSolveTest.cpp
    FireFieldTest.cpp
    WaterSimTest.cpp
    WaterQueryTest.cpp
    AuthoringTest.cpp
    SpawnDiagnosticTest.cpp
    PoiPlanTest.cpp
    ZonePlanTest.cpp
    LevelEditorTest.cpp
    LocTextTest.cpp
    BuildingTest.cpp
    RockTest.cpp
    MapRasterTest.cpp
    PathFieldTest.cpp
    PathRoutingTest.cpp
    MapRecordsTest.cpp
    MapBakerTest.cpp
    TerrainCacheSweepTest.cpp
    MadeItemTest.cpp
    WorldIdentityTest.cpp
    MapLineTest.cpp
    TerrainGenTuningTest.cpp
    MasterNetworkTest.cpp
    MeleeStrikeTest.cpp
    MeleeSwingTest.cpp
    MovementTest.cpp
    OffensiveStatsTest.cpp
    PerceptionTest.cpp
    PhysicsTest.cpp
    PlayerActionTest.cpp
    WeaponCarryTest.cpp
    FirstPersonClipsTest.cpp
    PluginConfigTest.cpp
    PrefabChildSaveTest.cpp
    PrefabTest.cpp
    PluginLoaderTest.cpp
    QuestSaveTest.cpp
    SpellsTest.cpp
    SpiritJetsTest.cpp
    SpiritFireTest.cpp
    WindFieldTest.cpp
    SpiritWaterMeshTest.cpp
    TerrainBrushTest.cpp
    WaterReadingTest.cpp
    SpiritSourcesTest.cpp
    QuestTest.cpp
    ReflectTest.cpp
    ResolverTest.cpp
    ResonanceDecayTest.cpp
    ResultTest.cpp
    ResonanceTest.cpp
    RestTest.cpp
    RidingTest.cpp
    RngTest.cpp
    SaveAsyncTest.cpp
    SaveCoverageTest.cpp
    SaveFormsTest.cpp
    SaveStateTest.cpp
    SceneStackTest.cpp
    SceneSubmitTest.cpp
    SkillsTest.cpp
    SoundResolverTest.cpp
    ScreenStackTest.cpp
    ShadowCullTest.cpp
    ScriptTest.cpp
    SpatialIndexTest.cpp
    SpawnerTest.cpp
    StatsTuningTest.cpp
    StatusBuildupTest.cpp
    SurvivalTest.cpp
    SynthesisTest.cpp
    ValidateTest.cpp
    TerrainCollisionTest.cpp
    TerrainNavigatorTest.cpp
    TerrainGenTest.cpp
    TerrainNoiseTest.cpp
    TerrainPatchesTest.cpp
    TerrainRegionsTest.cpp
    TileBakeTest.cpp
    WaterBodiesTest.cpp
    TreeGrowthTest.cpp
    TriggerSystemTest.cpp
    TypedDamageTest.cpp
    VegetationCollisionTest.cpp
    VegetationScatterTest.cpp
    WaterGeometryTest.cpp
    WaterSimControlTest.cpp
    GrassScatterTest.cpp
    FrameLanesTest.cpp
    VertexAoTest.cpp
    WeaponMeshesTest.cpp
    WorldLayerTest.cpp
    WorldModelTest.cpp
)
target_link_libraries(meadows-tests PRIVATE meadows meadows-data meadows-ecs
                      meadows-world meadows-runtime meadows-gameplay
                      meadows-script meadows-narrative meadows-physics
                      meadows-audio doctest::doctest)
meadows_set_warnings(meadows-tests)
target_precompile_headers(meadows-tests PRIVATE
        <algorithm> <cmath> <cstdio> <cstring> <functional> <memory>
        <optional> <string> <unordered_map> <vector> <glm/glm.hpp>
        <filesystem> <doctest/doctest.h>
        <engine/core/Log.hpp> <engine/ecs/World.hpp>
        <data/plugins/PluginLoader.hpp> <data/plugins/Resolver.hpp>
        <data/forms/FormDatabase.hpp> <data/forms/FormTypeRegistry.hpp>
        <data/forms/CoreForms.hpp> <gameplay/ability/AbilitySystem.hpp>
        <gameplay/ability/GameplayEffects.hpp>
        <world/scene/Components.hpp> <world/worldspace/WorldForms.hpp>)
# Main.cpp defines DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN before the include.
set_source_files_properties(Main.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
add_test(NAME meadows COMMAND meadows-tests)
# The suite in two speeds (docs/TESTS.md): "fast" = everything
# but the "slow" doctest suite (bakes and sims, minutes in Debug), the
# per-brick run; "slow" = those alone. `meadows` stays the whole thing.
add_test(NAME meadows-fast COMMAND meadows-tests -tse=slow)
add_test(NAME meadows-slow COMMAND meadows-tests -ts=slow)

# The §2.10 link lock (audit U9-3): links the ENTIRE sim (whole-archive)
# WITHOUT meadows-render — any sim object referencing a render/rhi/GL symbol
# breaks this build. Building it (part of ALL) is the test; running it boots
# a token renderer-free slice.
add_executable(meadows-simlink SimLinkProof.cpp)
target_link_libraries(meadows-simlink PRIVATE
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,meadows-data,meadows-ecs,meadows-gameplay,meadows-world,meadows-script,meadows-narrative>"
)
meadows_set_warnings(meadows-simlink)
add_test(NAME simlink COMMAND meadows-simlink)

# The layer audit as a test (docs/ARCHITECTURE.md §1): the include
# graph between modules must show no upward edge and no cycle beyond the
# tolerated baseline. A new one fails the suite; a resolved one is removed
# from the baseline (a stale line fails too). Skipped without a Python 3.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME layers_audit
             COMMAND Python3::Interpreter
                     ${PROJECT_SOURCE_DIR}/tools/scripts/layers_audit.py
                     --root ${PROJECT_SOURCE_DIR}
                     --baseline ${PROJECT_SOURCE_DIR}/tools/scripts/layers_baseline.txt)
    # The determinism audit as a test (docs/DETERMINISM.md): no construct
    # whose result depends on the compiler or its library in the code a
    # generated world is made of.
    add_test(NAME determinism_audit
             COMMAND Python3::Interpreter
                     ${PROJECT_SOURCE_DIR}/tools/scripts/determinism_audit.py
                     --root ${PROJECT_SOURCE_DIR}
                     --baseline ${PROJECT_SOURCE_DIR}/tools/scripts/determinism_baseline.txt)
endif()
