// LandscapeScene — the 3D demo scene, kept as a THIN ORCHESTRATOR: every
// subsystem lives in its own controller (game/scenes/*), the scene owns
// them, wires them through make*Context() adapters and sequences the frame.
// Monolith audit + decomposition map: docs/ARCHITECTURE.md §9.
//
// Table of contents (file order — grep the method name):
//   1. Lifecycle   onEnter -> bootstrapData / createRenderResources /
//                  setupGameplay / setupWorldAndStreaming /
//                  spawnInitialWorld ; onExit
//   2. Frame       update (input, sim tick, streaming, controllers),
//                  updateNpcs ; render (delegates to render::WorldRenderer)
//   3. Modes       enterPlayMode / exitPlayMode / restoreMode (the ONE
//                  mode transition — every mode side effect lives there)
//   4. Contexts    make*Context() — one adapter per controller: Sculpt,
//                  Editor, Interaction, Ride, Hud, Save, UiRouter,
//                  Options, Map, Quest, Player, Npc, Follower, Streaming,
//                  Sandbox, Warmup, Spirit
//   5. Game UI     createGameUi / updateGameUi / syncScreens /
//                  applyLanguage (RmlUi screens; HUD models in GameHud)
//   6. World glue  finalizeActorSpawn / refreshNpcs / performTravel
//   7. Console     createConsole (dev commands; panel = ui/ConsolePanel)
//   8. Dev panels  drawUi / drawSkyUi / drawGameplayUi (ImGui)

#include "game/scenes/LandscapeScene.hpp"
#include "game/TerrainGenTuning.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <unordered_set>
#include <chrono> // Save/load timing baselines
#include <cmath>
#include <filesystem>
#include <fstream> // saveRenderTuning writes the overlay plugin
#include <sstream>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <imgui.h>
#include <ImGuizmo.h>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/DungeonForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "data/plugins/TomlWriter.hpp" // saveRenderTuning
#include "game/AllForms.hpp"
#include "game/Barter.hpp"
#include "game/MapBaker.hpp"
#include "world/building/BuildingRecords.hpp"
#include "world/scene/MapBounds.hpp"
#include "game/RendererAssets.hpp"
#include "game/SceneStack.hpp"        // Edit mode pushes overlays (host())
#include "game/scenes/EditorScene.hpp" // the Game DB overlay
#include "game/scenes/RenderTuningIo.hpp"
#include "game/scenes/RockCreationScene.hpp"
#include "game/scenes/TreeCreationScene.hpp"
#include "game/ui/ConsolePanel.hpp"
#include "game/ui/CharacterStatsPanel.hpp"
#include "game/ui/RenderTuningPanels.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "engine/dungeon/DungeonBake.hpp"
#include "game/scenes/Pickpocket.hpp"
#include "world/ai/Perception.hpp" // fugitive re-aggro on exit
#include "world/dungeon/DungeonRecords.hpp"
#include "engine/assets/GltfMesh.hpp"
#include "engine/assets/Image.hpp"
#include "engine/assets/MeshSimplify.hpp"
#include "engine/Engine.hpp"
#include "engine/FrameContext.hpp"
#include "engine/core/Clock.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/platform/Input.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/platform/Window.hpp"
#include "engine/terrain/WindField.hpp"
#include "world/spirit/SpiritFire.hpp"
#include "data/forms/AnimForms.hpp"
#include "data/forms/CoreForms.hpp"
#include "data/forms/UiForms.hpp"
#include "engine/rhi/Device.hpp"
#include "gameplay/save/SaveState.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayAbility.hpp"
#include "gameplay/actors/ActorKit.hpp"  // lifeStateOf
#include "gameplay/combat/MeleeSwing.hpp" // the viewmodel swing arc
#include "gameplay/cue/GameplayCues.hpp"  // toEmitterParams (fx cmd)
#include "gameplay/actors/ActorKit.hpp"
#include "gameplay/actors/ActorState.hpp"
#include "gameplay/actors/CharacterForms.hpp"
#include "gameplay/actors/CharacterTick.hpp"
#include "gameplay/actors/FollowerForms.hpp" // spawn-time class curves
#include "gameplay/actors/FollowerParty.hpp"       // FollowerStance
#include "gameplay/actors/FollowerProgression.hpp" // applyFollowerClass, syncClassPerks
#include "gameplay/interaction/FurnitureForms.hpp"
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/inventory/MadeItem.hpp"
#include "gameplay/stats/CharacterStats.hpp"
#include "gameplay/stats/Damage.hpp"
#include "gameplay/stats/EquipmentStats.hpp"
#include "gameplay/stats/Rest.hpp"
#include "gameplay/stats/Skills.hpp" // skills-by-use wiring
#include "game/WeaponMeshes.hpp" // the procedural sword
#include "script/Vm.hpp"
#include "world/scene/AnimBridge.hpp"
#include "world/scene/Floaters.hpp"
#include "world/scene/KillZ.hpp"
#include "world/scene/Spawner.hpp"
#include "world/scene/TriggerSystem.hpp"
#include "engine/terrain/SandboxTerrain.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "world/terrain/BiomeMapBuilder.hpp"
#include "world/terrain/GrassFloraBuilder.hpp"
#include "world/terrain/TreeFloraBuilder.hpp"
#include "world/terrain/TerrainPatches.hpp"
#include "world/terrain/MapRecords.hpp"
#include "world/terrain/TerrainRegions.hpp"

namespace game {

// (The stat->world movement constants live in PlayerController; the tonemap
// constant and the oblique-projection helper in render::WorldRenderer.)

void LandscapeScene::onEnter() {
    // The load-side measurement baseline — a load IS a scene
    // reload (F9 = onExit + onEnter), so its total is timed here;
    // bootstrapData logs the parse and resolve slices.
    const auto enterStart = std::chrono::steady_clock::now();
    rhi::Device& device = engine->getDevice();
    if (!bootLoadSlot.empty()) {
        saveController.queueLoad(bootLoadSlot);
    }
    bootstrapData();
    if (!bootLoadSlot.empty()) {
        // The hidden round-trip save dies once beginLoad consumed it.
        std::error_code removeErr;
        std::filesystem::remove(savePath(bootLoadSlot), removeErr);
        bootLoadSlot.clear();
    }
    // One line per load step (docs/archive/chantiers/CPU-PERF.md): where a slow load
    // goes, Debug or Release alike.
    auto stepStart = std::chrono::steady_clock::now();
    const auto step = [&](const char* name) {
        const auto now = std::chrono::steady_clock::now();
        LOG_INFO("Load: {} {:.1f} ms", name,
                 std::chrono::duration<f64, std::milli> { now - stepStart }
                     .count());
        stepStart = now;
    };
    createRenderResources(device);
    step("render resources");
    setupGameplay();
    step("gameplay");
    setupWorldAndStreaming();
    step("world and streaming");
    spawnInitialWorld(device);
    step("initial world");
    LOG_INFO("Load: scene rebuild {:.1f} ms total",
             std::chrono::duration<f64, std::milli> {
                 std::chrono::steady_clock::now() - enterStart }
                 .count());
}

// The plugin config with the language gate applied — every
// text-<code>.toml pack (English is the BASE, never a pack) is enabled
// exactly when <code> is settings.language. Shared by bootstrapData and
// the options screen's live language switch.
data::PluginConfig LandscapeScene::loadGatedPluginConfig(
    const std::filesystem::path& dataDir) const {
    data::PluginConfig pluginConfig;
    if (const auto loaded =
            data::loadPluginConfigFile(dataDir / "plugins.toml")) {
        pluginConfig = *loaded;
    } else {
        LOG_WARN("data/plugins.toml missing — defaulting to data/base/*.toml");
        pluginConfig = data::defaultConfigFromDirectory(dataDir / "base");
        for (auto& entry : pluginConfig.entries) {
            entry.file = "base/" + entry.file;
        }
    }
    for (auto& entry : pluginConfig.entries) {
        if (const auto code = languagePackCode(entry.file)) {
            entry.enabled = (*code == settings.language);
        }
    }
    return pluginConfig;
}

bool LandscapeScene::chooseWorld() {
    bool generated = tuning.sandboxTerrain;
    if (const char* seed = std::getenv("MEADOWS_SEED"); seed && *seed) {
        tuning.terrainSeed =
            worldSeedFromText(seed).value_or(tuning.terrainSeed);
    }
    if (saveController.loadedFromSave()) {
        newGame.reset();
        data::forEach<gameplay::WorldStateForm>(
            forms, [&](const gameplay::WorldStateForm& saved) {
                generated = saved.sandboxMap;
                if (const auto world = recordedWorld(saved)) {
                    tuning.terrainSeed = world->seed;
                }
            });
    } else if (newGame) {
        tuning.terrainSeed = newGame->seed;
        generated = true;
        newGamePending = true;
        newLook = std::move(newGame->look);
        if (newGame->skipCreator) {
            newGamePending = false;
            bootPlayPending = true;
            bootMode = BootMode::Sandbox;
        }
        newGame.reset();
    }
    return generated;
}

void LandscapeScene::bootstrapData() {
    // Machine preferences FIRST (settings.toml beside saves/) —
    // bindings land in the ActionMap, the deadzone feeds the input layer,
    // and settings.language gates the language-pack plugins below.
    // Reload on every enter is harmless: the file is the source of truth.
    loadSettings(settingsPath(), settings, actionMap);
    engine->getInput().setStickDeadzone(settings.stickDeadzone);
    // Load the moddable data (§5) through the plugin stack:
    // data/plugins.toml declares the load order, the resolver layers every
    // plugin's fields last-writer-wins. One registration site for all
    // families (AllForms) — UI/quest/dialogue records now resolve here too.
    game::registerAllFormTypes(formTypes);
    const auto dataDir = platform::executableDir() / "data";
    const data::PluginConfig pluginConfig = loadGatedPluginConfig(dataDir);
    // Load-side timings —
    // the TOML parse of the whole stack, then the §5 resolve.
    const auto parseStart = std::chrono::steady_clock::now();
    pluginStack = data::loadPluginStack(dataDir, pluginConfig, formTypes);
    LOG_INFO("Load: plugin stack parsed in {:.1f} ms ({} plugins)",
             std::chrono::duration<f64, std::milli> {
                 std::chrono::steady_clock::now() - parseStart }
                 .count(),
             pluginStack.plugins.size());
    for (const str& error : pluginStack.errors) {
        LOG_WARN("plugin stack: {}", error);
    }
    forms = data::FormDatabase {};   // fresh on re-enter
    assetDb = assets::AssetDatabase {};
    // A loading game resolves its save file as the LAST
    // layer — one more plugin, the §5 invariant in action (SaveController
    // owns the queued slot + the loadedFromSave flag).
    std::optional<data::Plugin> savePlugin =
        saveController.beginLoad(formTypes);
    vector<const data::Plugin*> loadOrder = data::pointersOf(pluginStack);
    if (savePlugin) {
        loadOrder.push_back(&*savePlugin);
    }
    const auto resolveStart = std::chrono::steady_clock::now();
    data::resolve(loadOrder, formTypes, forms);
    LOG_INFO("Load: resolve {:.1f} ms ({} forms)",
             std::chrono::duration<f64, std::milli> {
                 std::chrono::steady_clock::now() - resolveStart }
                 .count(),
             forms.count());
    for (const data::Plugin& plugin : pluginStack.plugins) {
        for (const data::AssetEntry& entry : plugin.assets) {
            assetDb.add(entry.id, plugin.baseDir, entry.path);
        }
    }
    LOG_INFO("Plugin stack: {} plugins, {} forms",
             pluginStack.plugins.size(), forms.count());
    tuning = resolveLandscapeTuning(forms);
    genTuning = data::resolveTerrainGenTuning(forms);
    const bool generatedWorld = chooseWorld();
    worldPlayed = false;
    weather.init(forms);
    texts.build(forms); // LocStringForm index (key -> text)
    LOG_INFO("Loc: {} strings, language '{}' (packs gated in plugins.toml)",
             texts.size(), settings.language);
    LOG_INFO("Landscape tuning: seed={} seaLevel={} fogDensity={} "
             "coverage={} | {} weather states",
             tuning.terrainSeed, tuning.seaLevel, tuning.fogDensity,
             tuning.cloudCoverage, weather.states().size());

    // The authored-terrain overlay rides inside TerrainParams — every
    // consumer (chunk workers, scatter, collision, snaps) is patched at
    // once. Retire the previous overlay instead of freeing it (workers).
    heightPatches = world::buildHeightPatches(forms, assetDb);
    // The save's own terrain records: a re-save must carry them again.
    spellTouchedChunks.clear();
    data::forEach<world::TerrainPatchForm>(
        forms, [&](const world::TerrainPatchForm& form) {
            if (world::isSaveTerrainAsset(form.asset)) {
                spellTouchedChunks.insert(
                    render::HeightPatches::keyOf(form.chunkX, form.chunkZ));
            }
        });
    if (!heightPatches->chunks.empty()) {
        LOG_INFO("{} authored terrain patch(es)",
                 heightPatches->chunks.size());
    }
    terrainBase = world::buildTerrainBase(forms, assetDb);
    if (!terrainBase->regions.empty()) {
        LOG_INFO("Terrain: {} baked region(s)", terrainBase->regions.size());
    }
    sandboxWorld.publishWaterBodies(makeSandboxContext());
    terrainParams.biomes = world::buildBiomeSet(forms, assetDb);
    renderer.grassScatterTuning().flora = world::buildGrassFlora(forms);
    activeSnowLine = tuning.snowLine;
    // Boot clocks (docs/archive/chantiers/CPU-PERF.md): the steps of the data bootstrap
    // that touch the terrain and the renderer.
    auto bootStep = std::chrono::steady_clock::now();
    const auto bootLap = [&](const char* name) {
        const auto now = std::chrono::steady_clock::now();
        LOG_INFO("Load: bootstrap {} {:.1f} ms", name,
                 std::chrono::duration<f64, std::milli> { now - bootStep }
                     .count());
        bootStep = now;
    };
    // Applied from scratch at every enter: the streamer of the world left
    // behind published into layers that no longer exist, and it may be
    // another seed's.
    if (sandboxActive) {
        setSandboxMode(false);
    }
    setSandboxMode(generatedWorld);
    bootLap("sandbox mode");

    // Terrain shape + startup values for every live-adjustable knob: the
    // renderer's half (terrain/exposure/ssao/grade) through applyTuning,
    // the atmosphere half here (the weather crossfade owns `atmos`).
    RenderTuningIo::applyTuning(renderer, terrainParams, tuning,
                                heightPatches, terrainBase, activeSnowLine);
    bootLap("render tuning");
    // The species (trees.toml) share the slots of their habit; the climate
    // decides which stands where (TerrainParams::treeFlora).
    {
        using Veg = render::VegetationSystem;
        Veg& vegetation = renderer.vegetationSystem();
        const world::TreeCast cast = world::buildTreeCast(
            forms, Veg::kBroadleafVariants,
            Veg::kTreeVariants - Veg::kBroadleafVariants, Veg::kBushVariants);
        const auto plant = [](const world::TreeSlot& slot,
                              std::optional<Veg::TreeSpecies>& into) {
            if (slot.species) {
                into = Veg::TreeSpecies { .grown = slot.species,
                                          .leafSlot = slot.leafSlot };
            }
        };
        for (u32 i = 0; i < Veg::kTreeVariants; ++i) {
            plant(cast.trees[i], vegetation.treeSpecies[i]);
            if (const auto* species = vegetation.grownAt(i)) {
                vegetation.variantBark[i] = static_cast<u8>(species->bark);
            }
        }
        for (u32 i = 0; i < Veg::kBushVariants; ++i) {
            plant(cast.shrubs[i], vegetation.bushSpecies[i]);
        }
        terrainParams.treeFlora = cast.flora;
    }
    bootLap("tree species");
    wireRockTypes(renderer, forms);
    applyRockLook(renderer, forms);
    RenderTuningIo::applyRcTuning(renderer, data::resolveRcTuning(forms));
    bootLap("rc tuning");
    RenderTuningIo::applyAtmosphere(atmos, tuning);
}

// Scanned-prop overrides (docs/PAYSAGE.md §1.7 palier 1): CC0 scans fill
// the forest-debris slots and, for the generated-rock A/B (`rocks`), the
// rock and pebble slots. Decimated to clutter budgets (the sources are
// 40-100k tris) and footprint-normalized.
void LandscapeScene::loadPropScans(rhi::Device& device, bool rocks) {
    struct ScanOverride {
        const char* guid;
        u32 variant;
        u32 targetTris;
        f32 size; // largest extent after normalization (m)
        bool rock; // a rock or pebble slot (the generated-rock A/B)
    };
    const ScanOverride kScans[] = {
        { "4f018fc5-80ee-4601-a74d-d1bff315ee76",
          render::VegetationSystem::kFirstRock + 0, 700, 1.1f, true },
        { "65de4305-9eda-48ba-a87c-57aff4606164",
          render::VegetationSystem::kFirstRock + 1, 900, 1.3f, true },
        { "8777c167-0930-4bbc-8820-a35b49229beb",
          render::VegetationSystem::kFirstRock + 2, 900, 1.5f, true },
        { "e6ed977e-44d4-48d6-ae11-97fd1024b363",
          render::VegetationSystem::kFirstRock + 3, 900, 1.2f, true },
        { "179b7c4b-708b-4ce0-ba8b-2d9fad6d9e1b",
          render::VegetationSystem::kFirstDebris + 0, 900, 0.9f, false },
        { "52f8af61-88f5-4c3d-accf-aca86850f787",
          render::VegetationSystem::kFirstDebris + 1, 1200, 2.2f, false },
        // Pebble slots: the SAME scans decimated to ~60 tris as their
        // MAIN mesh — centimeter clutter never draws a hero scan.
        { "4f018fc5-80ee-4601-a74d-d1bff315ee76",
          render::VegetationSystem::kFirstPebble + 0, 60, 1.1f, true },
        { "65de4305-9eda-48ba-a87c-57aff4606164",
          render::VegetationSystem::kFirstPebble + 1, 60, 1.3f, true },
        { "8777c167-0930-4bbc-8820-a35b49229beb",
          render::VegetationSystem::kFirstPebble + 2, 60, 1.5f, true },
        { "e6ed977e-44d4-48d6-ae11-97fd1024b363",
          render::VegetationSystem::kFirstPebble + 3, 60, 1.2f, true },
    };
    // The files are resolved here, then read, decoded and decimated side
    // by side (no GPU call, nothing shared), and handed to the renderer
    // in the table's order.
    struct Prepared {
        const ScanOverride* scan { nullptr };
        std::filesystem::path path;
        std::optional<render::MeshData> mesh;
        render::MeshData low;
        render::MeshData ultra;
        std::optional<assets::Image> image;
        std::optional<assets::Image> normal;
    };
    vector<Prepared> prepared;
    for (const ScanOverride& scan : kScans) {
        if (scan.rock != rocks) {
            continue;
        }
        const auto guid = core::Guid::fromString(scan.guid);
        const auto path = guid ? assetDb.resolve(*guid) : std::nullopt;
        if (!path) {
            continue;
        }
        prepared.push_back({ .scan = &scan, .path = *path });
    }
    core::parallelRows(static_cast<u32>(prepared.size()), [&](u32 index) {
        Prepared& item = prepared[index];
        const ScanOverride& scan = *item.scan;
        const std::filesystem::path& path = item.path;
        auto& mesh = item.mesh;
        mesh = assets::loadGltfMesh(path);
        if (!mesh) {
            return;
        }
        assets::simplifyMesh(*mesh, scan.targetTris);
        assets::normalizeMesh(*mesh, scan.size);
        // Textured rigid props: the scatter flags their instances
        // (negative fade + negative sway phase), so the uv keeps its
        // REAL photogrammetry texture coordinates and the diffuse
        // binds below. White base — the texture carries the color,
        // the AO bake darkens creases on top.
        for (render::MeshVertex& v : mesh->vertices) {
            v.color = { 1.0f, 1.0f, 1.0f };
        }
        // Decimated twins: far draws and shadow casters use these —
        // without them a 700+ tri scan casts full-detail into every
        // cascade (pebbles share the rock slots by the hundreds).
        item.low = *mesh;
        assets::simplifyMesh(item.low, 150);
        item.ultra = *mesh;
        assets::simplifyMesh(item.ultra, 40);
        const auto texPath = path.parent_path() / "textures" /
                             (path.stem().string() + "_diff_1k.jpg");
        const auto norPath = path.parent_path() / "textures" /
                             (path.stem().string() + "_nor_gl_1k.jpg");
        const auto dispPath = path.parent_path() / "textures" /
                              (path.stem().string() + "_disp_1k.jpg");
        item.image = assets::loadImageFile(texPath);
        if (item.image) {
            item.normal = assets::loadImageFile(norPath);
            // Displacement into the normal's alpha (mean-centered,
            // see packDispIntoNormalAlpha) — the SSDM relief of the
            // prop; scans without a disp map keep alpha 255 (the
            // shader's "no height" guard).
            if (item.normal && std::filesystem::exists(dispPath)) {
                if (const auto disp = assets::loadImageFile(dispPath)) {
                    game::packDispIntoNormalAlpha(*item.normal, *disp);
                }
            }
        }
    }, 1);
    for (Prepared& item : prepared) {
        if (!item.mesh) {
            continue;
        }
        renderer.overrideVegetationMesh(device, item.scan->variant,
                                        std::move(*item.mesh),
                                        std::move(item.low),
                                        std::move(item.ultra));
        if (item.image) {
            auto& normal = item.normal;
            renderer.overrideVegetationAlbedo(
                device, item.scan->variant, item.image->width,
                item.image->height, std::move(item.image->pixels),
                normal ? normal->width : 0u, normal ? normal->height : 0u,
                normal ? std::move(normal->pixels) : vector<u8> {});
        }
    }
}

// The rock and pebble slots follow VegetationSystem::scannedRocks: the
// scans as mesh overrides, or the generated rocks back. The instances
// carry the textured flag, so every chunk scatters again.
void LandscapeScene::applyRockSource(rhi::Device& device) {
    using Veg = render::VegetationSystem;
    Veg& vegetation = renderer.vegetationSystem();
    rockScansShown = vegetation.scannedRocks;
    if (rockScansShown) {
        loadPropScans(device, true);
    } else {
        for (const Veg::PropFamily family :
             { Veg::PropFamily::Rock, Veg::PropFamily::Pebble }) {
            const auto& traits = Veg::familyTraits(family);
            for (u32 v = traits.first; v < traits.end(); ++v) {
                vegetation.clearVariantOverride(v);
            }
        }
    }
    vegetation.regenerate(device, terrainParams.seed);
}

void LandscapeScene::createRenderResources(rhi::Device& device) {
    // The real mesh path. Plugin ReferenceForms spawn into a small ECS
    // world through the Spawner (§2.7 — MeshRender wired by reflection from
    // the base form's model/material); extractMeshes fills the snapshot;
    // the residency caches resolve guids at draw time (§7). The caches are
    // SCENE-owned (editor and streaming share them); everything else GPU
    // belongs to the renderer.
    materialTextures = std::make_unique<render::TextureCache>(
        device, assetDb, engine->getJobSystem(),
        render::TextureCache::UploadDesc {
            .format = rhi::TextureFormat::SRGBA8,
            .filter = rhi::FilterMode::Linear });
    meshCache = std::make_unique<render::MeshCache>(device, assetDb,
                                                    engine->getJobSystem());
    // The procedural weapons — the sword is the default
    // (WeaponForms without a `model` fall back to it); the club is what
    // BanditClub's `model` points at in data.
    meshCache->injectProcedural(swordMeshGuid(), makeSwordMesh(kSwordBladeLength));
    meshCache->injectProcedural(clubMeshGuid(), makeClubMesh(0.8f));
    for (u32 step = 0; step <= kBowSteps; ++step) {
        meshCache->injectProcedural(
            bowMeshGuid(step),
            makeBowMesh(kBowLength, static_cast<f32>(step) /
                                        static_cast<f32>(kBowSteps)));
    }
    meshCache->injectProcedural(arrowMeshGuid(), makeArrowMesh(kArrowLength));
    // The pony — the "Poney" FurnitureForm's `model` points here.
    meshCache->injectProcedural(horseMeshGuid(), makeHorseMesh(1.2f));
    // The house furniture — what building-kit.toml's models point at.
    for (u32 k = 0; k < static_cast<u32>(building::FurnitureKind::Count);
         ++k) {
        const auto kind = static_cast<building::FurnitureKind>(k);
        meshCache->injectProcedural(building::furnitureMeshGuid(kind),
                                    building::furnitureMesh(kind));
    }
    // Cooked terrain material arrays: resolve the tuning form's asset guids
    // to file paths here (the renderer never sees a Form nor the VFS —
    // RendererAssets, shared with TreeCreationScene).
    render::RendererConfig config;
    applyCookedTerrainPaths(config, forms, assetDb);
    // One line per slow step (docs/archive/chantiers/CPU-PERF.md).
    core::TimePoint stepStart = core::clockNow();
    const auto step = [&](const char* name) {
        LOG_INFO("Load: resources {} {:.1f} ms", name,
                 core::secondsSince(stepStart) * 1000.0);
        stepStart = core::clockNow();
    };
    renderer.create(device, engine->getJobSystem(), config, terrainParams);
    step("renderer");
    // Scanned props: the forest debris always, the rocks only for the
    // A/B against the generated ones.
    loadPropScans(device, false);
    rockScansShown = renderer.vegetationSystem().scannedRocks;
    if (rockScansShown) {
        loadPropScans(device, true);
    }

    // Textured plant accents (docs/PAYSAGE.md §1.7 palier 2). Unlike the
    // scans, the uv stays REAL texture coordinates (the negative fade
    // lane tells the shaders); the diffuse PNG (alpha = cutout where the
    // asset has one) binds per variant.
    {
        struct PlantOverride {
            const char* guid;
            u32 variant;
            u32 targetTris;
            bool doubleSided; // duplicate flipped faces (leaf sheets)
            // Readability exaggeration over the AUTHORED real-world size
            // (the Skyrim understory convention, ~1.5-2x): a true 0.43 m
            // fern drowns under the blade meadow.
            f32 scaleMul;
        };
        const PlantOverride kPlants[] = {
            { "a28b58a1-e436-4f9a-8fc2-b248c0c228ad",
              render::VegetationSystem::kFirstPlant + 0, 2500, true,
              1.3f }, // tall grass clump (0.34 m authored)
            { "85b644a7-f52e-4e33-a856-e72463c403fa",
              render::VegetationSystem::kFirstPlant + 1, 2400, true,
              2.0f }, // fern (0.43 m authored -> ~0.85 m, full detail)
            { "0e611ef4-69d1-40b5-b7c8-6b7884027caa",
              render::VegetationSystem::kFirstPlant + 2, 2500, true,
              1.5f }, // dandelion (0.17 m authored)
            { "292b350b-99e7-482b-b9f6-0e993a69dc91",
              render::VegetationSystem::kFirstPlant + 3, 2500, true,
              1.8f }, // ground shrub (0.22 m authored)
        };
        // Resolved here, read and decimated side by side, handed to the
        // renderer in the table's order (see loadPropScans).
        struct Prepared {
            const PlantOverride* plant { nullptr };
            std::filesystem::path path;
            std::optional<render::MeshData> mesh;
            render::MeshData low;
            render::MeshData ultra;
            render::MeshData mass;
            std::optional<assets::Image> image;
            std::optional<assets::Image> normal;
        };
        vector<Prepared> prepared;
        for (const PlantOverride& plant : kPlants) {
            const auto guid = core::Guid::fromString(plant.guid);
            const auto path = guid ? assetDb.resolve(*guid) : std::nullopt;
            if (!path) {
                continue;
            }
            prepared.push_back({ .plant = &plant, .path = *path });
        }
        core::parallelRows(static_cast<u32>(prepared.size()), [&](u32 index) {
            Prepared& item = prepared[index];
            const PlantOverride& plant = *item.plant;
            const std::filesystem::path& path = item.path;
            // These library files lay several plant variations out in a
            // ROW (5+ m wide) — flattening then normalizing the whole
            // lineup shrank each plant to centimeters. Load per node,
            // keep the most detailed plant, and PRESERVE its authored
            // real-world size (groundMesh centers without rescaling).
            auto parts = assets::loadGltfMeshParts(path);
            if (parts.empty()) {
                return;
            }
            size_t best = 0;
            for (size_t p = 1; p < parts.size(); ++p) {
                if (parts[p].indices.size() >
                    parts[best].indices.size()) {
                    best = p;
                }
            }
            auto& mesh = item.mesh;
            mesh = std::make_optional(std::move(parts[best]));
            assets::simplifyMesh(*mesh, plant.targetTris);
            assets::groundMesh(*mesh);
            for (render::MeshVertex& v : mesh->vertices) {
                v.position *= plant.scaleMul;
            }
            // The loader baked the material color into the vertices —
            // the texture carries it here. White base; the AO bake at
            // regenerate darkens creases on top.
            for (render::MeshVertex& v : mesh->vertices) {
                v.color = { 1.0f, 1.0f, 1.0f };
            }
            // Leaf sheets are single-sided geometry under a
            // back-face-culling pipeline: append the flipped faces
            // (reversed winding, negated normals). Applied per LOD level
            // AFTER its decimation (doubling first would feed meshopt
            // coincident duplicate surfaces).
            const auto doubleSide = [](render::MeshData& m) {
                const u32 baseVerts =
                    static_cast<u32>(m.vertices.size());
                const size_t baseIndices = m.indices.size();
                m.vertices.reserve(baseVerts * 2);
                for (u32 v = 0; v < baseVerts; ++v) {
                    render::MeshVertex flipped = m.vertices[v];
                    flipped.normal = -flipped.normal;
                    m.vertices.push_back(flipped);
                }
                m.indices.reserve(baseIndices * 2);
                for (size_t i = 0; i < baseIndices; i += 3) {
                    m.indices.push_back(baseVerts + m.indices[i + 2]);
                    m.indices.push_back(baseVerts + m.indices[i + 1]);
                    m.indices.push_back(baseVerts + m.indices[i]);
                }
            };
            // Twins from the single-sided base: low/ultra feed the
            // distance levels (heroes draw full detail in the camera
            // chunk only), the ~200-tri clone feeds the MASS tier slot.
            item.low = *mesh;
            assets::simplifyMesh(item.low, 600);
            item.ultra = *mesh;
            assets::simplifyMesh(item.ultra, 150);
            item.mass = *mesh;
            assets::simplifyMesh(item.mass, 220);
            if (plant.doubleSided) {
                doubleSide(*mesh);
                doubleSide(item.low);
                doubleSide(item.ultra);
                doubleSide(item.mass);
            }
            // Diffuse PNG + normal map next to the gltf — bound to the
            // hero AND its mass clone. Poly Haven ships the CUTOUT alpha
            // as a SEPARATE map (the diffuse png may be plain RGB —
            // fern/shrub cards rendered as opaque sheets without it):
            // merge it into the diffuse alpha channel at load.
            const auto texPath = path.parent_path() / "textures" /
                                 (path.stem().string() + "_diff_1k.png");
            const auto norPath =
                path.parent_path() / "textures" /
                (path.stem().string() + "_nor_gl_1k.jpg");
            const auto alphaPath =
                path.parent_path() / "textures" /
                (path.stem().string() + "_alpha_1k.png");
            item.image = assets::loadImageFile(texPath);
            if (item.image) {
                auto& image = item.image;
                if (const auto alpha = assets::loadImageFile(alphaPath);
                    alpha && alpha->width == image->width &&
                    alpha->height == image->height) {
                    const size_t pixels =
                        static_cast<size_t>(image->width) *
                        image->height;
                    for (size_t p = 0; p < pixels; ++p) {
                        image->pixels[p * 4 + 3] =
                            alpha->pixels[p * 4 + 0];
                    }
                }
                item.normal = assets::loadImageFile(norPath);
            }
        }, 1);
        for (Prepared& item : prepared) {
            if (!item.mesh) {
                continue;
            }
            const PlantOverride& plant = *item.plant;
            const u32 massVariant =
                render::VegetationSystem::kFirstMass +
                (plant.variant - render::VegetationSystem::kFirstPlant);
            renderer.overrideVegetationMesh(device, plant.variant,
                                            std::move(*item.mesh),
                                            std::move(item.low),
                                            std::move(item.ultra));
            renderer.overrideVegetationMesh(device, massVariant,
                                            std::move(item.mass));
            if (item.image) {
                auto& image = item.image;
                auto& normal = item.normal;
                const u32 nw = normal ? normal->width : 0u;
                const u32 nh = normal ? normal->height : 0u;
                renderer.overrideVegetationAlbedo(
                    device, massVariant, image->width, image->height,
                    image->pixels, nw, nh,
                    normal ? normal->pixels : vector<u8> {});
                renderer.overrideVegetationAlbedo(
                    device, plant.variant, image->width, image->height,
                    std::move(image->pixels), nw, nh,
                    normal ? std::move(normal->pixels)
                           : vector<u8> {});
            }
        }
    }

    step("prop scans and plants");
    // Tree bark: shared data→renderer wiring (RendererAssets — the
    // TreeCreationScene loads the same sets, so the builder shows the
    // trunks the forest will show).
    loadTreeBark(device, renderer, assetDb, forms);
    loadRockStone(device, renderer, assetDb, forms);

    // The RmlUi game UI (screens from UiScreenForm records,
    // documents through the plugins' ui/ roots).
    step("bark and stone");
    createGameUi(device);
    step("game ui");
}

void LandscapeScene::setupGameplay() {
    // The sim-side physics world + terrain collision (tiles follow
    // the streaming focus).
    physics = std::make_unique<phys::PhysicsWorld>();
    SandboxWorldController::rebuildCollision(makeSandboxContext(),
                                             /*onlyIfBuilt=*/false);

    // Navigation over the SAME height function as
    // everything else (patches included — the pointer rides in params).
    navigator = std::make_unique<world::TerrainNavigator>(
        [this](f32 x, f32 z) {
            return render::terrain::height(terrainParams, x, z);
        });
    furnitureOccupancy = gameplay::FurnitureOccupancy {};

    // The character-stats runtime shared by every actor in the scene
    // — same setup as CombatArena.
    gameTuning = gameplay::resolveGameTuning(forms);
    derivedStats = gameplay::DerivedStatRegistry {};
    gameplay::registerCoreDerivedStats(derivedStats, gameTuning);
    gameTags = gameplay::GameplayTagRegistry {};
    gameplay::registerCharacterRuntimeTags(gameTags);
    // Register every DATA-declared effect/ability tag from
    // the resolved DB (grantedTag/required/blocked — Status.CriDeGuerre,
    // Cooldown.Soin, Perk.SecondSouffle...). Generalizes the "A3 cooldown
    // lesson" (an unregistered grantedTag is granted silently as nothing):
    // modded effects need zero C++ here.
    data::forEach<gameplay::EffectForm>(
        forms, [&](const gameplay::EffectForm& effect) {
            for (const str& tag : { effect.grantedTag, effect.requiredTag,
                                    effect.blockedTag }) {
                if (!tag.empty()) {
                    gameTags.registerTag(tag);
                }
            }
        });
    data::forEach<gameplay::AbilityForm>(
        forms, [&](const gameplay::AbilityForm& ability) {
            for (const str& tag : { ability.requiredTag,
                                    ability.blockedTag }) {
                if (!tag.empty()) {
                    gameTags.registerTag(tag);
                }
            }
        });
    sprintCostEffect =
        data::findByEditorId<gameplay::EffectForm>(forms, "SprintCost");
    swimCostEffect = // D2b: the swim drain (combat.toml)
        data::findByEditorId<gameplay::EffectForm>(forms, "SwimCost");
    sneakCostEffect = // sneak: the moving drain (combat.toml)
        data::findByEditorId<gameplay::EffectForm>(forms, "SneakCost");
    bowDrawCostEffect = // The drawn-bow drain (combat.toml)
        data::findByEditorId<gameplay::EffectForm>(forms, "BowDrawCost");
    testWoundEffect =
        data::findByEditorId<gameplay::EffectForm>(forms, "TestLegWound");
    // The melee weapons (data — retune in village.toml).
    playerWeapon =
        data::findByEditorId<data::WeaponForm>(forms, "RustySword");
    banditWeapon =
        data::findByEditorId<data::WeaponForm>(forms, "BanditClub");
    fistsWeapon = data::findByEditorId<data::WeaponForm>(forms, "Fists");
    // The melee attack ability — SHARED by player and NPCs; its
    // cost/cooldown effects (§6) are the only cadence gates.
    attackAbility =
        data::findByEditorId<gameplay::AbilityForm>(forms, "PlayerAttack");
    heavyAttackAbility =
        data::findByEditorId<gameplay::AbilityForm>(forms, "HeavyAttack");
    // Dodge: the 2D arena ability, now in 3D —
    // cost/cooldown/i-frames all live in its effects.
    dodgeAbility =
        data::findByEditorId<gameplay::AbilityForm>(forms, "Dodge");
    spiritDirector.buildSpellBook(forms);
    // The audio backend + the SoundForm resolver (idempotent on
    // re-enter: create() is a no-op once ready).
    if (!audioSystem.ready()) {
        audioSystem.create();
    }
    // The persisted master volume applies at boot (settings were
    // loaded in bootstrapData); the options screen re-applies on change.
    applyMasterVolume(audioSystem, settings.masterVolume);
    soundResolver.create(forms, assetDb, &audioSystem);
    // Cue handlers over the resolved CueForms — combat feedback
    // (hit sparks, parry shake, sounds) is data from here on.
    fxDirector.create(forms, fxSim, &soundResolver);
    // The currency + the barter trigger (a dialogue node
    // fires "OpenBarter" — the vendor is whoever we're talking to).
    goldForm = data::findByEditorId<data::MiscItemForm>(forms, "GoldCoin");
    // The eventBus is the scene's central hub (dialogue and combat both
    // publish into it). QuestDirector owns the quest/crime/dialogue LOGIC;
    // the subscriptions stay here — `this` is stable for the eventBus
    // lifetime — and delegate to the director with a fresh context.
    eventBus = gameplay::EventBus {};
    // Skills-by-use: OnAbilityUsed (dispatched by tryActivate for call
    // sites that opted in — the player paths) feeds skill XP + threshold
    // perks. forms/gameTags are scene members, stable for the bus lifetime.
    gameplay::bindSkillProgression(eventBus, forms, gameTags);
    eventBus.subscribe(gameplay::eventKind("OpenBarter"),
                       [this](const gameplay::Event&) {
                           uiRouter.openBarterScreen(
                               makeUiRouterContext(),
                               questDirector.dialoguePartner());
                       });
    questDirector.beginScene(makeQuestContext(),
                             saveController.loadedFromSave());
    // ONE generic subscription — quest starts (QuestForm.startEvent)
    // and task progression are open, data-defined vocabularies; the
    // director filters, not the wiring. Modded quests need zero C++.
    eventBus.subscribeAll([this](const gameplay::Event& event) {
        questDirector.handleQuestEvent(makeQuestContext(), event);
    });
    eventBus.subscribe(gameplay::eventKind("OnPayFine"),
                       [this](const gameplay::Event&) {
                           questDirector.payFine(makeQuestContext());
                       });
    // Recruit/dismiss ride the same dialogue-event channel
    // as OpenBarter/OnPayFine — the partner is whoever [E] Talk opened.
    eventBus.subscribe(gameplay::eventKind("OnRecruitFollower"),
                       [this](const gameplay::Event&) {
                           followerController.recruit(
                               makeFollowerContext(),
                               questDirector.dialoguePartner());
                       });
    eventBus.subscribe(gameplay::eventKind("OnDismissFollower"),
                       [this](const gameplay::Event&) {
                           followerController.dismiss(
                               makeFollowerContext(),
                               questDirector.dialoguePartner());
                           // A dismiss to a non-resident home despawns the
                           // entity: prune the director list NOW (update()
                           // assumes live entities).
                           refreshNpcs(engine->getDevice());
                       });
    // The aggro table rides the signals combat ALREADY
    // publishes (§2.11 — resolveMeleeStrike/resolveStrikeDamage dispatch
    // OnHitTaken, the director dispatches OnDeath): followers defend the
    // player, hostiles fight back, a death disengages whoever targeted it.
    eventBus.subscribe(gameplay::eventKind("OnHitTaken"),
                       [this](const gameplay::Event& event) {
                           followerController.onHitTaken(
                               makeFollowerContext(), event);
                           playerDefeat.onHitTaken(makePlayerDefeatContext(),
                                                   event);
                           interaction.onHitTaken(event, playerEntity);
                       });
    eventBus.subscribe(gameplay::eventKind("OnDeath"),
                       [this](const gameplay::Event& event) {
                           followerController.onDeath(makeFollowerContext(),
                                                      event);
                       });
    // The consultation dialogue option ("Comment te
    // sens-tu ?") rides the same dialogue-event channel as
    // recruit/dismiss; v1 answer = a HUD toast (health %, injuries,
    // remaining rest), no new screen.
    eventBus.subscribe(gameplay::eventKind("OnFollowerStatus"),
                       [this](const gameplay::Event&) {
                           followerController.consultFollower(
                               makeFollowerContext(),
                               questDirector.dialoguePartner());
                       });
    // "Tell me about your skills" — the recruit-preview
    // screen on the same dialogue-event channel (partner = whoever [E]
    // Talk opened).
    eventBus.subscribe(gameplay::eventKind("OnFollowerPreview"),
                       [this](const gameplay::Event&) {
                           followerController.openRecruitPreview(
                               makeFollowerContext(),
                               questDirector.dialoguePartner());
                       });
    // "Teach me something" — the same
    // dialogue-event channel; the partner's TaughtPerkForm children name
    // what he can teach, the option's ConditionForm children (affinity +
    // Zone.Calme) gate WHEN.
    eventBus.subscribe(gameplay::eventKind("OnLearnPerk"),
                       [this](const gameplay::Event&) {
                           followerController.teachPerk(
                               makeFollowerContext(),
                               questDirector.dialoguePartner());
                       });
    // The quiet-place condition. A TriggerForm volume fires
    // OnQuietZone with value 1/0 on enter/leave (the trigger system's
    // standing contract); this mirrors it onto the PLAYER's Zone.Calme
    // tag (the Crime.Wanted syncTag pattern) so dialogue conditions can
    // read it. Data adds more quiet zones with zero C++.
    gameTags.registerTag("Zone.Calme");
    eventBus.subscribe(
        gameplay::eventKind("OnQuietZone"),
        [this](const gameplay::Event& event) {
            if (event.source == playerEntity && playerEntity.is_alive() &&
                playerEntity.has<gameplay::AbilitySystem>()) {
                gameplay::syncStateTag(
                    playerEntity.get_mut<gameplay::AbilitySystem>(),
                    gameTags, "Zone.Calme", event.value > 0.5f);
            }
        });
    // The forge-place condition — the SAME trigger-volume
    // mirror as Zone.Calme (a TriggerForm firing OnForgeZone covers the
    // village forge); the upgrade dialogue option gates on it.
    gameTags.registerTag("Zone.Forge");
    eventBus.subscribe(
        gameplay::eventKind("OnForgeZone"),
        [this](const gameplay::Event& event) {
            if (event.source == playerEntity && playerEntity.is_alive() &&
                playerEntity.has<gameplay::AbilitySystem>()) {
                gameplay::syncStateTag(
                    playerEntity.get_mut<gameplay::AbilitySystem>(),
                    gameTags, "Zone.Forge", event.value > 0.5f);
            }
        });
    // The follower forge upgrade — the same
    // dialogue-event channel; the handler swaps the partner's base kit
    // for its upgradesTo tier and charges the gold (payFine idiom).
    eventBus.subscribe(gameplay::eventKind("OnForgeUpgrade"),
                       [this](const gameplay::Event&) {
                           followerController.forgeUpgrade(
                               makeFollowerContext(),
                               questDirector.dialoguePartner());
                       });
    // Hire / extend-contract — the same
    // dialogue-event channel. The option's HasItem gate in data is the
    // COARSE base price; the handler computes the REAL scaled price
    // (level + wealth), refuses-with-price when short, charges the
    // payFine way, recruits through the path and stamps the contract.
    eventBus.subscribe(gameplay::eventKind("OnHireMercenary"),
                       [this](const gameplay::Event&) {
                           followerController.hireMercenary(
                               makeFollowerContext(),
                               questDirector.dialoguePartner());
                       });
    // The burial request — the same
    // dialogue-event channel. The partner is the bury CONTACT ('s
    // ActorForm.buryContact on the dead follower); the handler finds the
    // corpse, raises the grave at the authored buryMarker and removes the
    // body (v1: no "follower X is dead" condition kind — the handler
    // answers with a toast when there is nobody to bury).
    eventBus.subscribe(gameplay::eventKind("OnBuryFollower"),
                       [this](const gameplay::Event&) {
                           if (followerController.buryByContact(
                                   makeFollowerContext(),
                                   questDirector.dialoguePartner())) {
                               refreshNpcs(engine->getDevice());
                           }
                       });
    // Affinity rules — ONE generic subscription (the
    // subscribeAll precedent): AffinityRuleForm children of each follower's
    // ActorForm name the events they react to (open, data-defined
    // vocabulary — modded rules need zero C++).
    eventBus.subscribeAll([this](const gameplay::Event& event) {
        followerController.onAffinityEvent(makeFollowerContext(), event,
                                           questDirector.dialoguePartner());
    });
    // Ambient comments — the SAME generic channel (the
    // precedent): CommentForm children of each follower's ActorForm name
    // the events they speak on (place tags, kills…); the anti-repeat /
    // one-shot / chaining gates are the pure gameplay::decideComment.
    eventBus.subscribeAll([this](const gameplay::Event& event) {
        followerController.onAmbientEvent(makeFollowerContext(), event);
    });
    // Group commands — the same dialogue-event channel as
    // recruit/dismiss (the group-orders submenu options in each
    // follower's dialogue; the doc's RADIAL menu stays the deferred
    // TODO). One stance write point for every active follower.
    eventBus.subscribe(gameplay::eventKind("OnPartyFollow"),
                       [this](const gameplay::Event&) {
                           followerController.partyCommand(
                               makeFollowerContext(),
                               gameplay::FollowerStance::Follow);
                       });
    eventBus.subscribe(gameplay::eventKind("OnPartyStay"),
                       [this](const gameplay::Event&) {
                           followerController.partyCommand(
                               makeFollowerContext(),
                               gameplay::FollowerStance::Stay);
                       });
    eventBus.subscribe(gameplay::eventKind("OnPartyAttack"),
                       [this](const gameplay::Event&) {
                           followerController.partyCommand(
                               makeFollowerContext(),
                               gameplay::FollowerStance::Attack);
                       });
    eventBus.subscribe(gameplay::eventKind("OnPartyDefend"),
                       [this](const gameplay::Event&) {
                           followerController.partyCommand(
                               makeFollowerContext(),
                               gameplay::FollowerStance::Defend);
                       });
    // Hearing: any OnNoise event turns nearby perceivers'
    // heads — the noise position is the SOURCE entity's transform.
    eventBus.subscribe(
        gameplay::eventKind("OnNoise"), [this](const gameplay::Event& event) {
            if (event.source.is_alive() &&
                event.source.has<world::Transform>()) {
                npcDirector.onNoise(
                    event.source.get<world::Transform>().position);
            }
        });
    // Footsteps become MATERIAL cues + noise. "Footstep"
    // AnimEvents flow from the gaits of the NPCs and of the player's
    // body; the material is the terrain splat's verdict (ONE
    // definition of what grows where) — interiors step on wood. The
    // CueTable's hierarchical fallback covers unauthored materials
    // (Cue.Footstep.Snow -> Cue.Footstep).
    eventBus.subscribe(
        gameplay::eventKind("AnimEvent"),
        [this](const gameplay::Event& event) {
            if (event.name != world::kFootstepEvent || !event.source.is_alive() ||
                !event.source.has<world::Transform>()) {
                return;
            }
            const Vec3 at = event.source.get<world::Transform>().position;
            const char* material = "Wood";
            if (policy().snapsToTerrain) {
                // The SHADED weights (wander included): the step sounds
                // like the ground LOOKS, not like the altitude contour.
                // The scene queries the terrain (it owns the renderer);
                // the weights -> name verdict lives on FxDirector.
                const auto weights =
                    render::terrain::materialWeightsShaded(
                        terrainParams, at.x, at.z,
                        tuning.splatUvScale);
                material = FxDirector::footstepMaterial(weights);
            }
            // Sneaked steps are softer, lower and carry half as far.
            const bool sneaked = event.source == playerEntity &&
                                 playerController.sneaking();
            gameplay::CueEvent step { str { "Cue.Footstep." } + material,
                                      at, 0.0f };
            if (sneaked) {
                step.volumeScale = gameTuning.feel.sneakVolumeFactor;
                step.pitchScale = gameTuning.feel.sneakPitchFactor;
            }
            fxDirector.cues().emit(step);
            // Only the PLAYER'S steps are heard (the sneaking hook):
            // villagers must not investigate each other's strolls.
            if (event.source == playerEntity) {
                npcDirector.onNoise(
                    at, sneaked ? gameTuning.combat.sneakDetectionFactor : 1.0f);
            }
        });
}

void LandscapeScene::setupWorldAndStreaming() {
    world = ecs::World {}; // fresh on re-enter
    world::registerSceneComponents(world);
    gameplay::registerGameplayComponents(world);
    // Per-frame queries, built once against the fresh world.
    doorQuery = world.handle()
                    .query<const world::Transform, const world::DoorTarget>();
    interactQuery =
        world.handle().query<const world::Transform, const world::RefId>();
    fxSourceQuery =
        world.handle().query<const world::Transform, world::FxSource>();
    streaming.init(world);
    categories = world::FormCategoryRegistry {};
    world::registerCoreCategories(categories);
    spawner = world::Spawner {};
    world::registerCoreSpawners(spawner);

    // The cell machinery. PERSISTENT references (no cell)
    // are spawned once here — the player; everything celled streams in
    // and out through the CellStreamer (update()).
    worldModel = world::WorldModel::build(forms);
    cellLoader = std::make_unique<world::CellLoader>(
        world, forms, worldModel, spawner, categories);
    cellStreamer = std::make_unique<world::CellStreamer>(*cellLoader,
                                                         worldModel, forms);
    // The pending save layer remembers unloaded cells
    // (capture before unload, spawn veto for disabled references). It
    // starts over at every enter, from the loaded save (beginLoad).
    cellLoader->beforeUnload = [this](data::FormHandle,
                                      ecs::Entity cellEntity) {
        saveController.pending().captureCell(world, forms, cellEntity,
                                             gameTags);
    };
    cellLoader->spawnFilter = [this](const core::Guid& referenceId) {
        // A re-homed reference (recruited -> cell 0) must
        // not respawn from its authored cell — the live entity travels
        // with the player (PendingSaveLayer::isRehomed).
        return saveController.pending().isEnabled(referenceId) &&
               !saveController.pending().isRehomed(referenceId);
    };
    // The boot worldspace resolves by GUID (tuning.startWorldspace) —
    // the editorId lookup stays as a deprecated fallback: it returns
    // the FIRST record named "Overworld", which broke the day two
    // shipped with that name.
    overworldHandle = data::FormHandle {};
    if (tuning.startWorldspace.isValid() &&
        forms.find(tuning.startWorldspace)) {
        overworldHandle = forms.handleOf(tuning.startWorldspace);
    } else if (const auto* overworld =
                   data::findByEditorId<world::WorldspaceForm>(
                       forms, "Overworld")) {
        overworldHandle = forms.handleOf(overworld->id);
        LOG_WARN("startWorldspace unset — resolved 'Overworld' by "
                 "editorId (deprecated: set LandscapeTuningForm."
                 "startWorldspace)");
    } else {
        LOG_WARN("no start worldspace — nothing streams");
    }
    activeWorldspace = overworldHandle;
    interiorMode = false;
    interaction.reset();
    playerDefeat.reset();
    rideController.reset(); // A scene re-enter starts on foot
    // Start the day at 10:00, ~7.5 real minutes per game
    // hour (timescale 12 — "Animate" boosts it).
    gameClock = gameplay::GameClock {};
    gameClock.gameSeconds = 10.0 * 3600.0;
    gameClock.timescale = 12.0f;
    // The WorldStateForm of a loaded save overrides the
    // fresh-game defaults (clock, worldspace; the camera is restored at
    // the end of onEnter, after the start-spot heuristic).
    loadedWorldState.reset();
    visitedPlaces.clear();
    playerLook = std::exchange(newLook, std::nullopt);
    playerBody.invalidate();
    if (const auto* look = forms.find<gameplay::AppearanceForm>(
            world::kPlayerAppearanceId)) {
        playerLook = world::draftOf(forms, *look);
    }
    if (saveController.loadedFromSave()) {
        data::forEach<world::VisitedPlaceForm>(
            forms, [&](const world::VisitedPlaceForm& visited) {
                visitedPlaces.insert(visited.place);
            });
        data::forEach<gameplay::WorldStateForm>(
            forms, [&](const gameplay::WorldStateForm& form) {
                loadedWorldState = form;
            });
    }
    // Spirit sources come from the records — an authored spring and a
    // saved one are the same SpiritSourceForm (chantier ESPRITS).
    spiritDirector.build(forms);
    if (loadedWorldState) {
        gameClock.gameSeconds = loadedWorldState->gameSeconds;
        gameClock.timescale = loadedWorldState->timescale;
        if (loadedWorldState->activeWorldspace.isValid()) {
            // A save made inside one of the map's dungeons: its records
            // exist once it is baked — now, before anything looks for them.
            if (sandboxActive &&
                !forms.handleOf(loadedWorldState->activeWorldspace).isValid()) {
                mapDungeons.setPlan(sandboxWorld.dungeonPlan());
                if (const i32 index = mapDungeons.indexOf(
                        loadedWorldState->activeWorldspace);
                    index >= 0) {
                    mapDungeons.ensure(makeMapDungeonContext(),
                                       static_cast<u32>(index));
                }
            }
            const data::FormHandle handle =
                forms.handleOf(loadedWorldState->activeWorldspace);
            if (handle.isValid()) {
                activeWorldspace = handle;
                if (const auto* space =
                        static_cast<const world::WorldspaceForm*>(
                            forms.get(handle))) {
                    interiorMode = space->interior;
                }
            }
        }
        if (sandboxActive && loadedWorldState->sandboxMap) {
            enterSavedMap(*loadedWorldState);
        }
    }
    decideWorldKind(); // the enter/load path's verdict
    // A loaded save's fire (its FireStateForm record, this worldspace's):
    // the lane relights it with the first job.
    if (saveController.loadedFromSave()) {
        data::forEach<world::FireStateForm>(
            forms, [&](const world::FireStateForm& form) {
                if (!form.worldspace.isValid() ||
                    form.worldspace == activeWorldspaceGuid()) {
                    spiritDirector.restoreFire(form);
                }
            });
    }
    // A fresh edit session over the freshly resolved database.
    levelEditor = std::make_unique<LevelEditor>(forms, formTypes);
    // Fresh on (re-)enter (onExit already left Play); the save path
    // drives into Play/Edit at the end of onEnter.
    restoreMode(SceneMode::Spectator);
    sceneEditor.deselect();
    // The dev boot override (the header): the mode pick the menu would
    // make, before the warmup arms.
    if (const char* boot = std::getenv("MEADOWS_BOOT");
        boot && *boot && !bootOverrideUsed) {
        bootOverrideUsed = true;
        const str pick { boot };
        // "dungeon": the sandbox, then straight onto the dungeon bench —
        // MEADOWS_DUNGEON="<theme> <seed>" picks the dungeon.
        if (pick == "dungeon") {
            const char* which = std::getenv("MEADOWS_DUNGEON");
            bootDungeonLine = str { "dungeon " } +
                              (which && *which ? which : "DungeonCave 1");
            uiDungeonBenchOpen = true;
        }
        if (pick == "sandbox" || pick == "story" || pick == "dungeon") {
            bootPlayPending = true;
            bootMode = pick == "story" ? BootMode::Story : BootMode::Sandbox;
            if (const char* seconds = std::getenv("MEADOWS_BOOT_SECONDS")) {
                bootQuitSeconds = static_cast<f32>(std::atof(seconds));
            }
            LOG_INFO("Boot override: {} (quit after {:.0f} s)", pick,
                     bootQuitSeconds);
        }
    }
    // The warmup re-arms on every (re-)enter — UNLESS the sandbox boot
    // above already armed it with the probed spawn: re-arming here
    // would clobber the PlaceSpawn step and skip the spawn validation.
    if (warmup.phase() == WarmupPhase::Idle) {
        warmup.arm(makeWarmupContext(), flyCamera.camera.position, false,
                   false);
    }
    createConsole(); // F8 in-game dev console
}

void LandscapeScene::enterSavedMap(const gameplay::WorldStateForm& saved) {
    // A save made on another bounded map reloads THAT map: restoring the
    // position alone put the player in the previous map's ocean.
    if (saved.activeMapX != sandboxWorld.mapX() ||
        saved.activeMapZ != sandboxWorld.mapZ()) {
        sandboxWorld.applyMap(makeSandboxContext(), saved.activeMapX,
                              saved.activeMapZ);
        sandboxWorld.setSpawn(sandboxWorld.probeSpawn(makeSandboxContext()));
    }
    const WorldMatch match = matchWorld(saved, currentWorld());
    worldChanged = match == WorldMatch::Changed;
    // An interior that is gone with its dungeon: its coordinates mean
    // nothing outside.
    const bool placeLost =
        saved.activeWorldspace.isValid() &&
        !forms.handleOf(saved.activeWorldspace).isValid();
    Vec3 around = sandboxWorld.spawn();
    if (!placeLost && glm::length(saved.cameraPosition) > 0.001f) {
        around = saved.cameraPosition;
    }
    if (const auto then = recordedWorld(saved)) {
        LOG_INFO("Saved world: seed {}, terrain v{}, continent v{}, dungeon "
                 "v{}, plan v{}, key {} -> {}",
                 then->seed, then->terrainVersion, then->continentVersion,
                 then->dungeonVersion, then->planVersion, then->key,
                 worldChanged ? "made again by other generators" : "the same");
    } else {
        LOG_INFO("Saved world: not recorded (an older save), seed {} assumed",
                 tuning.terrainSeed);
    }
    if (interiorMode) {
        warmup.arm(makeWarmupContext(), around, false, false);
        return;
    }
    sandboxWorld.setArrival({ around.x, around.z });
    // The generators changed: the ground may have moved under the player, or
    // a lake come over the spot. The seating of a new game, but near: the
    // journey goes on from where it stood.
    const bool reseat = worldChanged || placeLost;
    if (reseat) {
        sandboxWorld.setSpawn(
            { around.x,
              render::terrain::height(terrainParams, around.x, around.z),
              around.z });
    }
    constexpr f32 kReseatRadius = 600.0f; // m
    warmup.arm(makeWarmupContext(), around, reseat, false, 0.0f,
               kReseatRadius);
}

void LandscapeScene::spawnInitialWorld(rhi::Device& device) {
    world::SpawnContext spawnCtx { world, forms, categories };
    const auto* playerForm =
        data::findByEditorId<data::ActorForm>(forms, "Player");
    playerEntity = ecs::Entity {};
    u32 persistent = 0;
    data::forEach<world::ReferenceForm>(
        forms, [&](const world::ReferenceForm& reference) {
            if (!reference.enabled || reference.prefab.isValid() ||
                reference.cell.isValid()) {
                return; // celled refs belong to the streamer
            }
            const ecs::Entity entity =
                spawner.spawn(spawnCtx, reference, ecs::Entity {});
            if (entity.is_alive()) {
                ++persistent;
                if (playerForm && reference.baseForm == playerForm->id) {
                    playerEntity = entity;
                }
                // A persistent GRAVE (runtime-created
                // furniture reference from a save) reloads its content —
                // the SavedItemForm children of its guid, applied through
                // the standard saved-state path (stats sentinel present =
                // it was captured; every actor component is absent, so
                // only the inventory lands).
                if (entity.has<world::FurnitureMarker>()) {
                    const gameplay::SavedActorRecords saved =
                        gameplay::savedRecordsFor(forms, reference.id);
                    if (saved.stats) {
                        if (!entity.has<gameplay::Inventory>()) {
                            entity.set<gameplay::Inventory>({});
                        }
                        gameplay::applySavedState(entity, saved, gameTags);
                    }
                }
            }
        });
    if (playerEntity.is_alive()) {
        // The shared post-spawn seam (stats, then saved
        // state OR loadout). The starting kit only exists on a fresh game.
        const bool fromSave =
            finalizeActorSpawn(playerEntity,
                               playerForm ? playerForm->id : core::Guid {});
        if (!fromSave && playerWeapon) {
            // The sword really sits in the bag, equipped.
            auto& bag = playerEntity.get_mut<gameplay::Inventory>();
            if (gameplay::itemCount(bag, playerWeapon->id) == 0) {
                gameplay::addItem(bag, playerWeapon->id, 1);
            }
            playerEntity.get_mut<gameplay::Equipment>().weapon =
                playerWeapon->id;
            // The bow rides in the bag too (equip it to fire),
            // with a starting quiver of arrows.
            if (const auto* bow = data::findByEditorId<data::WeaponForm>(
                    forms, "HuntingBow");
                bow && gameplay::itemCount(bag, bow->id) == 0) {
                gameplay::addItem(bag, bow->id, 1);
                if (bow->ammo.isValid()) {
                    gameplay::addItem(bag, bow->ammo, 12);
                }
            }
        }
        // Re-mirror a loaded quest log + bounty onto the player.
        questDirector.syncQuestTags(makeQuestContext());
        questDirector.syncWantedTag(makeQuestContext());
    } else {
        LOG_WARN("no Player actor spawned — controller falls back to "
                 "fixed speeds");
    }
    LOG_INFO("{} persistent reference(s); cells stream around "
             "the player",
             persistent);

    // Forms-driven NPCs — every spawned actor whose ActorForm resolves
    // an ActorVisual gets its GPU skin, its data-built locomotion graph,
    // and its patrol brain. The scene builds no character by hand anymore
    // (the skinned shader/pipeline live in the renderer).

    // Initial cell ring around the player spawn, then the post-spawn
    // fixups (ground snap, NPC build) — the same pair update() re-runs
    // whenever the ring changes.
    Vec3 startFocus { 32.0f, 0.0f, 368.0f };
    if (playerEntity.is_alive()) {
        startFocus = playerEntity.get<world::Transform>().position;
    }
    if (activeWorldspace.isValid()) { // a loaded save may start indoors
        cellStreamer->update(activeWorldspace, startFocus.x, startFocus.z);
    }
    const StreamingContext sctx = makeStreamingContext();
    streaming.snapCellEntities(sctx);
    refreshNpcs(device);
    streaming.refreshNavObstacles(sctx);

    // (Rock override, sky/shadows/water/reflection/blit/postFx/
    // gpuOcclusion creation: all moved into render::WorldRenderer::create.)

    placeStartCamera();
    // Cover the streamed ring plus headroom — derived from the live
    // view radius (updateCameraFarPlane keeps it in step with the
    // tuning slider; reversed-Z keeps the depth precision).
    updateCameraFarPlane();

    // A loaded game resumes where it stood — camera on the
    // player, saved look angles, straight into Play (no boot menu). The
    // capsule spawns at the SAVED position (restoreMode's `feet` — the
    // travel pattern; grounding on the terrain would be wrong indoors).
    if (saveController.loadedFromSave()) {
        const bool playMode = !loadedWorldState || loadedWorldState->playMode;
        const Vec3 eye { 0.0f, gameTuning.feel.eyeHeight, 0.0f };
        Vec3 feet = flyCamera.camera.position - eye;
        if (playerEntity.is_alive()) {
            feet = playerEntity.get<world::Transform>().position;
        }
        if (playMode) {
            flyCamera.camera.position = feet + eye;
        } else if (loadedWorldState &&
                   glm::length(loadedWorldState->cameraPosition) > 0.001f) {
            // Spectator/Edit resume: the saved FLY camera — the player
            // may be somewhere else entirely ({0,0,0} = legacy save
            // without the field, keep the start-spot heuristic).
            flyCamera.camera.position = loadedWorldState->cameraPosition;
        }
        if (loadedWorldState) {
            flyCamera.camera.yaw = loadedWorldState->playerYaw;
            flyCamera.camera.pitch = loadedWorldState->playerPitch;
        }
        screenStack.close("mainmenu");
        syncScreens();
        if (playMode && physics) {
            restoreMode(SceneMode::Play, &feet);
            syncScreens();
        } else if (loadedWorldState && loadedWorldState->editMode &&
                   levelEditor) {
            restoreMode(SceneMode::Edit); // the tree-creator round trip resumes
        }
    }

    // Dev convenience (interior lighting tuning): boot the
    // session INSIDE the house — the pending travel rides the normal
    // door fade and fires once the main menu closes (Enter the world /
    // Escape). Flip to false to boot in the village again.
    constexpr bool kDevStartInterior = false;
    if (kDevStartInterior && !saveController.loadedFromSave()) {
        // HouseDoorExterior's arrival marker (village.toml, the marker
        // REFERENCE inside the interior cell).
        if (const auto marker = core::Guid::fromString(
                "4d7a9b30-0000-4000-8000-000000000023");
            marker && forms.find<world::ReferenceForm>(*marker)) {
            interaction.beginTravel(*marker);
        }
    }
}

void LandscapeScene::onExit() {
    rhi::Device& device = engine->getDevice();
    // Leave Play/Edit through the funnel while the systems it touches
    // (capsule, screens, console, editor selection) are still alive.
    restoreMode(SceneMode::Spectator);
    // Before the NPC teardown drops the character library it points into.
    characterBench.close(makeCharacterBenchContext());
    playerBody.destroy(device);
    worldAhead.end(); // left by a load: its new game is off
    // The fire, the gestures and the ambient emitters die with the
    // world — while the lane, the physics and the renderer they hand
    // things back to are still alive. A reload is onExit + onEnter:
    // without this, a burning prop or a river's emitters outlived the
    // world they belonged to.
    resetWorldFx(SpiritDirector::ResetReason::SceneExit);
    engine->getWindow().setRelativeMouseMode(false);
    engine->getWindow().setTextInput(false);
    // Game UI (one UiSystem per process — release before any
    // other scene creates its own).
    if (uiCreated) {
        uiSystem.destroy(device);
        uiCreated = false;
    }
    screenStack = ScreenStack {};
    shownScreens.clear();
    uiModalWasOpen = false;
    uiTextInputOn = false;
    questDirector.reset(); // runner/log/demo-quest point into `forms`
    hud.reset(); // dialogue options point into `forms` too
    uiRouter.reset(); // open container/vendor die with the world
    optionsController.reset(); // Drop any armed rebind capture
    mapController.reset(); // Runtime pixels died with the UiSystem
    miniMap.shutdown(device);
    followerController.reset(); // Drop the affinity-accrual stamp
    goldForm = nullptr;
    sceneConsole.reset(); // panel/VM/session reference forms — before re-resolve
    // Every GPU resource and render system is the renderer's; the
    // scene keeps the caches (their dtors free what they own — device is
    // alive here) and the sim teardown.
    renderer.destroy(device);
    snapshot = RenderSnapshot {};
    meshCache.reset();
    materialTextures.reset();
    npcDirector.teardown(device);
    // Cell machinery (references scene members — release
    // before the members are reset on the next onEnter).
    cellStreamer.reset();
    cellLoader.reset();
    overworldHandle = data::FormHandle {};
    // Physics: bodies -> tiles -> world (each references the previous).
    playerController.destroyBody(); // already gone with Play; idempotent
    debugCapsule.reset();
    streaming.reset(physics.get());
    vegCollision.reset();
    terrainCollision.reset();
    physics.reset();
}


void LandscapeScene::updateCameraFarPlane() {
    // The clip plane follows the renderer's active horizon (far mesh
    // reach, else the streaming ring) with 10 % of slack, so the fog
    // closure — capped at farPlane·0.95 by the renderer — always
    // finishes before the clip. Overview flight needs no special case:
    // the normal farPlane already covers the far mesh.
    flyCamera.camera.farPlane =
        glm::max(static_cast<f32>(
                     renderer.terrainSystem().viewRadius) *
                     render::TerrainSystem::kChunkSize * 1.3f,
                 renderer.horizonReach() * 1.1f);
}

void LandscapeScene::runBootConsole(f32 dt) {
    bootConsoleWait -= dt;
    while (!bootConsoleLines.empty() && bootConsoleWait <= 0.0f) {
        const str line = bootConsoleLines.front();
        bootConsoleLines.pop_front();
        std::istringstream in { line };
        str word;
        in >> word;
        if (word == "wait") {
            in >> bootConsoleWait;
        } else {
            sceneConsole.execute(line);
            // Scripted sessions have no console window to read.
            LOG_INFO("boot console: {} -> {}", line,
                     sceneConsole.lastOutput());
        }
    }
}

void LandscapeScene::update(f32 dt) {
    frameProbe.beginFrame(); // ends in render() — one probe per frame
    core::FrameProbe::Scope updateProbe { frameProbe, "update" };
    timeSeconds += renderClockFrozen ? 0.0f : dt;
    if (!bootConsoleLines.empty()) {
        runBootConsole(dt);
    }
    if (bootQuitClock > 0.0f) {
        bootQuitClock -= dt;
        if (bootQuitClock <= 0.0f) {
            LOG_INFO("Boot override: time is up, quitting");
            engine->requestQuit();
        }
    }
    updateCameraFarPlane(); // tracks the live view-radius slider
    // The pupitre's Apply: the active map rebuilt with the edited
    // params (a new streamer; its key misses the cache; the bake runs
    // in the background behind the veil).
    if (genTuningApplyRequested) {
        genTuningApplyRequested = false;
        if (sandboxActive) {
            sandboxWorld.travelTo(makeSandboxContext(), sandboxWorld.mapX(),
                                  sandboxWorld.mapZ());
        }
    }
    worldAhead.update(engine->getJobSystem());
    drainCompletions();
    // The frame's pause decisions come from the game UI; every step below
    // is gated here, in update(), never inside the phases.
    const FrameGates gates = updateUi(dt);
    if (physics && !gates.simPaused) {
        tickPhysics(dt);
    }
    updateWorld(gates.uiPaused);
    if (!gates.simPaused) {
        updateSim(dt);
    }
    // The bench poses its character even with the simulation paused: it
    // is looked at from the spectator view.
    characterBench.update(makeCharacterBenchContext(), dt);
    extractScene();
    if (!gates.simPaused) {
        updateActorsAndFx(dt);
    }
    updateAmbientAndAudio(dt);
    extractFx();
    updateAtmosphere(dt);
    updateInput(dt, gates.uiPaused);
    // What the player holds before his eye is placed once the eye is where
    // the frame is drawn from. Placed any earlier it is a frame late, by as
    // much as he moved or turned: the hand shakes. (The blade the next hit
    // test reads is this same pose.)
    updatePlayerBody(gates.simPaused ? 0.0f : dt);
    playerBody.extract(snapshot);
    extractViewmodel();
    // Remember the active gameplay mode (outside menus) so a menu returns here
    // on Escape. Defaults to Play, so the boot main menu closes into Play.
    if (!(uiCreated && screenStack.modalOpen())) {
        lastActiveMode = mode;
    }
    // The world-warmup machine (boot / sandbox entry / spectator
    // catch-up): pure state — the veil itself is the RmlUi "loading"
    // document this feeds. Runs on the SIM dt, paused or not (the boot
    // completes behind the main menu), after the camera moved (the
    // spectator catch-up reads this frame's speed).
    warmup.update(makeWarmupContext(), dt);
    // A requested load re-enters the scene with the save
    // resolved as the last layer. End of update: nothing touches the
    // world after this.
    if (saveController.takeReloadRequest()) {
        onExit();
        onEnter();
    }
}

void LandscapeScene::drainCompletions() {
    // Mesh path: pump async residency (worker decodes -> main-thread
    // uploads, §7) before anything reads the assets this frame.
    {
        core::FrameProbe::Scope probe { frameProbe, "assets" };
        if (materialTextures) {
            materialTextures->pumpUploads();
        }
        if (meshCache) {
            meshCache->pumpUploads();
        }
    }
    // Async disk saves complete at the same fixed point — the
    // timing log and the save.saved toast fire here, at completion. A
    // save requested while one was in flight (F5 spam, last slot wins)
    // relaunches NOW with a FRESH capture of the current world.
    if (const auto slot = saveController.pumpCompletions(
            texts, [this](const str& m) { interaction.say(m, 3.0f); })) {
        saveController.performSave(makeSaveContext(), *slot);
    }
}

LandscapeScene::FrameGates LandscapeScene::updateUi(f32 dt) {
    // The game UI runs first — an open MODAL screen pauses
    // the sim below (UiScreenForm.modal) and owns mouse/keyboard; the HUD
    // overlay just reads. Dev ImGui stays live either way.
    {
        core::FrameProbe::Scope probe { frameProbe, "gameUi" };
        updateGameUi(dt);
    }
    FrameGates gates;
    gates.uiPaused = uiCreated && screenStack.modalOpen();
    // Spectator freezes the *living* sim — physics, the game clock (so the
    // sun stops too), the character tick and the NPCs — while the free camera
    // keeps roaming and the world keeps streaming and rendering. That frozen-
    // moment-you-can-look-around is the base for a future photo mode. A modal
    // UI still pauses everything, camera included (it owns the input).
    gates.simPaused = gates.uiPaused || (mode == SceneMode::Spectator);
    return gates;
}

void LandscapeScene::tickPhysics(f32 dt) {
    // Physics tick + collision tiles around the focus (the player
    // in Play mode, the camera in Fly); the debug capsule free-falls.
    core::FrameProbe::Scope probe { frameProbe, "physics" };
    physics->tick(dt);
    // Loose props (seized rocks, grabbed objects): each entity follows its
    // body (held, flying, rolling, resting).
    looseProps.sync(*physics,
                    policy().snapsToTerrain ? &terrainParams : nullptr);
    spiritDirector.pruneRocks();
    if (policy().snapsToTerrain) { // interiors have no terrain to collide with
        const Vec3 focus =
            (mode == SceneMode::Play) && playerController.body()
                ? playerController.body()->position()
                : flyCamera.camera.position;
        terrainCollision->update(focus);
        vegCollision->setRockBounds(
            renderer.vegetationSystem().boulderBounds());
        vegCollision->setCliffs(renderer.vegetationSystem().cliffs.enabled,
                                renderer.vegetationSystem().cliffs.blocks);
        vegCollision->setCliffShare([this](i32 cx, i32 cz) {
            return renderer.vegetationSystem().cliffShare(cx, cz);
        });
        vegCollision->update(focus); // trunks + rocks
    }
    if (debugCapsule) {
        debugCapsule->move({ 0.0f, 0.0f, 0.0f }, dt);
    }
}

void LandscapeScene::updateWorld(bool uiPaused) {
    // Sandbox terrain: converge/bake super-tiles around the focus and
    // land finished ones (workers bake, this thread publishes). NOT
    // gated on uiPaused: the title menu's backdrop is the live scene,
    // and prewarming the tiles there means the world (and its
    // collision) is ready the moment the player enters.
    if (policy().streamsBakes && sandboxWorld.streamer()) {
        core::FrameProbe::Scope probe { frameProbe, "terrainbake" };
        const Vec3 focus =
            (mode == SceneMode::Play) && playerController.body()
                ? playerController.body()->position()
                : flyCamera.camera.position;
        sandboxWorld.update(makeSandboxContext(), focus);
    }
    if (cellStreamer && overworldHandle.isValid()) {
        // The active map's village buildings become placed records the
        // cell streamer shows; a cell already resident when they land is
        // reloaded so they spawn in it.
        const core::Guid mapGuid = world::mapWorldspaceGuid(
            tuning.terrainSeed, sandboxWorld.mapX(), sandboxWorld.mapZ());
        char mapName[48];
        std::snprintf(mapName, sizeof(mapName), "map_%d_%d",
                      sandboxWorld.mapX(), sandboxWorld.mapZ());
        const vector<data::FormHandle> cells = villageBuildings.setPlan(
            sandboxActive ? sandboxWorld.villagePlan() : nullptr,
            VillageBuildings::StageContext { *meshCache, forms, worldModel,
                                             overworldHandle, mapGuid,
                                             mapName });
        reloadStagedCells(cells);
        if (enterPending && villageBuildings.plan() != nullptr) {
            enterPending = false;
            LOG_INFO("enter: {}", enterNearestBuilding());
        }
        // The map's dungeons: the near ones are baked on a worker and
        // staged the frame they land, their way in spawning like any
        // placed record. Followed from the map's own worldspace only: an
        // interior's coordinates are not the map's.
        mapDungeons.setPlan(sandboxActive ? sandboxWorld.dungeonPlan()
                                          : nullptr);
        if (mapDungeons.plan() != nullptr &&
            activeWorldspace == overworldHandle) {
            const Vec3 focus =
                (mode == SceneMode::Play) && playerController.body()
                    ? playerController.body()->position()
                    : flyCamera.camera.position;
            reloadStagedCells(
                mapDungeons.update(makeMapDungeonContext(), focus));
        }
    }
    // Stream cells around the focus; on any ring change,
    // re-run the post-spawn fixups (idempotent snap + NPC refresh).
    if (cellStreamer && activeWorldspace.isValid() && !uiPaused) {
        core::FrameProbe::Scope probe { frameProbe, "cells" };
        const Vec3 focus =
            (mode == SceneMode::Play) && playerController.body()
                ? playerController.body()->position()
                : flyCamera.camera.position;
        // Border crossings spread their spawns — one cell
        // per frame (the initial ring and travels load whole, behind the
        // fade). Fixups are idempotent, re-run per loaded cell.
        if (cellStreamer->update(activeWorldspace, focus.x, focus.z, 2, 3,
                                 /*maxLoads=*/1)) {
            const StreamingContext sctx = makeStreamingContext();
            streaming.snapCellEntities(sctx);
            refreshNpcs(engine->getDevice());
            streaming.refreshNavObstacles(sctx);
        }
    }
    {
        // Bodies follow spawns + mesh residency.
        core::FrameProbe::Scope probe { frameProbe, "colliders" };
        streaming.updateStaticColliders(makeStreamingContext());
    }
    // The sky follows the clock UNCONDITIONALLY — it is presentation, not
    // sim. Gating it on !uiPaused made the wait menu look broken: +8 h
    // from the pause chain landed in gameSeconds, but the world behind
    // the (still open) pause menu kept the stale sun.
    renderer.skySystem().timeOfDay =
        static_cast<f32>(std::fmod(gameClock.gameHours(), 24.0));
    // Map crossing: the focus left the active rect — switch maps through
    // the travel path (veil, background bake if the neighbour is cold).
    // Checked every frame, cheap; never while a warmup or a travel is
    // pending. NOT inside the simPaused gate: the spectator camera flies
    // across lines with the sim paused — only an open menu holds it.
    if (!uiPaused && sandboxActive && sandboxWorld.streamer() &&
        !sandboxWorld.travelPending() &&
        warmup.phase() == WarmupPhase::Idle) {
        const Vec3 at =
            (mode == SceneMode::Play) && playerController.body()
                ? playerController.body()->position()
                : flyCamera.camera.position;
        sandboxWorld.queueCrossing(makeSandboxContext(), at);
    }
    // A queued crossing (the check above, a pass trigger's Lua, the
    // console) executes HERE and only here: the one safe point of the
    // frame, outside any ECS iteration, in every mode. A travel a trigger
    // queues later in this frame waits for this point next frame — the
    // swap tears the world down (the flecs locked-storage rule), so it
    // never runs mid-section.
    // Behind the veil an open menu holds nothing up: a map that lands under
    // the main menu is entered whole before the veil lifts, not after.
    sandboxWorld.queueLandedMap(makeSandboxContext());
    if (sandboxWorld.travelPending() &&
        (!uiPaused || warmup.phase() != WarmupPhase::Idle)) {
        sandboxWorld.runPendingTravel(makeSandboxContext());
    }
}

void LandscapeScene::updateSim(f32 dt) {
    // Interaction prompts + the travel fade state machine.
    interaction.update(dt, makeInteractionContext());
    // The game clock owns time — advancing it stays
    // paused with the sim; tickCharacter gets REAL game-seconds
    // (regen/survival at timescale).
    gameClock.timescale = animateTime ? 720.0f : 12.0f;
    const f64 gameDt = gameClock.advance(renderClockFrozen ? 0.0f : dt);
    if (playerEntity.is_alive()) {
        core::FrameProbe::Scope probe { frameProbe, "charTick" };
        const gameplay::CharacterTickContext tickCtx { derivedStats,
                                                       gameTags,
                                                       gameTuning,
                                                       &combatRng };
        gameplay::tickCharacter(playerEntity, dt, gameDt, tickCtx,
                                playerEquipMods());
    }
    // Gameplay volumes: loaded TriggerVolumes vs
    // actor positions — enter/leave fire the volume's event on the
    // scene bus (quests/dialogue subscribe there) and its Lua snippet
    // through the shared VM. NPC positions are last frame's (they
    // move in updateNpcs, later) — one frame of latency is fine.
    {
        // ONE actor snapshot per frame — the trigger sweep
        // and the faction shout (callForHelp) query it. Hearing
        // stays a per-perceiver sweep (its radius is per-NPC).
        spatialIndex.rebuild(world);
        world::TriggerCallbacks triggerCb;
        triggerCb.events = &eventBus;
        triggerCb.runScript = [this](const str& code, ecs::Entity actor,
                                     ecs::Entity) {
            script::Vm* vm = sceneConsole.vm();
            if (!vm) {
                return;
            }
            script::ScriptContext ctx;
            ctx.entity = actor;
            if (actor.has<gameplay::AttributeSet>()) {
                ctx.attributes =
                    &actor.get_mut<gameplay::AttributeSet>();
            }
            if (actor.has<gameplay::AbilitySystem>()) {
                ctx.abilitySystem =
                    &actor.get_mut<gameplay::AbilitySystem>();
            }
            ctx.buildup = actor.try_get_mut<gameplay::StatusBuildup>();
            ctx.tags = &gameTags;
            ctx.forms = &forms;
            if (const auto result = vm->run(code, ctx); !result.ok) {
                LOG_WARN("Trigger script failed: {}", result.error);
            }
        };
        world::updateTriggerVolumes(world, triggerCb, &spatialIndex);
    }
    // Approach prefetch: nearing a rim warms the neighbour
    // map in the background — the crossing then costs a fade, not
    // a bake. Cheap check every 2 s.
    sandboxWorld.updatePrefetch(makeSandboxContext(), dt,
                                flyCamera.camera.position);
    spiritDirector.applyPendingActions(makeSpiritContext());
    // Spirit sources live in SIM seconds: a spring pours rate x
    // duration whatever the dev time scale. Re-push only on change.
    // Every world: the spirits need the ground, not the sandbox (the
    // water ones need the live sim — checked at the cast).
    {
        const f32 simDt = dt * renderer.waterSystem().simConfig().timeScale;
        vector<u32> stopped;
        if (spiritDirector.tick(simDt, &stopped)) {
            SpiritDirector::stopEmitters(fxSim, stopped);
            pushRuntimeWaterSources();
        }
        fire.update(makeFireContext(), simDt);
    }
}

void LandscapeScene::extractScene() {
    {
        // Everything render() needs from the World is extracted HERE —
        // the render path reads only the snapshot (the Phase-5 seam).
        core::FrameProbe::Scope probe { frameProbe, "extract" };
        snapshot.meshes.clear();
        snapshot.lights.clear();
        snapshot.shadowLights.clear();
        snapshot.waterVolumes.clear();
        snapshot.waterMeshes.clear();
        spiritDirector.extract(snapshot, timeSeconds);
        extractMeshes(world, snapshot);
        resolveMeshMaterials(forms, snapshot);
        buildingGen.appendInstances(snapshot.meshes);
        villageBuildings.appendInstances(snapshot.meshes,
                                         flyCamera.camera.position);
        // Frustum-aware selection (docs/RENDERING.md §5 B1): visible far
        // torches beat near ones behind the camera.
        const platform::Window& window = engine->getWindow();
        const f32 aspect =
            window.height() > 0 ? static_cast<f32>(window.width()) /
                                      static_cast<f32>(window.height())
                                : 16.0f / 9.0f;
        const Mat4 cameraViewProj = flyCamera.camera.viewProj(aspect);
        extractLights(world, flyCamera.camera.position,
                      render::WorldRenderer::kMaxLights, snapshot,
                      &cameraViewProj);
        fire.extractLights(makeFireContext(), snapshot);
        extractWaterVolumes(world, snapshot);
    }
    if (debugCapsule) {
        // Visualize as the residency placeholder box (magenta), stretched
        // to the capsule's stance, standing at the FEET position.
        const Mat4 transform =
            glm::scale(glm::translate(Mat4 { 1.0f }, debugCapsule->position()),
                       Vec3 { 0.9f, 2.25f, 0.9f });
        snapshot.meshes.push_back({ core::Guid {}, core::Guid {}, transform });
    }
}

void LandscapeScene::updateActorsAndFx(f32 dt) {
    // Patrol + graph-driven poses for every Forms-built NPC.
    core::FrameProbe::Scope probe { frameProbe, "npcs" };
    updateNpcs(dt);
    // After the tick mirrored State.Downed / State.Dead, run the
    // follower sweep — protection sync, time-together affinity, the
    // wake (convalescence dismiss) and death edges. A dismiss to a
    // non-resident home despawns the entity: prune the list NOW.
    if (followerController.updateFollowers(makeFollowerContext(), dt)) {
        refreshNpcs(engine->getDevice());
    }
    // Arrows fly with the sim.
    projectileDirector.update(
        dt, ProjectileContext { physics.get(), npcDirector.npcs(),
                                playerEntity, playerController.body(),
                                gameTags, derivedStats, gameTuning,
                                eventBus, &fxDirector.cues(),
                                &combatRng,
                                sceneConsole.godMode() });
    // The particle sim advances with the world (paused sim =
    // frozen sparks, like everything else).
    fxSim.update(dt);
    // The kill-z floor (WorldspaceForm.killZ) — falling out
    // of the world is an outright death through the NORMAL pipeline
    // (an outright kill), never a teleport-back. The sweep itself
    // is headless in world/scene/KillZ; the scene only
    // resolves the worldspace's killZ (fallback = the Form's own
    // default, never a re-hardcoded literal) and gates the player.
    f32 killZ = world::WorldspaceForm {}.killZ;
    if (const data::Form* space = forms.get(activeWorldspace)) {
        const reflect::TypeInfo* type = forms.typeOf(activeWorldspace);
        if (type &&
            type->isA(world::WorldspaceForm::staticTypeInfo().id)) {
            killZ = static_cast<const world::WorldspaceForm*>(space)
                        ->killZ;
        }
    }
    const bool sweepPlayer = mode == SceneMode::Play &&
                             playerController.body() &&
                             !sceneConsole.godMode();
    world::enforceKillZ(world, killZ, gameTags, derivedStats,
                        gameTuning,
                        sweepPlayer ? ecs::Entity {} : playerEntity);
    // Every blow of the frame has landed: a fall decides the player's
    // fate, a death takes the game to the death screen.
    playerDefeat.update(dt, makePlayerDefeatContext());
    // Floating props ride the same water the swimmer feels
    // (world/scene/Floaters — kinematic v1): the unified query,
    // so a floater bobs on a sim spread and dries with it.
    if (policy().hasWaterBodies && waterBodies) {
        const render::terrain::WaterQuery waterQuery = makeWaterQuery();
        world::updateFloaters(
            world, dt, timeSeconds,
            [&waterQuery](const Vec3& at) {
                return render::terrain::waterSurfaceQuery(
                    waterQuery, at.x, at.z, at.y);
            },
            [&waterQuery, this](const Vec3& at) {
                // The current, and the wind's share: a crate
                // drifts downwind across a still pond.
                return render::terrain::waterFlowQuery(
                    waterQuery, at.x, at.z, at.y) +
                       spiritDirector.wind().windAt(at.x, at.z) *
                           SpiritDirector::kFloaterWindDrift;
            });
    }
}

void LandscapeScene::updateAmbientAndAudio(f32 dt) {
    // Shake decay + the transient camera offset (removed first
    // each frame, so paused sims and fly cameras never accumulate it).
    fxDirector.update(dt, flyCamera);
    ambientFx.update(makeAmbientFxContext()); // torches, river heads, falls within reach
    fire.applyIgniters(makeFireContext(), dt);
    // Reap finished one-shots; the listener rides the camera.
    audioSystem.update(dt);
    audioSystem.setListener(flyCamera.camera.position,
                            flyCamera.camera.forward());
}

void LandscapeScene::extractFx() {
    // Live particles -> POD batches; the ALPHA batch is sorted
    // far-to-near around the camera (additive needs no order).
    snapshot.fxAlpha.clear();
    snapshot.fxAdditive.clear();
    snapshot.fxFlames.clear();
    snapshot.fxHaze.clear();
    snapshot.fxTrails.clear();
    snapshot.flameSheet = {};
    fxSim.forEachRaw([&](const fx::Particle& p, f32 t) {
        if (p.haze) {
            // Seed, age and strength (the alpha ramp) for the shimmer.
            snapshot.fxHaze.push_back(
                { Vec4 { p.position, glm::mix(p.sizeStart, p.sizeEnd, t) },
                  Vec4 { p.seed, t, glm::mix(p.colorStart.a, p.colorEnd.a, t), 0.0f },
                  Vec4 { 0.0f }, Vec4 { 0.0f } });
            return;
        }
        if (p.flame) {
            if (snapshot.fxFlames.empty() && p.texture != core::Guid {}) {
                snapshot.flameSheet = { p.texture,
                                        static_cast<f32>(p.flipbookColumns),
                                        static_cast<f32>(p.flipbookRows),
                                        p.flipbookFps, p.flipbookAspect };
            }
            // Tint (core colour), age, lifetime and seed for the shader;
            // the outer colour feeds the procedural tongue.
            snapshot.fxFlames.push_back(
                { Vec4 { p.position, glm::mix(p.sizeStart, p.sizeEnd, t) },
                  Vec4 { Vec3 { p.colorStart }, t },
                  Vec4 { Vec3 { p.colorEnd }, p.seed },
                  Vec4 { p.lifetime, 0.0f, 0.0f, 0.0f } });
            return;
        }
        (p.additive ? snapshot.fxAdditive : snapshot.fxAlpha)
            .push_back({ Vec4 { p.position, glm::mix(p.sizeStart, p.sizeEnd, t) },
                         glm::mix(p.colorStart, p.colorEnd, t),
                         Vec4 { 0.0f }, Vec4 { 0.0f } });
    });
    {
        const Vec3 eye = flyCamera.camera.position;
        const auto farToNear = [&](const render::FxInstance& a,
                                   const render::FxInstance& b) {
            const Vec3 da = Vec3 { a.positionSize } - eye;
            const Vec3 db = Vec3 { b.positionSize } - eye;
            return glm::dot(da, da) > glm::dot(db, db);
        };
        std::sort(snapshot.fxAlpha.begin(), snapshot.fxAlpha.end(), farToNear);
        std::sort(snapshot.fxFlames.begin(), snapshot.fxFlames.end(), farToNear);
    }
    // The skinned extract runs AFTER the NPC update so the packet
    // carries this frame's pose (paused sim: the last pose, still valid).
    snapshot.skinned.clear();
    const size_t firstWeapon = snapshot.meshes.size();
    npcDirector.extract(snapshot);
    projectileDirector.extract(snapshot); // Arrows in flight/planted
    resolveMeshMaterials(forms, snapshot, firstWeapon);
    characterBench.extract(snapshot);
}

void LandscapeScene::extractViewmodel() {
    // The first-person viewmodel — the player's sword
    // rides the simulated swing socket (guard pose bottom-right when
    // Idle; the LMB swing sweeps it right-to-left along the same arc the
    // hit test travels). Socket constants live in swingSocketLocal
    // [cpp-tuning: dev visual pass].
    if (!(mode == SceneMode::Play && playerWeapon &&
          playerEntity.is_alive() && playerController.weaponDrawn())) {
        return;
    }
    const render::Camera3D& cam = flyCamera.camera;
    const Vec3 fwd = cam.forward();
    const Vec3 right = cam.right();
    const Vec3 up = glm::normalize(glm::cross(right, fwd));
    const Mat4 basis { Vec4 { right, 0.0f }, Vec4 { up, 0.0f },
                       Vec4 { -fwd, 0.0f },
                       Vec4 { 0.0f, 0.0f, 0.0f, 1.0f } };
    // The viewmodel shows the EQUIPPED weapon (loot a club, equip
    // it, see it) — the swing's weapon while one is in flight, the
    // scene fallback only without any equipment.
    // Bare hands show nothing (the Fists have no model).
    const data::WeaponForm* shown =
        playerController.swingWeapon()
            ? playerController.swingWeapon()
            : wieldedWeapon(forms, playerEntity, playerWeapon);
    if (!shown || shown == fistsWeapon) {
        return;
    }
    const data::WeaponForm& weapon = *shown;
    const gameplay::SwingTiming timing = gameplay::swingTimingOf(weapon);
    const auto& swing = playerEntity.get<gameplay::MeleeSwing>();
    // In the animated hand where the body is drawn, and only once that hand
    // has it. Otherwise (no character base on this machine) on the simulated
    // socket: a raised guard shows the parry pose, a swing its arc.
    if (playerBody.handEmpty()) {
        return;
    }
    const std::optional<Mat4> inHand = playerBody.weaponSocketFromEye();
    const Mat4 pose =
        inHand ? *inHand
               : basis * (swing.guardSeconds >= 0.0f
                              ? gameplay::guardSocketLocal()
                              : gameplay::swingSocketLocal(swing, timing));
    // Everything here is placed from the eye (MeshInstance::fromEye).
    const auto hold = [&](const core::Guid& model, const core::Guid& material,
                          const Mat4& fromEye) {
        snapshot.meshes.push_back(
            { model, material,
              glm::translate(Mat4 { 1.0f }, cam.position) * fromEye });
        render::RenderSnapshot::MeshInstance& held = snapshot.meshes.back();
        held.giOccluder = false; // viewmodel (see seam)
        held.fromEye = true;
        held.eyeTransform = fromEye;
    };
    WeaponVisual visual = weaponVisual(weapon);
    // The bow bends as it is drawn: one mesh per step of the way. A mod's own
    // model stays as it is made.
    const f32 charge = playerController.bowCharge();
    if (visual.model == bowMeshGuid()) {
        visual.model = bowMeshGuid(
            bowStep(inHand ? playerBody.stringPull() : charge));
    }
    const size_t first = snapshot.meshes.size();
    hold(visual.model, visual.material, pose);
    if (inHand) {
        if (const std::optional<Mat4> arrow = playerBody.arrowFromEye()) {
            hold(arrowMeshGuid(), weaponSteelGuid(), *arrow);
        }
    }
    resolveMeshMaterials(forms, snapshot, first);
    // Without the body, a nocked arrow rides the viewmodel and slides BACK
    // with the charge — Rx(-90°) turns the +Y shaft toward -Z (the aim
    // direction).
    if (!inHand && charge >= 0.0f) {
        const Mat4 arrowLocal =
            glm::translate(Mat4 { 1.0f },
                           Vec3 { 0.13f, -0.30f,
                                  -0.42f + charge * 0.22f }) *
            glm::rotate(Mat4 { 1.0f }, glm::radians(-90.0f),
                        Vec3 { 1.0f, 0.0f, 0.0f });
        hold(arrowMeshGuid(), core::Guid {}, basis * arrowLocal);
    }
}

void LandscapeScene::updateAtmosphere(f32 dt) {
    // Wind phase integrates the CURRENT strength: speed changes bend the
    // drift/sway smoothly instead of teleporting the pattern.
    const f32 blown = renderClockFrozen
                          ? 0.0f
                          : dt * glm::max(atmos.windStrength, 0.05f);
    windTime += blown;
    windDrift += render::terrain::windDirectionFromDegrees(
                     atmos.windDirectionDeg) *
                 blown;
    // Weather crossfade (owned by WeatherController): slides `atmos` from the
    // captured start state to the selected weather over its duration.
    weather.update(atmos, dt);
    spiritDirector.updateWindHold(makeSpiritContext(), dt);
}

void LandscapeScene::updateInput(f32 dt, bool uiPaused) {
    // Mode switching lives with the F2/F3 hotkeys (drawn overlay); Play is
    // home. Nothing to toggle here anymore.
    if (uiPaused || uiPadConsumedA || uiPadConsumedB) {
        // A modal screen owns the input; cameras and player hold still.
        // A pad edge the UI consumed keeps its button until the
        // physical release — otherwise closing a menu with B would
        // tap-dodge, and activating with A would jump, the same frame.
    } else if (sceneConsole.visible()) {
        // The dev console owns the keyboard; the player / camera hold still
        // (so WASD types instead of walking) while the sim keeps ticking.
    } else if ((mode == SceneMode::Play) && rideController.mounted()) {
        // THE contained hook: while mounted the
        // capsule is destroyed, so the ride runs INSTEAD of the player
        // update (PlayerController itself is untouched; on foot the
        // branch below is byte-identical to before).
        rideController.update(dt, makeRideContext());
    } else if ((mode == SceneMode::Play) && playerController.body()) {
        playerController.update(dt, makePlayerContext());
        // A killer coming for the fallen player takes the view.
        playerDefeat.steerLook(flyCamera.camera, gameTuning);
        // Latent ability scripts (wait(t) between two jets): the
        // scheduler advances here, outside any ECS iteration, and its
        // world actions only queue for the safe point.
        if (script::Vm* vm = sceneConsole.vm()) {
            vm->tickCoroutines(dt);
        }
        spiritDirector.update(makeSpiritContext(), dt);
        scriptCastSeconds = glm::max(scriptCastSeconds - dt, 0.0f);
        // The wheel or two keys cycle the spell book (draft UI, no screen
        // open — a modal owns the wheel through the UI system).
        if (!screenStack.modalOpen()) {
            const platform::Input& input = engine->getInput();
            const f32 wheel = input.wheelDelta();
            if (wheel > 0.0f ||
                actionMap.pressed(input, InputAction::SpellPrevious)) {
                spiritDirector.cycleSpell(-1);
            } else if (wheel < 0.0f ||
                       actionMap.pressed(input, InputAction::SpellNext)) {
                spiritDirector.cycleSpell(1);
            }
        }
    } else {
        // Don't steal the mouse from ImGui: clicking a panel must not
        // mouselook. Spectator AND Edit look only while RMB -- or Alt+LMB,
        // the macOS-trackpad equivalent -- is held (the cursor stays
        // free by default in both, for the panels/buttons);
        // only the no-capsule Play fallback
        // keeps continuous mouselook.
        const bool play = mode == SceneMode::Play;
        // Alt frees the cursor mid-look, but ONLY under continuous
        // mouselook: that is the one path where allowCapture is read every
        // frame, so it was never doing anything anywhere else. In
        // Spectator/Edit the cursor is already free by default and Alt is
        // now the look ARM (Alt+LMB) -- vetoing capture here would make the
        // new binding unusable.
        const bool freeMouse = play && ImGui::GetIO().KeyAlt;
        const bool allowCapture =
            !ImGui::GetIO().WantCaptureMouse && !freeMouse;
        const auto trigger =
            play ? render::FlyCamera::LookTrigger::Always
                 : render::FlyCamera::LookTrigger::RightOrAltLeft;
        flyCamera.update(engine->getInput(), engine->getWindow(), dt,
                         allowCapture, trigger);
    }
    if (cameraDrift != Vec2 { 0.0f }) { // console `drift`
        flyCamera.camera.yaw += glm::radians(cameraDrift.x) * dt;
        flyCamera.camera.position +=
            flyCamera.camera.forward() * (cameraDrift.y * dt);
    }
    // (Time-of-day now advances through the game clock, in updateSim.)
}

void LandscapeScene::enterPlayMode(const Vec3* feet) {
    if (!physics) {
        return;
    }
    // Sandbox: the spawn is not FINAL until the warmup validated it on
    // the baked world — dropping the capsule now would land it on the
    // analytic guess (possibly at the bottom of a lake the bake creates
    // there). The machine enters play the moment the spawn is placed. A
    // saved position is exact already and never waits.
    if (!feet && sandboxActive && warmup.spawnPending()) {
        warmup.deferPlayEntry();
        return;
    }
    Vec3 spawn;
    if (feet) {
        // The saved feet, lifted the travel pattern's 0.25 m.
        spawn = *feet + Vec3 { 0.0f, 0.25f, 0.0f };
    } else {
        // Under the camera, feet grounded on the height function (+0.5 m
        // so a slope never pins the spawn into the field).
        spawn = flyCamera.camera.position;
        spawn.y = render::terrain::height(terrainParams, spawn.x,
                                          spawn.z) +
                  0.5f;
    }
    playerController.spawnBody(*physics, spawn);
    mode = SceneMode::Play;
    // Play owns the keyboard: drop any lingering ImGui nav focus. With
    // NavEnableKeyboard, WantCaptureKeyboard stays true as long as a panel
    // holds nav focus (one click in the Edit-mode panels is enough), and the
    // captured mouse makes clicking the void to release it impossible — so
    // Escape/I/T/J went dead after an F3 round-trip.
    ImGui::SetWindowFocus(nullptr);
    engine->getWindow().setRelativeMouseMode(true);
    screenStack.show("hud"); // the HUD overlay lives with Play mode
}

void LandscapeScene::exitPlayMode() {
    mode = SceneMode::Spectator;
    // Leaving Play while mounted just releases the mount (no body to
    // tear down; re-entering Play spawns the capsule under the camera).
    rideController.reset();
    playerController.destroyBody();
    engine->getWindow().setRelativeMouseMode(false);
    screenStack.close("hud");
    // The camera stays where the player stood — Fly resumes from there.
}

// THE mode transition (one mode REPLACES the
// other — every switch funnels here, hotkeys, menu resume, save load,
// boot and teardown alike, and the per-mode side effects live in the two
// flat switches below, not in nested ifs at the call sites).
void LandscapeScene::restoreMode(SceneMode target, const Vec3* feet) {
    if (mode == target) {
        return;
    }
    // Leave the current mode.
    switch (mode) {
    case SceneMode::Play:
        exitPlayMode(); // tears down the capsule, frees the mouse, hides HUD
        break;
    case SceneMode::Edit:
        sceneEditor.deselect();
        break;
    case SceneMode::Spectator:
        break;
    }
    // Enter the target.
    switch (target) {
    case SceneMode::Play:
        if (sceneConsole.visible()) {
            // Play starts CLEAN: an open console would keep the keyboard
            // focus and eat WASD while the mouse is captured (the
            // "cannot get back into the game" trap) — ` reopens it.
            sceneConsole.toggle(true);
        }
        worldPlayed = true;
        enterPlayMode(feet); // spawns the capsule, grabs the mouse, shows HUD
        break;
    case SceneMode::Spectator:
        mode = SceneMode::Spectator;
        // Spectator flies like Edit: free cursor (LMB-look), no console.
        engine->getWindow().setRelativeMouseMode(false);
        if (sceneConsole.visible()) {
            sceneConsole.toggle(false);
        }
        break;
    case SceneMode::Edit:
        mode = SceneMode::Edit;
        if (!sceneConsole.visible()) {
            sceneConsole.toggle(false); // Edit opens the console by default
        }
        break;
    }
}

void LandscapeScene::beginPlay(BootMode boot) {
    // The world pick flips BEFORE the capsule spawns (the sandbox also
    // moves the start point to generated land); restoreMode no-ops when
    // Play is already the mode.
    setSandboxMode(boot == BootMode::Sandbox);
    screenStack.closeAll();
    restoreMode(SceneMode::Play);
}

// --- The world kind --------------------------------------------------------

// The single decider. An interior wins over the exterior identity; the
// exterior identity (the sandbox map or the authored cells) is remembered
// by sandboxActive and comes back the moment the interior is left.
void LandscapeScene::decideWorldKind() {
    if (interiorMode) {
        activeWorld = WorldKind::Interior;
    } else {
        activeWorld = sandboxActive ? WorldKind::SandboxMap
                                    : WorldKind::AuthoredCells;
    }
    activePolicy = worldPolicy(activeWorld);
}

// --- The level editor -------------------------------------------------------

// mouseRayDirection / pickEntity / groundUnderMouse moved to SceneEditor.

// --- Terrain sculpt (extracted to TerrainSculptTool) ---------------

// The scene half of the sculpt contract: read access to the terrain height /
// current overlay, plus the publish side effects the tool can't own — swap the
// immutable overlay in, rebuild terrain/scatter/collision, invalidate occlusion
// and re-snap cell entities. Rebuilt each frame (cheap: refs + one closure).
void LandscapeScene::placeStartCamera() {
    // Sandbox: the probed generated start (a stable spot per seed — the
    // player expects to come back to the SAME place across sessions).
    if (sandboxActive && sandboxWorld.spawnValid()) {
        flyCamera.camera.position =
            sandboxWorld.spawn() +
            Vec3 { 0.0f, gameTuning.feel.eyeHeight + 1.0f, 0.0f };
        if (!sandboxWorld.keepHeading()) {
            flyCamera.camera.pitch = -0.12f;
            flyCamera.camera.yaw = core::kPi;
        }
        return;
    }
    // Story: start beside the NPC (slightly above, looking at it) — never
    // inside the terrain: the spot is grounded on the SAME height function
    // the mesh uses. Fallback: safely above the demo area.
    if (!npcDirector.npcs().empty()) {
        const Vec3 characterSpot = npcDirector.characterSpot();
        flyCamera.camera.position = characterSpot + Vec3 { 2.5f, 2.0f, 7.0f };
        const Vec3 look = glm::normalize(characterSpot +
                                         Vec3 { 0.0f, 0.5f, 0.0f } -
                                         flyCamera.camera.position);
        // Title backdrop faces AWAY from the character spot:
        // the vista behind, not the character close-up.
        flyCamera.camera.yaw = std::atan2(look.x, -look.z) + core::kPi;
        flyCamera.camera.pitch = -std::asin(look.y);
    } else {
        const f32 ground = render::terrain::height(terrainParams, 32.0f,
                                                   400.0f);
        flyCamera.camera.position = { 32.0f, ground + 30.0f, 400.0f };
        flyCamera.camera.pitch = -0.30f;
        flyCamera.camera.yaw = core::kPi; // opposite of the old default
    }
}

void LandscapeScene::setSandboxMode(bool enable) {
    if (enable == sandboxActive) {
        return;
    }
    sandboxActive = enable;
    decideWorldKind(); // the exterior identity changed
    if (enable) {
        auto sandboxClock = std::chrono::steady_clock::now();
        const auto sandboxLap = [&](const char* name) {
            const auto now = std::chrono::steady_clock::now();
            LOG_INFO("Load: sandbox {} {:.1f} ms", name,
                     std::chrono::duration<f64, std::milli> { now - sandboxClock }
                         .count());
            sandboxClock = now;
        };
        // The stage-0 networks read/written next to the map caches.
        render::terraingen::setMasterNetworkCacheDirs(
            &SandboxWorldController::cacheRoot);
        // Sandbox world: the bounded generated map. The analytic macro
        // becomes the fallback (far silhouettes agree with future
        // tiles); the streamer bakes/caches slices around the player
        // and publishes them through publishTiles.
        sandboxWorld.applyMap(makeSandboxContext(), 0, 0);
        sandboxLap("apply map world");
        // Park the terrain/grass/vegetation rings until the first tile
        // publishes: chunks meshed against the empty base are ALL remeshed
        // on publish — double work that competed with the bakes for
        // workers and stretched the loading gate.
        renderer.setStreamingHold(true);
        sandboxWorld.setSpawn(sandboxWorld.probeSpawn(makeSandboxContext()));
        sandboxLap("spawn probe");
        // The warmup machine bakes the ring at the probed spawn, then
        // validates it ONCE on the final baked+water world.
        warmup.arm(makeWarmupContext(), sandboxWorld.spawn(), true, false);
        sandboxLap("arm warmup");
    } else {
        sandboxWorld.restoreAuthoredWorld(makeSandboxContext());
    }
    sandboxWorld.setKeepHeading(false);
    placeStartCamera();
    streaming.snapCellEntities(makeStreamingContext());
}

// Bundle the bounded-map world's systems for SandboxWorldController this
// call — references into the scene, the shared publish layers, and the
// scene actions it fires as closures. Rebuilt each call (cheap: refs +
// scalars). See SandboxContext.
SandboxContext LandscapeScene::makeSandboxContext() {
    return SandboxContext {
        renderer,
        terrainParams,
        forms,
        assetDb,
        tuning,
        engine->getJobSystem(),
        physics.get(),
        terrainCollision,
        vegCollision,
        terrainBase,
        waterBodies,
        activeSnowLine,
        sandboxActive,
        [this] { return makeMapBakeParams(); },
        // The map changed under the world: the gestures die with it, the
        // escapes and the fx too; this map's springs enter the sim.
        [this] {
            interiorEscapes.clear();
            resetWorldFx(SpiritDirector::ResetReason::MapChanged);
        },
        [this] { placeStartCamera(); },
        [this] { streaming.snapCellEntities(makeStreamingContext()); },
        // Same mechanism as performTravel: respawn the capsule, bring
        // the party along.
        [this](const Vec3& spawn) {
            if (playerController.body()) {
                playerController.spawnBody(
                    *physics, spawn + Vec3 { 0.0f, 0.25f, 0.0f });
                followerController.repositionActiveFollowers(
                    makeFollowerContext(), spawn);
            }
        },
        [this](const Vec3& target, f32 minSeconds, f32 spawnSearchRadius) {
            warmup.arm(makeWarmupContext(), target, true, false, minSeconds,
                       spawnSearchRadius);
        },
    };
}

// Bundle the warmup's systems for WarmupController this call — references
// into the scene, the camera/mode scalars, and the scene actions it fires
// as closures. Rebuilt each call (cheap: refs + scalars). See
// WarmupContext.
WarmupContext LandscapeScene::makeWarmupContext() {
    return WarmupContext {
        sandboxWorld.streamer(),
        renderer,
        meshCache.get(),
        materialTextures.get(),
        screenStack,
        uiSystem,
        uiCreated,
        flyCamera.camera.position,
        /*spectatorMode=*/mode == SceneMode::Spectator,
        policy(),
        // PlaceSpawn: validate the spawn ONCE on the final baked ground.
        [this](f32 spawnSearchRadius) -> Vec3 {
            sandboxWorld.finalizeSpawn(makeSandboxContext(),
                                       spawnSearchRadius);
            // A traveler's capsule was spawned on the FALLBACK height
            // (the slices were not published yet): re-seat it on the
            // baked ground — the 64 m fallback's error on a slope left
            // it under the real terrain (the fall-through on arrival).
            const Vec3 spawn = sandboxWorld.spawn();
            if (mode == SceneMode::Play && playerController.body()) {
                playerController.spawnBody(
                    *physics, spawn + Vec3 { 0.0f, 0.25f, 0.0f });
                followerController.repositionActiveFollowers(
                    makeFollowerContext(), spawn);
            }
            return spawn;
        },
        // The deferred main-menu "Play" click, once the spawn is final.
        [this] { restoreMode(SceneMode::Play); },
        // The veil is gone: the scripted "Enter the world" click — the
        // same body as the main menu's play-story / play-sandbox.
        [this] {
            if (worldChanged) {
                worldChanged = false;
                interaction.say(texts.get("world.changed"), 9.0f);
            }
            if (newGamePending) {
                newGamePending = false;
                if (!openCharacterCreator(BootMode::Sandbox)) {
                    beginPlay(BootMode::Sandbox);
                }
            }
            if (bootPlayPending) {
                bootPlayPending = false;
                beginPlay(bootMode);
                if (bootQuitSeconds > 0.0f) {
                    bootQuitClock = bootQuitSeconds;
                }
                if (!bootDungeonLine.empty()) {
                    bootConsoleLines.push_back("wait 2");
                    bootConsoleLines.push_back(bootDungeonLine);
                    bootDungeonLine.clear();
                }
                if (const char* lines = std::getenv("MEADOWS_BOOT_CONSOLE");
                    lines && !bootConsoleRead) {
                    bootConsoleRead = true;
                    std::istringstream in { lines };
                    for (str line; std::getline(in, line, ';');) {
                        bootConsoleLines.push_back(line);
                    }
                    runBootConsole(0.0f);
                }
            }
        },
        [this] { syncScreens(); },
    };
}

SculptContext LandscapeScene::makeSculptContext() {
    return SculptContext {
        terrainParams,
        heightPatches.get(),
        forms,
        *levelEditor,
        [this](std::shared_ptr<render::HeightPatches> next,
               const std::vector<u64>& changed, bool commit) {
            // Show the new heights immediately: swap the live overlay and queue
            // a terrain re-mesh of just the changed chunks (deferred to the
            // safe point in render(), seamless swap). This runs every preview
            // frame during a stroke. Whoever stands where the ground rises
            // is thrown by the swap itself.
            throwActorsOnGroundRise(
                [&] { terrainParams.patches = next; }, changed);
            renderer.requestRemesh(changed);
            // The live water sim re-samples its ground on the next
            // step job — the water reacts DURING the stroke (the From
            // Dust terraforming loop).
            renderer.waterSystem().notifySimGroundChanged();
            if (!commit) {
                return; // live preview: terrain only, no heavy churn
            }
            // Stroke release — the permanent publish: the overlay becomes the
            // committed one, grass/veg re-scatter onto the new heights, and
            // collision / cell snap rebuild.
            heightPatches = next;
            spellTouchedChunks.insert(changed.begin(), changed.end());
            renderer.requestRescatter(changed);
            renderer.invalidateOcclusion();
            SandboxWorldController::rebuildCollision(makeSandboxContext(),
                                                     /*onlyIfBuilt=*/false);
            streaming.snapCellEntities(makeStreamingContext());
        }
    };
}

// Bundle the editor's systems for SceneEditor this frame — references into the
// scene plus the sculpt sub-contract. Rebuilt each frame (cheap: refs + one
// closure). SceneEditor owns the editor state and the interaction/UI.
EditorContext LandscapeScene::makeEditorContext() {
    return EditorContext {
        flyCamera,       world,           *meshCache,
        worldKind() == WorldKind::Interior,
        terrainParams,  forms,           *levelEditor,    activeWorldspace,
        worldModel,      categories,      *cellLoader,     *cellStreamer,
        spawner,         makeSculptContext(),
        GenContext {
            forms,
            *levelEditor,
            &engine->getJobSystem(),
            flyCamera.camera.position,
            makeMapBakeParams(),
            // The map section only makes sense over the sandbox map
            // world (the streamer's cache is the shared ground truth).
            terrainParams.sandbox
                ? SandboxWorldController::cacheRoot(tuning.terrainSeed)
                : std::filesystem::path {},
            &genTuning,
            [this] { genTuningApplyRequested = true; },
            [this](const str& preset) { saveGenTuningFile(preset); },
            [this](const str& preset) { return loadGenTuningFile(preset); },
            platform::executableDir() / "data" / "mods" /
                "terrain-gen-presets",
        },
        makeDungeonGenContext(),
    };
}

render::terraingen::TileBakeParams
LandscapeScene::makeMapBakeParams() const {
    // ONE mapping shared with the cooker and the tests: the two tuning
    // records -> the bake params (borders on).
    return makeTerrainBakeParams(tuning, genTuning, &forms);
}

// The pupitre files: the overlay the plugin stack loads at boot
// (data/mods/terrain-gen.toml), or a named preset (the dev's A/B).
void LandscapeScene::saveGenTuningFile(const str& preset) {
    const auto mods = platform::executableDir() / "data" / "mods";
    const std::filesystem::path path =
        preset.empty() ? mods / "terrain-gen.toml"
                       : mods / "terrain-gen-presets" / (preset + ".toml");
    const str pluginName =
        preset.empty() ? str { "terrain-gen" } : "terrain-gen-preset-" + preset;
    saveTerrainGenTuning(genTuning, path, formTypes, pluginName.c_str());
}

bool LandscapeScene::loadGenTuningFile(const str& preset) {
    const auto path = platform::executableDir() / "data" / "mods" /
                      "terrain-gen-presets" / (preset + ".toml");
    return loadTerrainGenTuning(path, formTypes, genTuning);
}

DungeonGenContext LandscapeScene::makeDungeonGenContext() {
    return DungeonGenContext {
        forms,
        *levelEditor,
        worldModel,
        assetDb,
        activeWorldspace,
        &engine->getJobSystem(),
        tuning.terrainSeed,
        flyCamera.camera.position,
        glm::degrees(-flyCamera.camera.yaw),
    };
}

MapDungeons::Context LandscapeScene::makeMapDungeonContext() {
    char mapName[48];
    std::snprintf(mapName, sizeof(mapName), "%u_map_%d_%d",
                  tuning.terrainSeed, sandboxWorld.mapX(), sandboxWorld.mapZ());
    return MapDungeons::Context {
        *meshCache,
        forms,
        formTypes,
        worldModel,
        assetDb,
        terrainParams,
        overworldHandle,
        &engine->getJobSystem(),
        platform::executableDir() / "dungeon-cache" / mapName,
        [this](f32 x, f32 z) {
            // The disc a way in is settled within, slice lines included.
            const TerrainBakeStreamer* streamer = sandboxWorld.streamer();
            constexpr f32 kReach = 144.0f;
            return streamer && streamer->publishedAt(x, z) &&
                   streamer->publishedAt(x - kReach, z - kReach) &&
                   streamer->publishedAt(x + kReach, z - kReach) &&
                   streamer->publishedAt(x - kReach, z + kReach) &&
                   streamer->publishedAt(x + kReach, z + kReach);
        },
        [this](f32 x, f32 z) {
            return waterBodies &&
                   render::terrain::waterDepthAt(
                       *waterBodies, x, z,
                       render::terrain::height(terrainParams, x, z)) > 0.02f;
        },
    };
}

void LandscapeScene::reloadStagedCells(const vector<data::FormHandle>& cells) {
    bool reloaded = false;
    for (const data::FormHandle cell : cells) {
        reloaded = cellStreamer->reload(cell) || reloaded;
    }
    if (reloaded) {
        const StreamingContext sctx = makeStreamingContext();
        streaming.snapCellEntities(sctx);
        refreshNpcs(engine->getDevice());
        streaming.refreshNavObstacles(sctx);
    }
}

PlayerBodyContext LandscapeScene::makePlayerBodyContext() {
    return PlayerBodyContext {
        engine->getDevice(),
        forms,
        assetDb,
        npcDirector.characters(),
        playerLook ? &*playerLook : nullptr,
        [this](const core::Guid& asset) {
            return npcDirector.rig(assetDb, asset);
        },
        gameTuning.feel.eyeHeight,
    };
}

// The camera the frame is drawn from: the player's, moved by what his body
// does. A copy — aim, hits and mouse look never see it.
render::Camera3D LandscapeScene::pictureCamera() const {
    render::Camera3D camera = flyCamera.camera;
    if (mode == SceneMode::Play) {
        const Vec3 felt =
            playerBody.eyeMotion() * gameTuning.feel.attackCameraMotion;
        camera.pitch = glm::clamp(camera.pitch + felt.x, -1.55f, 1.55f);
        camera.yaw += felt.y;
        camera.roll = felt.z;
    }
    return camera;
}

// The body follows the capsule and the camera, and plays what the swing
// says. Runs right after they moved; the player's own update of the next
// frame reads the blade.
void LandscapeScene::updatePlayerBody(f32 dt) {
    PlayerBody::Frame frame;
    frame.visible = mode == SceneMode::Play && playerController.body() &&
                    playerEntity.is_alive() &&
                    playerBody.ensure(makePlayerBodyContext());
    if (frame.visible) {
        frame.feet = playerController.body()->position();
        frame.eye = flyCamera.camera.position;
        frame.velocity = playerController.smoothedVelocity();
        frame.grounded = playerController.body()->onGround();
        frame.jumping = playerController.jumping();
        frame.bentLow = playerController.bentLow();
        frame.stanceEyeHeight = playerController.stanceEyeHeight();
        frame.standingEyeHeight = gameTuning.feel.eyeHeight;
        frame.physics = physics.get();
        frame.yaw = flyCamera.camera.yaw;
        frame.pitch = flyCamera.camera.pitch;
        frame.eyeHeight =
            flyCamera.camera.position.y - frame.feet.y -
            playerController.headShift().y; // crouch included
        frame.headShift = playerController.headShift();
        const data::WeaponForm* weapon =
            playerController.swingWeapon()
                ? playerController.swingWeapon()
                : wieldedWeapon(forms, playerEntity, playerWeapon);
        const bool drawn = playerController.weaponDrawn() && weapon &&
                           weapon != fistsWeapon;
        frame.weapon = drawn ? weapon : nullptr;
        frame.carry = playerController.carry();
        if (weapon && weapon->projectileSpeed > 0.0f) {
            frame.pull = playerController.bowCharge();
            frame.nocking = playerController.sinceLoose() < 0.0f
                                ? -1.0f
                                : playerController.sinceLoose() /
                                      glm::max(weapon->nockSeconds, 1.0e-3f);
            frame.arrow = playerController.hasArrow();
        }
        playerBody.wield(makePlayerBodyContext(), frame.weapon);
        frame.trail = gameTuning.feel.bladeTrail;
        if (playerEntity.has<gameplay::MeleeSwing>()) {
            frame.swing = &playerEntity.get<gameplay::MeleeSwing>();
        }
        if (weapon) {
            frame.timing = gameplay::swingTimingOf(*weapon);
        }
    }
    playerBody.update(frame, dt);
    for (u32 left = playerBody.takeSteps(); left > 0; --left) {
        gameplay::Event step;
        step.kind = gameplay::eventKind(gameplay::events::AnimEvent);
        step.source = playerEntity;
        step.name = world::kFootstepEvent;
        eventBus.dispatch(step);
    }
}

CharacterBenchContext LandscapeScene::makeCharacterBenchContext() {
    return CharacterBenchContext {
        engine->getDevice(),
        forms,
        assetDb,
        npcDirector.characters(),
        [this] { return flyCamera.camera.position; },
        [this] { return flyCamera.camera.forward(); },
        [this](const Vec3& eye, const Vec3& target) {
            if (mode == SceneMode::Play) {
                restoreMode(SceneMode::Spectator);
            }
            const Vec3 look = glm::normalize(target - eye);
            flyCamera.camera.position = eye;
            flyCamera.camera.yaw = std::atan2(look.x, -look.z);
            flyCamera.camera.pitch = std::asin(look.y);
        },
        [this](f32 x, f32 z) {
            return render::terrain::height(terrainParams, x, z);
        },
        [this](const str& line) { sceneConsole.execute(line); },
        [this]() -> const world::CharacterDraft* {
            // Another game's character is no model for the new one.
            return playerLook && !worldAhead.active() ? &*playerLook
                                                      : nullptr;
        },
        [this](const world::CharacterDraft& draft) {
            playerLook = draft;
            playerBody.invalidate();
        },
    };
}

ChargenScreenContext LandscapeScene::makeChargenScreenContext() {
    return ChargenScreenContext {
        uiSystem,
        screenStack,
        texts,
        characterBench,
        makeCharacterBenchContext(),
        [this](bool accepted) {
            if (worldAhead.active()) {
                worldAhead.end();
                gameAhead.skipCreator = true;
                if (accepted) {
                    gameAhead.look = characterBench.draft();
                }
                characterBench.close(makeCharacterBenchContext());
                newGame = std::move(gameAhead);
                saveController.requestRestart();
                return;
            }
            if (accepted) {
                playerLook = characterBench.draft();
                playerBody.invalidate();
            }
            characterBench.close(makeCharacterBenchContext());
            beginPlay(chargenBoot);
        },
    };
}

void LandscapeScene::startNewGame(const NewGame& game) {
    screenStack.closeAll();
    // The world behind the menu is the one asked for, and nobody has played
    // in it: the game starts there, nothing to build again.
    if (sandboxActive && !worldPlayed && !saveController.loadedFromSave() &&
        game.seed == tuning.terrainSeed) {
        if (game.skipCreator || !openCharacterCreator(BootMode::Sandbox)) {
            beginPlay(BootMode::Sandbox);
        }
        return;
    }
    // Out of doors, the character is made here and now: the new world is
    // baked meanwhile, and the scene re-entered once the player is done.
    if (!game.skipCreator && policy().snapsToTerrain) {
        data::LandscapeTuningForm theirs = tuning;
        theirs.terrainSeed = game.seed;
        gameAhead = game;
        worldAhead.begin(makeTerrainBakeParams(theirs, genTuning, &forms),
                         SandboxWorldController::cacheRoot(game.seed));
        if (openCharacterCreator(BootMode::Sandbox)) {
            return;
        }
        worldAhead.end();
    }
    newGame = game;
    saveController.requestRestart();
}

NewWorldScreenContext LandscapeScene::makeNewWorldScreenContext() {
    return NewWorldScreenContext {
        uiSystem,
        screenStack,
        tuning.terrainSeed,
        sandboxActive && worldPlayed,
        [this](u32 seed) { startNewGame({ .seed = seed }); },
        [this] { beginPlay(BootMode::Sandbox); },
    };
}

// The creator before a new game. false = no creator on this machine (the
// character base is not cooked): the caller starts the game directly.
bool LandscapeScene::openCharacterCreator(BootMode boot) {
    chargenBoot = boot;
    screenStack.closeAll();
    if (!chargenScreen.open(makeChargenScreenContext())) {
        return false;
    }
    syncScreens();
    return true;
}

DungeonBenchContext LandscapeScene::makeDungeonBenchContext() {
    return DungeonBenchContext {
        forms,
        sceneEditor.dungeonTool(),
        [this] { return makeDungeonGenContext(); },
        [this](const core::Guid& arrival) { performTravel(arrival); },
        [this](const Vec3& eye, const Vec3& target) {
            if (mode == SceneMode::Play) {
                restoreMode(SceneMode::Spectator);
            }
            const Vec3 look = glm::normalize(target - eye);
            flyCamera.camera.position = eye;
            flyCamera.camera.yaw = std::atan2(look.x, -look.z);
            flyCamera.camera.pitch = std::asin(look.y);
        },
        [this] { restoreMode(SceneMode::Play); },
    };
}

// --- Doors & worldspace travel ------------------------------------------------

// Bundle the scene systems the [E] interaction touches for
// InteractionController this frame — references into the scene plus the
// actions that stay scene territory as closures (travel swaps the
// worldspace; dialogue/container/screens are UI wiring). Rebuilt each call
// (cheap: refs + four closures). Mirrors makeEditorContext.
InteractionContext LandscapeScene::makeInteractionContext() {
    return InteractionContext {
        forms,
        doorQuery,
        interactQuery,
        npcDirector.npcs(),
        engine->getInput(),
        gameClock,
        gameTuning,
        texts,
        saveController.pending(),
        physics.get(),
        playerController.body(),
        playerEntity,
        flyCamera.camera.forward(),
        mode == SceneMode::Play && !playerOutOfFight(),
        [this](const core::Guid& target) { performTravel(target); },
        [this](ecs::Entity partner, const core::Guid& dialogue) {
            questDirector.setDialoguePartner(partner); // the barter vendor
            questDirector.openDialogue(makeQuestContext(), dialogue);
        },
        [this](ecs::Entity container) {
            uiRouter.openContainerScreen(makeUiRouterContext(), container);
        },
        [this](const str& screen) {
            if (!screenStack.find(screen)) {
                return false;
            }
            screenStack.show(screen);
            return true;
        },
        &actionMap, // [E]/[X] through the action layer
        // [E] on a grave — the homage: the buried follower's name is
        // re-derived from the grave guid (no persisted state), the toast
        // rides the one HUD channel, and a gentle cue tag goes out on the
        // cue bus (no CueForm ships for it yet — data can author
        // "Cue.Homage" later with zero C++).
        [this](ecs::Entity grave) {
            str name;
            if (grave.is_alive() && grave.has<world::RefId>()) {
                name = FollowerController::graveOwnerName(
                    forms, grave.get<world::RefId>().referenceId);
            }
            interaction.say(
                name.empty()
                    ? texts.get("follower.homage.unknown")
                    : texts.format("follower.homage", name),
                4.0f);
            if (grave.is_alive() && grave.has<world::Transform>()) {
                fxDirector.cues().emit(
                    { "Cue.Homage",
                      grave.get<world::Transform>().position, 0.0f });
            }
        },
        // [F] on a dead follower's corpse — bury him on the spot; the
        // corpse entity is destructed, so the director list refreshes.
        [this](ecs::Entity corpse) {
            if (followerController.buryOnSpot(makeFollowerContext(),
                                              corpse)) {
                refreshNpcs(engine->getDevice());
            }
        },
        // [E] on a mount — destroy the capsule (the travel
        // precedent: no body while riding) and hand the frame slot to
        // RideController; speed comes from the FurnitureForm.
        [this](ecs::Entity mount) {
            f32 speed = gameplay::FurnitureForm {}.mountSpeed;
            if (mount.is_alive() && mount.has<world::RefId>()) {
                const auto& ref = mount.get<world::RefId>();
                const reflect::TypeInfo* type = forms.typeOf(ref.base);
                if (type &&
                    type->isA(
                        gameplay::FurnitureForm::staticTypeInfo().id)) {
                    speed = static_cast<const gameplay::FurnitureForm*>(
                                forms.get(ref.base))
                                ->mountSpeed;
                }
            }
            playerController.destroyBody();
            rideController.mount(mount, speed);
            interaction.say(texts.get("mount.hint"), 4.0f);
        },
        // [E] on a container furniture (mine chest): roll the form's
        // loadout into the Inventory once (seeded lootRng, §8), then the
        // normal transfer screen. The pending layer already persists
        // Inventory-only entities, so a looted chest stays looted.
        [this](ecs::Entity chest) {
            if (!chest.has<gameplay::Inventory>()) {
                chest.set<gameplay::Inventory>({});
                if (chest.has<world::RefId>()) {
                    if (const data::Form* base =
                            forms.get(chest.get<world::RefId>().base)) {
                        gameplay::applyLoadout(
                            forms, base->id,
                            chest.get_mut<gameplay::Inventory>(), lootRng);
                    }
                }
            }
            uiRouter.openContainerScreen(makeUiRouterContext(), chest);
        },
        // [E] on a lever — open the paired barrier: its reference guid
        // derives from the lever's (world::barrierForLever), the entity
        // goes down now and the pending layer keeps it down (§2.4). Its
        // static collider falls out on the next collider pass.
        [this](ecs::Entity lever) {
            if (!lever.is_alive() || !lever.has<world::RefId>()) {
                return;
            }
            const core::Guid barrierRef = world::barrierForLever(
                lever.get<world::RefId>().referenceId);
            ecs::Entity barrier {};
            interactQuery.each([&](flecs::entity e, const world::Transform&,
                                   const world::RefId& ref) {
                if (ref.referenceId == barrierRef) {
                    barrier = e;
                }
            });
            if (barrier.is_alive()) {
                saveController.pending().disableReference(barrierRef, forms,
                                                          barrier);
                barrier.destruct();
                interaction.say(texts.get("mine.lever.pulled"), 4.0f);
            } else {
                interaction.say(texts.get("mine.lever.stuck"), 3.0f);
            }
        },
        // [E] on a ladder — it stands at its reference, the climber faces
        // the reference's forward; its height is its form's.
        [this](ecs::Entity ladder) {
            if (!ladder.is_alive() || !ladder.has<world::RefId>()) {
                return;
            }
            const data::FormHandle base = ladder.get<world::RefId>().base;
            const reflect::TypeInfo* type = forms.typeOf(base);
            if (!type ||
                !type->isA(gameplay::FurnitureForm::staticTypeInfo().id)) {
                return;
            }
            const auto* form =
                static_cast<const gameplay::FurnitureForm*>(forms.get(base));
            if (form->climbHeight <= 0.0f) {
                return;
            }
            const world::Transform& at = ladder.get<world::Transform>();
            const Vec3 forward = at.rotation * Vec3 { 0.0f, 0.0f, 1.0f };
            playerController.beginClimb(
                { at.position,
                  glm::normalize(Vec3 { forward.x, 0.0f, forward.z }),
                  form->climbHeight });
        },
        [this](f32 hours) { applySleep(hours); },
        [this](f32 hours) { applyWait(hours); },
        &gameTags,
        // [F] on an unconscious body — the player's finishing blow.
        [this](ecs::Entity body) {
            for (const auto& npc : npcDirector.npcs()) {
                if (npc->entity == body) {
                    playerController.beginFinish(makePlayerContext(), *npc);
                    return;
                }
            }
        },
        // Bare hands finish no one.
        wieldedWeapon(forms, playerEntity, playerWeapon) != nullptr,
        [this](ecs::Entity victim) {
            uiRouter.openContainerScreen(makeUiRouterContext(), victim,
                                         /*pickpocket=*/true);
        },
        &looseProps,
        meshCache.get(),
        policy().snapsToTerrain ? &terrainParams : nullptr,
        [this](ecs::Entity prop) { retireStaticCollider(prop); },
    };
}

gameplay::StatModifiers LandscapeScene::playerEquipMods() {
    // Equipped gear folds into the derived stats.
    gameplay::StatModifiers equipMods;
    if (playerEntity.has<gameplay::Equipment>()) {
        gameplay::applyEquipmentModifiers(
            playerEntity.get<gameplay::Equipment>(), forms, equipMods);
    }
    // Encumbrance penalties fold into the same channel. The
    // max reads last frame's current (one frame of lag is fine).
    if (playerEntity.has<gameplay::Inventory>()) {
        playerCarriedWeight = gameplay::inventoryWeight(
            forms, playerEntity.get<gameplay::Inventory>());
        const f32 maxEncumbrance = gameplay::currentValueOf(
            playerEntity.get<gameplay::AbilitySystem>(),
            gameplay::attr("maxEncumbrance"));
        playerEncumbrance = gameplay::encumbranceCategory(
            playerCarriedWeight, maxEncumbrance);
        gameplay::encumbranceModifiers(playerEncumbrance, equipMods);
    }
    return equipMods;
}

void LandscapeScene::applySleep(f32 hours) {
    if (!playerEntity.is_alive()) {
        return;
    }
    // Stats stay transversal: the scene only names the player and its
    // equipment mods; the whole sleep (clock, rest, recovery, needs)
    // lives in gameplay. A DoT can knock out in bed — the life-state
    // flow picks the tag up next frame.
    const gameplay::CharacterTickContext tickCtx { derivedStats, gameTags,
                                                   gameTuning, &combatRng };
    gameplay::sleepCharacter(playerEntity, gameClock, hours, tickCtx,
                             playerEquipMods());
}

void LandscapeScene::applyWait(f32 hours) {
    if (!playerEntity.is_alive()) {
        return;
    }
    const gameplay::CharacterTickContext tickCtx { derivedStats, gameTags,
                                                   gameTuning, &combatRng };
    gameplay::waitCharacter(playerEntity, gameClock, hours, tickCtx,
                            playerEquipMods());
}

// Bundle what the ride touches — camera/input/tuning
// references plus the one scene action (respawn the capsule at dismount).
// Rebuilt each call (cheap). Mirrors the other make*Context builders.
RideContext LandscapeScene::makeRideContext() {
    return RideContext {
        flyCamera,
        engine->getInput(),
        &actionMap,
        &settings,
        gameTuning,
        terrainParams,
        playerEntity,
        [this](const Vec3& feet) {
            if (physics) {
                playerController.spawnBody(*physics, feet);
            }
        },
    };
}

str LandscapeScene::enterNearestBuilding() {
    const world::VillageBuildingPlan* plan = villageBuildings.plan();
    if (plan == nullptr) {
        return "no village on this map";
    }
    const Vec3 focus = (mode == SceneMode::Play) && playerController.body()
                           ? playerController.body()->position()
                           : flyCamera.camera.position;
    char name[96];
    f32 best = 0.0f;
    core::Guid target;
    const auto& lots = plan->plan.lots;
    for (u32 i = 0; i < lots.size(); ++i) {
        const f32 distance = glm::distance(lots[i].position, focus);
        if (!world::lotHasInterior(lots[i]) ||
            (target.isValid() && distance >= best)) {
            continue;
        }
        std::snprintf(name, sizeof(name), "map_%d_%d_building_%u_door_0",
                      sandboxWorld.mapX(), sandboxWorld.mapZ(), i);
        data::forEach<world::DoorForm>(forms, [&](const world::DoorForm& door) {
            if (door.editorId == name) {
                target = door.targetMarker;
                best = distance;
            }
        });
    }
    if (!target.isValid()) {
        return "no building to enter on this map";
    }
    interaction.beginTravel(target);
    std::snprintf(name, sizeof(name), "into a building %.0f m away", best);
    return name;
}

void LandscapeScene::performTravel(const core::Guid& targetReference) {
    // Travel dismounts first (stated scope decision) — the pony
    // stays where it was ridden; the respawned capsule is then teleported
    // by the normal path below.
    if (rideController.mounted()) {
        rideController.dismount(makeRideContext());
    }
    const auto* marker = forms.find<world::ReferenceForm>(targetReference);
    if (!marker) {
        LOG_WARN("travel target {} not found",
                 targetReference.toString());
        return;
    }
    const auto* cellForm = forms.find<world::CellForm>(marker->cell);
    if (!cellForm) {
        LOG_WARN("travel target {} has no cell",
                 targetReference.toString());
        return;
    }
    const data::FormHandle space = forms.handleOf(cellForm->worldspace);

    // Swap worldspaces: drop everything streamed, ring around the arrival,
    // then the usual post-spawn fixups. Colliders for despawned entities
    // fall out on the next updateStaticColliders pass.
    cellStreamer->unloadAll();
    activeWorldspace = space;
    interiorMode = cellForm->interior;
    if (cellForm->interior && mode == SceneMode::Play) {
        visitedPlaces.insert(cellForm->worldspace);
    }
    decideWorldKind(); // the travel path's verdict
    interiorArrival = marker->position;
    // A terrain warmup caught mid-travel would wait forever on tiles the
    // interior frame can never publish — let the veil fade out instead.
    if (worldKind() == WorldKind::Interior &&
        warmup.phase() != WarmupPhase::Idle) {
        warmup.reveal();
    }
    // Interior navigation: NPCs cannot follow the terrain height under a
    // dungeon — swap in the baked multi-level grid when the destination
    // worldspace has one (NavGridForm -> .nvg asset -> InteriorNavigator).
    interiorNavigator.reset();
    if (worldKind() == WorldKind::Interior) {
        data::forEach<world::NavGridForm>(
            forms, [&](const world::NavGridForm& navForm) {
                if (interiorNavigator ||
                    navForm.worldspace != cellForm->worldspace) {
                    return;
                }
                if (const auto path = assetDb.resolve(navForm.asset)) {
                    if (auto grid = dungeon::readNvgFile(
                            *path, dungeon::kDungeonBakeVersion)) {
                        interiorNavigator =
                            std::make_unique<world::InteriorNavigator>(
                                std::move(*grid));
                    }
                }
            });
    }
    cellStreamer->update(activeWorldspace, marker->position.x,
                         marker->position.z);
    const StreamingContext sctx = makeStreamingContext();
    streaming.snapCellEntities(sctx);
    // Fugitives from the interior wait outside the door — but only if
    // the player follows within 20 s; any longer, clean getaway. The
    // spawn is transient (no cell): it despawns with the next travel.
    vector<std::pair<ecs::Entity, f32>> fugitiveWounds;
    if (worldKind() != WorldKind::Interior) {
        for (const InteriorEscape& escape : interiorEscapes) {
            if (timeSeconds - escape.at > 20.0f) {
                continue;
            }
            const size_t i = fugitiveWounds.size();
            const Vec3 forward =
                marker->rotation * Vec3 { 0.0f, 0.0f, 1.0f };
            const Vec3 side =
                glm::cross(forward, Vec3 { 0.0f, 1.0f, 0.0f });
            Vec3 at = marker->position +
                      forward * (14.0f + 4.0f * static_cast<f32>(i)) +
                      side * (i % 2 == 0 ? 3.0f : -3.0f);
            at.y = render::terrain::height(terrainParams, at.x,
                                           at.z);
            world::ReferenceForm runtime;
            runtime.id = core::Guid::generate();
            runtime.editorId = "mine_fugitive";
            runtime.baseForm = escape.baseForm;
            runtime.position = at;
            world::SpawnContext spawnCtx { world, forms, categories };
            fugitiveWounds.emplace_back(
                spawner.spawn(spawnCtx, runtime, ecs::Entity {}),
                escape.health);
        }
        if (!fugitiveWounds.empty()) {
            LOG_INFO("Mine escape: {} fugitive(s) outside the door",
                     fugitiveWounds.size());
        }
        interiorEscapes.clear();
    }
    refreshNpcs(engine->getDevice());
    // The wounds follow AFTER refreshNpcs: finalizeActorSpawn refills a
    // fresh actor's vitals — re-seed the health base captured at the door
    // over it (the Spawner's own seeding idiom: persistence writes base
    // values, never gameplay-side mutation, §2.9).
    for (const auto& [fugitive, health] : fugitiveWounds) {
        if (!fugitive.is_alive()) {
            continue;
        }
        if (health > 0.0f && fugitive.has<gameplay::AttributeSet>()) {
            auto& attributes = fugitive.get_mut<gameplay::AttributeSet>();
            gameplay::setBaseValue(attributes, gameplay::attr("health"),
                                   health);
            gameplay::initializeCurrent(
                fugitive.get_mut<gameplay::AbilitySystem>(), attributes);
        }
        // No amnesia: he came THROUGH that door running from you. Alert
        // perception pinned on it + the player as combat target; with his
        // health under the courage threshold, the combat controller
        // resumes the flight on its first tick.
        if (fugitive.has<world::Perception>()) {
            auto& perception = fugitive.get_mut<world::Perception>();
            world::setAwareState(perception, world::AwareState::Alert);
            perception.lastKnownPos = marker->position;
        }
        for (auto& npcPtr : npcDirector.npcs()) {
            if (npcPtr->entity == fugitive) {
                npcPtr->combatTarget = playerEntity;
            }
        }
    }
    streaming.updateStaticColliders(sctx);
    streaming.refreshNavObstacles(sctx);

    // Fresh terrain tiles for the new space (none are built in interiors).
    SandboxWorldController::rebuildCollision(makeSandboxContext(),
                                             /*onlyIfBuilt=*/false);

    // Teleport the capsule to the marker, facing its authored yaw. The
    // fade-in (0.3 s) covers the async floor-collider cook — the player
    // doesn't move (and barely falls) until it lands. In Fly (the dev
    // camera, no capsule) the camera alone travels — an interior with
    // the camera still outside is a black screen.
    // Outside, never under the ground: a marker staged before its
    // terrain was resident stands at the height of a coarser one.
    Vec3 arrivalAt = marker->position;
    if (worldKind() != WorldKind::Interior) {
        arrivalAt.y = std::max(
            arrivalAt.y,
            render::terrain::height(terrainParams, arrivalAt.x, arrivalAt.z));
    }
    if (playerController.body()) {
        playerController.spawnBody(*physics,
                                   arrivalAt + Vec3 { 0.0f, 0.25f, 0.0f });
    }
    flyCamera.camera.yaw =
        2.0f * std::atan2(marker->rotation.y, marker->rotation.w);
    flyCamera.camera.pitch = 0.0f;
    flyCamera.camera.position =
        marker->position + Vec3 { 0.0f, 1.95f, 0.0f };
    // The party arrives with you — any active follower left
    // beyond the teleport radius pops in next to the arrival marker.
    followerController.repositionActiveFollowers(makeFollowerContext(),
                                                 marker->position);
    LOG_INFO("traveled to {} ({}), interior = {}",
             cellForm->editorId,
             marker->position.x, worldKind() == WorldKind::Interior);
}

// --- The RmlUi game UI --------------------------------------------------

void LandscapeScene::createGameUi(rhi::Device& device) {
    // Document roots = every plugin's ui/ dir, in load order (last wins —
    // a mod overrides a screen by shipping the same path).
    vector<std::filesystem::path> roots;
    for (const data::Plugin& plugin : pluginStack.plugins) {
        const auto root = std::filesystem::path { plugin.baseDir } / "ui";
        if (std::filesystem::exists(root) &&
            std::find(roots.begin(), roots.end(), root) == roots.end()) {
            roots.push_back(root);
        }
    }
    if (roots.empty()) {
        roots.push_back(platform::executableDir() / "data" / "base" / "ui");
    }
    const auto fontRoots = roots; // create() moves the list
    uiCreated = uiSystem.create(device, renderer.shaderLibrary(), roots,
                                static_cast<u32>(engine->getWindow().width()),
                                static_cast<u32>(engine->getWindow().height()));
    if (!uiCreated) {
        LOG_WARN("Game UI unavailable (UiSystem creation failed)");
        return;
    }
    // The loc pass — BEFORE any document loads, so the preload below
    // localizes on the way in. The lambda closes over the scene's
    // TextTable (rebuilt on resolve/language switch); meadows-ui itself
    // never sees data/.
    uiSystem.setLocalizer(
        [this](std::string_view key) { return texts.get(key); });
    // Fonts before documents (RmlUi requirement): every plugin may add
    // faces under ui/fonts/.
    for (const auto& root : fontRoots) {
        const auto fontsDir = root / "fonts";
        std::error_code ec;
        for (const auto& entry :
             std::filesystem::directory_iterator { fontsDir, ec }) {
            if (entry.path().extension() == ".ttf" ||
                entry.path().extension() == ".otf") {
                uiSystem.loadFont(entry.path());
            }
        }
    }

    // Data models BEFORE the documents that reference them (Rml freezes
    // bindings at creation). One shared "hud" model; screens add theirs.
    uiSystem.createModel(
        { .name = "hud",
          // Vitals bars: per stat, the OUTER bar
          // width scales with the THEORETICAL max (1000 = the full
          // half-screen container), plus fill / resonance-bonus /
          // resonance-malus segments as % of that bar.
          .numbers = { "chargePct", // the bow-draw gauge
                       "healthBarPct",  "healthFillPct",  "healthBonusPct",
                       "healthMalusLeft",  "healthMalusPct",
                       "energyBarPct",  "energyFillPct",  "energyBonusPct",
                       "energyMalusLeft",  "energyMalusPct",
                       "essenceBarPct", "essenceFillPct", "essenceBonusPct",
                       "essenceMalusLeft", "essenceMalusPct",
                       "postureBarPct", "postureFillPct", "postureBonusPct",
                       "postureMalusLeft", "postureMalusPct" },
          .strings = { "healthText", "energyText", "essenceText",
                       "postureText", "clock", "prompt", "talk",
                       "spellName", "reading0", "reading1", "reading2",
                       "reading3", "reading4", "reading5" },
          .bools = { "promptVisible", "talkVisible", "chargeVisible",
                     "healthBlink", "energyBlink", "essenceBlink",
                     "spellVisible", "readingVisible", "readingHas1",
                     "readingHas2", "readingHas3", "readingHas4",
                     "readingHas5" },
          .rows = true }); // Nameplates over hostile/hurt NPCs
    // The party frame — one row per ACTIVE follower (name +
    // health), its own model (a document allows one rows array per model).
    uiSystem.createModel({ .name = "party", .rows = true });
    // The player-side item table (inventory screen + the player panel
    // of the container/barter screens) and the loot side.
    uiSystem.createModel(
        { .name = "inventory",
          .strings = { "search", "detailName", "detailInfo", "weightText",
                       "equipLabel", "goldText" },
          .bools = { "hasSelection", "selUsable", "transferMode" },
          .rows = true,
          .events = { "tab", "sortCol", "pick", "equipAction",
                      "useAction" } });
    uiSystem.createModel({ .name = "container",
                           .strings = { "title", "col3" },
                           .bools = { "pickpocket" },
                           .rows = true,
                           .events = { "pickLoot", "takeAll" } });
    // Dialogue — the NPC line + the player options as rows.
    uiSystem.createModel({ .name = "dialogue",
                           .strings = { "npcName", "npcLine" },
                           .rows = true,
                           .events = { "choose" } });
    // Barter — the vendor side (the player side reuses "inventory").
    uiSystem.createModel(
        { .name = "barter",
          .strings = { "title", "playerGold", "vendorGold" },
          .rows = true,
          .events = { "pickBuy" } });
    // One shared model for the menu screens (pause/main/wait/workshop).
    uiSystem.createModel({ .name = "menu",
                           .strings = { "clockLine" },
                           .events = { "menuAction" } });
    // The startup loading shroud (loading.rml) — the gate in drawUi
    // drives these every frame until the fade closes the screen.
    uiSystem.createModel({ .name = "loading",
                           .numbers = { "loadingPct", "loadingAlpha",
                                        "loadingBarAlpha" },
                           .strings = { "loadingText" } });
    // The saves-list screen (rows: name + timestamp).
    uiSystem.createModel({ .name = "saves",
                           .bools = { "empty" },
                           .rows = true,
                           .events = { "loadSlot", "loadCancel" } });
    // The quest journal (rows: quest header + task lines).
    uiSystem.createModel({ .name = "journal",
                           .bools = { "empty" },
                           .rows = true,
                           .events = { "journalClose" } });
    // The options screen — look/audio steppers + the bindings
    // table (one row per action; clicking a row arms a rebind capture).
    // Includes the language toggle.
    uiSystem.createModel({ .name = "options",
                           .strings = { "mouseSensText", "stickSensText",
                                        "deadzoneText", "volumeText",
                                        "invertText", "languageText" },
                           .bools = { "capturing" },
                           .rows = true,
                           .events = { "adjust", "toggleInvert",
                                       "toggleLanguage", "rebind",
                                       "optionsBack" } });
    // The map — marker/POI positions as percentages of the raster
    // (data-style-left/top), door and settlement POIs as rows.
    uiSystem.createModel({ .name = "map",
                           .numbers = { "playerX", "playerY" },
                           .bools = { "playerVisible", "interiorNote" },
                           .rows = true,
                           .events = { "mapBack" } });
    // The recruit-preview panel — name/class/level/affinity
    // + vitals as preformatted loc strings, the 9 attributes as rows.
    uiSystem.createModel({ .name = "recruit",
                           .strings = { "name", "classText", "levelText",
                                        "affinityText", "healthText",
                                        "energyText", "essenceText" },
                           .rows = true,
                           .events = { "recruitBack" } });
    // Seed runtime://map with a placeholder BEFORE the preload
    // below — a backend load that finds no pixels fails, and RmlUi
    // latches failed sources forever (FileTextureDatabase never
    // retries). One dark texel is enough; MapController pushes the real
    // raster before the screen ever shows.
    const u8 mapPlaceholder[4] = { 20, 22, 26, 255 };
    uiSystem.setRuntimeTexture("map", mapPlaceholder, 1, 1);
    // The character creator: the sliders of the current category as
    // rows, the categories as the rows of a second model.
    uiSystem.createModel({ .name = "chargen",
                           .strings = { "categoryText", "symText",
                                        "skinText", "eyesText", "hairText",
                                        "eyebrowsText", "eyelashesText",
                                        "hairColourText" },
                           .rows = true,
                           .events = { "slide", "slideRight", "toggleSym",
                                       "wear", "hairColour",
                                       "random", "reset", "undo", "view",
                                       "turn", "light", "done", "skip" } });
    uiSystem.createModel({ .name = "newworld",
                           .strings = { "seed" },
                           .bools = { "underWay" },
                           .events = { "randomSeed", "startWorld",
                                       "resumeWorld", "newWorldBack" } });
    uiSystem.createModel({ .name = "chargenTabs",
                           .rows = true,
                           .events = { "tab" } });
    uiSystem.setModelEventHandler(
        [this](const str& model, const str& event, const vector<str>& args) {
            if (model == "chargen" || model == "chargenTabs") {
                chargenScreen.handleEvent(makeChargenScreenContext(), model,
                                          event, args);
                return;
            }
            if (model == "newworld") {
                newWorldScreen.handleEvent(makeNewWorldScreenContext(), event);
                return;
            }
            if (model == "options") { // settings territory
                optionsController.handleEvent(makeOptionsContext(), event,
                                              args);
                return;
            }
            if (model == "map") {
                mapController.handleEvent(makeMapContext(), event);
                return;
            }
            if (model == "recruit") { // close is all it does
                if (event == "recruitBack") {
                    screenStack.closeTop();
                }
                return;
            }
            uiRouter.handleUiEvent(makeUiRouterContext(), model, event, args);
        });

    // Screens from UiScreenForm records — pure data, moddable (§5).
    data::forEach<data::UiScreenForm>(forms, [&](const data::UiScreenForm& f) {
        screenStack.define({ .name = f.screen,
                             .document = f.document,
                             .modal = f.modal,
                             .overlay = f.overlay });
    });
    // Preload every screen document once (then hide them): binding or
    // syntax errors in a base or MODDED document surface in the log at
    // startup instead of at first open.
    for (const ScreenStack::Screen* screen : screenStackPreloadList()) {
        screenStack.show(screen->name);
    }
    syncScreens();
    screenStack.closeAll();
    screenStack.close("hud");
    // Boot into the main menu — "Enter the world" starts Play;
    // Escape dismisses it for the dev tools (Fly camera, panels).
    if (screenStack.find("mainmenu")) {
        hud.updateMenuClockLine(makeHudContext());
        screenStack.show("mainmenu");
    }
    // The loading shroud LAST: both are modal, so show order stacks it
    // above the menu — the menu exists from boot but only emerges when
    // the gate's fade thins the shroud.
    if (screenStack.find("loading")) {
        screenStack.show("loading");
    }
    syncScreens();
}

// Every defined screen, for the startup preload pass.
vector<const ScreenStack::Screen*> LandscapeScene::screenStackPreloadList()
    const {
    vector<const ScreenStack::Screen*> screens;
    data::forEach<data::UiScreenForm>(forms, [&](const data::UiScreenForm& f) {
        if (const ScreenStack::Screen* screen = screenStack.find(f.screen)) {
            screens.push_back(screen);
        }
    });
    return screens;
}

void LandscapeScene::updateGameUi(f32 dt) {
    if (!uiCreated) {
        return;
    }
    platform::Input& input = engine->getInput();
    const bool imguiOwnsKeys = ImGui::GetIO().WantCaptureKeyboard;

    // A/B edges the UI consumed release their gameplay hold the
    // frame the button physically comes back up (see update()'s gate).
    if (uiPadConsumedA && !input.padDown(platform::PadButton::A)) {
        uiPadConsumedA = false;
    }
    if (uiPadConsumedB && !input.padDown(platform::PadButton::B)) {
        uiPadConsumedB = false;
    }
    // An armed rebind capture owns the WHOLE input frame — it eats
    // the first pressed key/button here, BEFORE the Tab close, the Pause
    // toggle and the pad->UI routing below, so binding B/Start/Tab
    // to an action doesn't also close or navigate the screen, and the
    // Escape cancel doesn't also toggle pause. Sampled at frame start so
    // the frame that completes a capture stays fully consumed.
    const bool capturingBind = optionsController.capturing();
    if (capturingBind) {
        // A/B grabbed by a capture stay UI-owned until physically
        // released (the consumed-edge idiom) — the captured tap must not dodge
        // or jump when the screen closes.
        if (input.padPressed(platform::PadButton::A)) {
            uiPadConsumedA = true;
        }
        if (input.padPressed(platform::PadButton::B)) {
            uiPadConsumedB = true;
        }
        optionsController.updateCapture(makeOptionsContext());
    }
    // While a modal is open the d-pad drives the RmlUi focus, so
    // a pad-bound hotkey must not ALSO fire its toggle (d-pad up would
    // close the very inventory it navigates). Keyboard keeps today's
    // toggles; the pad closes with B below.
    const auto keyPressedOnly = [&](InputAction action) {
        const platform::Key key = actionMap.binding(action).key;
        return key != platform::Key::Count && input.wasPressed(key);
    };

    // Tab: back/close the top screen (the
    // Skyrim reflex). Escape only drives the pause/main menus below.
    if (!imguiOwnsKeys && !uiSystem.textFieldFocused() && !capturingBind &&
        input.wasPressed(platform::Key::Tab)) {
        screenStack.closeTop();
    }
    // Escape: toggle the pause menu in Play (and still dismiss the boot
    // main menu for the dev tools); Fly/Edit keep Escape free for tools.
    if (!imguiOwnsKeys && !capturingBind &&
        actionMap.pressed(input, InputAction::Pause)) {
        const ScreenStack::Screen* top = screenStack.topModal();
        if (top && (top->name == "pause" || top->name == "mainmenu")) {
            screenStack.closeTop();
            // Escape returns to the mode in use before the menu — Play on a
            // fresh boot (the main menu sits over the default), or whatever the
            // player last switched to.
            restoreMode(lastActiveMode);
        } else if (!screenStack.modalOpen() && (mode == SceneMode::Play) &&
                   screenStack.find("pause")) {
            hud.updateMenuClockLine(makeHudContext());
            screenStack.show("pause");
        }
    }
    // I: toggle the inventory — not while typing in a text field.
    // Keyboard-only while a modal is open (pad binding = d-pad up,
    // which is navigation there).
    if (!imguiOwnsKeys && !uiSystem.textFieldFocused() &&
        (screenStack.modalOpen()
             ? keyPressedOnly(InputAction::Inventory)
             : actionMap.pressed(input, InputAction::Inventory))) {
        const ScreenStack::Screen* top = screenStack.topModal();
        if (top && (top->name == "inventory" || top->name == "container")) {
            screenStack.closeTop();
        } else if (!screenStack.modalOpen() && playerEntity.is_alive() &&
                   !playerOutOfFight()) {
            uiRouter.openInventoryScreen(makeUiRouterContext());
        }
    }
    // T: the wait menu — Play only, nothing else open.
    if (!imguiOwnsKeys && !uiSystem.textFieldFocused() && (mode == SceneMode::Play) &&
        actionMap.pressed(input, InputAction::WaitMenu) &&
        !screenStack.modalOpen() && !playerOutOfFight()) {
        hud.updateMenuClockLine(makeHudContext());
        screenStack.show("wait");
    }
    // J: the quest journal — the I-key idiom.
    if (!imguiOwnsKeys && !uiSystem.textFieldFocused() &&
        actionMap.pressed(input, InputAction::Journal)) {
        const ScreenStack::Screen* top = screenStack.topModal();
        if (top && top->name == "journal") {
            screenStack.closeTop();
        } else if (!screenStack.modalOpen()) {
            hud.pushJournalModel(makeHudContext());
            screenStack.show("journal");
        }
    }
    // M: the map — the I-key idiom, Play only (the raster shows
    // the world the PLAYER walks). Keyboard-only while a modal is open:
    // the pad binding is d-pad LEFT, which is navigation there.
    if (!imguiOwnsKeys && !uiSystem.textFieldFocused() &&
        (screenStack.modalOpen()
             ? keyPressedOnly(InputAction::Map)
             : actionMap.pressed(input, InputAction::Map))) {
        const ScreenStack::Screen* top = screenStack.topModal();
        if (top && top->name == "map") {
            screenStack.closeTop();
        } else if (!screenStack.modalOpen() && (mode == SceneMode::Play)) {
            mapController.open(makeMapContext());
        }
    }

    const bool modal = screenStack.modalOpen();
    const bool modalJustOpened = modal && !uiModalWasOpen;
    if (modal != uiModalWasOpen) {
        // A modal frees the mouse (and pauses the sim, handled in
        // update()); closing it restores the Play capture.
        if (mode == SceneMode::Play) {
            engine->getWindow().setRelativeMouseMode(!modal);
        }
        uiModalWasOpen = modal;
    }
    if (modal && !capturingBind) { // A capture eats mouse/keys too
        // The open screen owns the input.
        const Vec2 mouse = input.mousePosition();
        uiSystem.processMouseMove(static_cast<i32>(mouse.x),
                                  static_cast<i32>(mouse.y));
        if (input.mousePressed(platform::MouseButton::Left)) {
            uiSystem.processMouseButton(0, true);
        }
        if (input.mouseReleased(platform::MouseButton::Left)) {
            uiSystem.processMouseButton(0, false);
        }
        if (input.wheelDelta() != 0.0f) {
            uiSystem.processMouseWheel(input.wheelDelta());
        }
        for (const platform::Input::KeyEvent& event : input.keyEvents()) {
            if (event.key == platform::Key::Escape ||
                event.key == platform::Key::Tab) {
                continue; // handled above (stack pop / pause) — and Tab
                          // must not ALSO move the RmlUi focus
            }
            uiSystem.processKey(event.key, event.down);
        }
        uiSystem.processTextInput(input.textInput());

        // Pad -> UI. The d-pad and the left stick pulse the arrow
        // keys through RmlUi (its spatial navigation moves the focus,
        // exactly like keyboard arrows), A clicks the focused element,
        // B is the Tab reflex (close the top screen). Start already
        // works: the Pause action above fires from Escape OR Start.
        // Skipped on the opening frame so the pad edge that opened a
        // screen (d-pad up = inventory) does not also navigate it.
        if (!modalJustOpened) {
            using platform::PadButton;
            const auto pulse = [&](platform::Key key) {
                uiSystem.processKey(key, true);
                uiSystem.processKey(key, false);
            };
            if (input.padPressed(PadButton::DPadUp)) {
                pulse(platform::Key::Up);
            }
            if (input.padPressed(PadButton::DPadDown)) {
                pulse(platform::Key::Down);
            }
            if (input.padPressed(PadButton::DPadLeft)) {
                pulse(platform::Key::Left);
            }
            if (input.padPressed(PadButton::DPadRight)) {
                pulse(platform::Key::Right);
            }
            // Left stick: past the threshold it pulses the dominant
            // axis, then repeats while held (the menu-scroll feel);
            // recentering rearms an immediate pulse.
            constexpr f32 kStickNavThreshold = 0.6f;
            constexpr f32 kStickNavRepeat = 0.25f; // seconds between pulses
            const Vec2 stick = input.leftStick();
            uiStickCooldown -= dt;
            if (std::abs(stick.x) < kStickNavThreshold &&
                std::abs(stick.y) < kStickNavThreshold) {
                uiStickCooldown = 0.0f;
            } else if (uiStickCooldown <= 0.0f) {
                if (std::abs(stick.y) >= std::abs(stick.x)) {
                    pulse(stick.y > 0.0f ? platform::Key::Up
                                         : platform::Key::Down);
                } else {
                    pulse(stick.x > 0.0f ? platform::Key::Right
                                         : platform::Key::Left);
                }
                uiStickCooldown = kStickNavRepeat;
            }
            if (input.padPressed(PadButton::A)) {
                uiSystem.activateFocused();
                uiPadConsumedA = true;
            }
            if (input.padPressed(PadButton::B)) {
                screenStack.closeTop();
                uiPadConsumedB = true;
            }
        }
    }
    // OS text events only while an Rml text field holds the focus.
    const bool wantText = modal && uiSystem.textFieldFocused();
    if (wantText != uiTextInputOn) {
        engine->getWindow().setTextInput(wantText);
        uiTextInputOn = wantText;
    }
    // Two-way search box: Rml writes into the bound slot, we mirror it
    // into the view when it changes. Only the item screens carry it.
    if (modal) {
        const ScreenStack::Screen* top = screenStack.topModal();
        if (top && (top->name == "inventory" || top->name == "container" ||
                    top->name == "barter")) {
            const str search = uiSystem.getString("inventory", "search");
            if (search != hud.inventory().search()) {
                hud.inventory().setSearch(search);
                hud.pushItemModels(makeHudContext());
            }
        }
        // The player marker follows while the map is up (a modal
        // pauses the sim, but travel fades / Escape-close paths keep the
        // marker honest on reopen anyway — this is one cheap deduped push).
        if (top && top->name == "map") {
            mapController.updateOpen(makeMapContext());
        }
    }

    hud.updateHudModel(makeHudContext());
    syncScreens();
    uiSystem.update(dt);

    // Give the pad somewhere to land. Whenever a modal is open
    // and no navigable element holds the focus — the screen just
    // opened, a data-for rebuild destroyed the focused row, a click
    // landed on dead space — focus the top screen's first (or
    // "selected") element. After update(): a freshly shown document
    // only has computed styles and its data-for rows once the context
    // updated.
    if (modal && !uiSystem.hasNavigableFocus()) {
        if (const ScreenStack::Screen* top = screenStack.topModal()) {
            uiSystem.focusFirst(top->document);
        }
    }
}

// Bundle the scene systems the RmlUi presenter reads for GameHud this frame
// — references into the scene plus a few scalars. Rebuilt each
// call (cheap). Mirrors makeEditorContext / makeInteractionContext.
HudContext LandscapeScene::makeHudContext() {
    return HudContext {
        uiSystem,
        uiCreated,
        forms,
        texts, // The C++-formatted ui.* strings
        playerEntity,
        gameClock,
        interaction,
        mode == SceneMode::Play,
        flyCamera,
        static_cast<f32>(engine->getWindow().width()),
        static_cast<f32>(engine->getWindow().height()),
        playerController.body(),
        npcDirector.npcs(),
        uiRouter.containerEntity(),
        uiRouter.barterMode(),
        uiRouter.vendorBuyMult(),
        uiRouter.vendorSellMult(),
        goldForm,
        questDirector.questLog(),
        questDirector.dialogueRunner(),
        makeEvalContext(),
        screenStack,
        playerController.chargeGauge(), // The bow draw / heavy charge gauge
        gameTuning.feel.hudStatPointsScale, // vitals-bar scale
        spiritDirector.currentSpellName(forms, texts), // the spell line over the vitals
        spiritDirector.readingLines(),
        uiRouter.pickpocketMode()
            ? std::function<std::optional<f32>(const core::Guid&)> {
                  [this](const core::Guid& item) {
                      return pickpocketChanceFor(forms, gameTuning,
                                                 playerEntity,
                                                 uiRouter.containerEntity(),
                                                 item);
                  } }
            : nullptr,
    };
}

void LandscapeScene::syncScreens() {
    if (!uiCreated) {
        return;
    }
    vector<str> want;
    for (const ScreenStack::Screen* screen : screenStack.visibleScreens()) {
        want.push_back(screen->document);
    }
    for (const str& doc : shownScreens) {
        if (std::find(want.begin(), want.end(), doc) == want.end()) {
            uiSystem.closeDocument(doc);
        }
    }
    for (const str& doc : want) {
        if (std::find(shownScreens.begin(), shownScreens.end(), doc) ==
            shownScreens.end()) {
            if (!uiSystem.showDocument(doc)) {
                LOG_WARN("UI screen document '{}' failed to load", doc);
            }
        }
    }
    shownScreens = std::move(want);
}

// --- The post-spawn seam -------------------------------------------------

// Snapshot the scene state SaveController serializes for this save:
// references plus the world state the WorldStateForm records and the
// two scene actions the save needs as closures (sweeping the live references
// and the toast). Rebuilt per save (cheap). Mirrors the other make*Context
// builders.
SaveContext LandscapeScene::makeSaveContext() {
    return SaveContext {
        forms,
        formTypes,
        texts, // The save.saved toast
        gameTags,
        questDirector.questLog(),
        gameClock,
        activeWorldspace,
        flyCamera.camera.yaw,
        flyCamera.camera.pitch,
        flyCamera.camera.position,
        mode == SceneMode::Play,
        mode == SceneMode::Edit,
        weather.selected(),
        sandboxActive, // the active bounded map
        sandboxWorld.mapX(),
        sandboxWorld.mapZ(),
        currentWorld(),
        // Inline capture is safe: captureEntity reads components and writes
        // into the pending layer's own map — it mutates no ECS structure
        // (SaveGame.cpp), so no iterator invalidation during each.
        [this](const std::function<void(ecs::Entity)>& fn) {
            interactQuery.each([&](flecs::entity e, const world::Transform&,
                                   const world::RefId&) {
                fn(ecs::Entity { e });
            });
        },
        [this](const str& msg) { interaction.say(msg, 3.0f); },
        [this] {
            vector<data::Record> records =
                spiritDirector.capture(activeWorldspaceGuid());
            for (const core::Guid& place : visitedPlaces) {
                world::VisitedPlaceForm visited;
                visited.place = place;
                records.push_back(gameplay::createRecord(
                    visited,
                    core::Guid::combine(
                        place, core::Guid { 1, 0x76697369746564ull })));
            }
            const data::Form* playerForm =
                playerLook && playerEntity.is_alive() &&
                        playerEntity.has<world::RefId>()
                    ? forms.get(playerEntity.get<world::RefId>().base)
                    : nullptr;
            if (playerForm) {
                for (data::Record& record : world::playerLookRecords(
                         forms, *playerLook, playerForm->id)) {
                    records.push_back(std::move(record));
                }
            }
            return records;
        },
        // The reshaped ground rides with the save: saves/<slot>/terrain/.
        [this](const str& slot, vector<data::Record>& records,
               vector<data::AssetEntry>& assets) {
            if (!heightPatches || spellTouchedChunks.empty()) {
                return;
            }
            const std::filesystem::path dir =
                savePath(slot).parent_path() / slot / "terrain";
            const vector<u64> chunks(spellTouchedChunks.begin(),
                                     spellTouchedChunks.end());
            world::stageTerrainPatchRecords(*heightPatches, chunks, forms,
                                            activeWorldspaceGuid(), dir,
                                            slot + "/terrain", records,
                                            assets);
        },
        &engine->getJobSystem(), // Serialize + write off the frame
    };
}

core::Guid LandscapeScene::activeWorldspaceGuid() const {
    if (const data::Form* space = forms.get(activeWorldspace)) {
        return space->id;
    }
    return {};
}

void LandscapeScene::pushRuntimeWaterSources() {
    renderer.waterSystem().setSimRuntimeSources(
        spiritDirector.waterSources(activeWorldspaceGuid()));
}

bool LandscapeScene::finalizeActorSpawn(ecs::Entity entity,
                                        const core::Guid& actorFormId) {
    const gameplay::CharacterTickContext tickCtx { derivedStats, gameTags,
                                                   gameTuning };
    core::Guid refGuid;
    if (entity.has<world::RefId>()) {
        refGuid = entity.get<world::RefId>().referenceId;
    }
    // The "was captured" sentinel, resolved ONCE and reused below: pending
    // layer first (a cell reloading in THIS session), then the resolved
    // database (a loaded save). A captured actor never re-rolls its
    // loadout (§8) NOR re-curves its attributes — saved bases win.
    const bool hasPendingState =
        saveController.pending().hasActorState(refGuid);
    const gameplay::SavedActorRecords saved =
        hasPendingState ? gameplay::SavedActorRecords {}
                        : gameplay::savedRecordsFor(forms, refGuid);
    const bool fromSave = hasPendingState || saved.stats != nullptr;
    // A FRESH actor with a follower class draws his 9
    // attribute BASES from the class curves at his starting level, BEFORE
    // initializeActorStats derives the maxima from those bases and fills
    // vitals to full (right at spawn — level CHANGES go through the
    // vitals-preserving path in FollowerController instead). §2.9: this
    // is the sanctioned spawn-time init write (the classAttributesAt
    // curves), gated by the same sentinel as the loadout re-roll.
    if (const data::FormHandle actorHandle =
            (!fromSave && actorFormId.isValid()) ? forms.handleOf(actorFormId)
                                                 : data::FormHandle {};
        actorHandle.isValid()) {
        const data::Form* baseForm = forms.get(actorHandle);
        const reflect::TypeInfo* formType = forms.typeOf(actorHandle);
        if (baseForm && formType &&
            formType->isA(data::ActorForm::staticTypeInfo().id)) {
            const auto* actor =
                static_cast<const data::ActorForm*>(baseForm);
            const auto* followerClass =
                forms.find<gameplay::FollowerClassForm>(
                    actor->followerClass);
            if (followerClass && entity.has<gameplay::CoreAttributes>()) {
                if (!entity.has<gameplay::FollowerState>()) {
                    entity.set<gameplay::FollowerState>({});
                }
                auto& state = entity.get_mut<gameplay::FollowerState>();
                // Doc §2: followers start at their authored minimum level.
                state.followerLevel = std::max(1.0f, actor->minLevel);
                gameplay::applyFollowerClass(
                    entity.get_mut<gameplay::CoreAttributes>(),
                    *followerClass, state.followerLevel);
                if (entity.has<gameplay::AttributeSet>()) {
                    // The level attribute mirrors FollowerState (note).
                    entity.get_mut<gameplay::AttributeSet>().level =
                        state.followerLevel;
                }
            }
        }
    }
    gameplay::initializeActorStats(entity, tickCtx);
    // The whole actor kit must be present BEFORE the saved-state apply: the
    // name-matched SavedStatsForm fields and the SavedSkill/SavedItem rows
    // only land on components that exist. The Spawner already attached it;
    // this keeps the guarantee local to the apply, whoever built the entity.
    gameplay::attachActorKit(world, entity);
    // Re-apply captured instance overrides: a moved/killed actor keeps the
    // spot it died at instead of snapping back to its authored spawn (the
    // cell loader respawns the resolved record). finalize runs AFTER
    // refreshNpcs grounds the actor's Y, so the captured position wins.
    saveController.pending().applyReferenceOverrides(entity, refGuid);
    // Class perks land at EVERY spawn exit — fresh, pending,
    // saved. Idempotent by construction (grantAbility dedup + the
    // grantedTag discipline), so a saved actor whose SavedAbilityForm rows
    // and effect rows were just restored gains nothing twice — and an
    // actor saved BEFORE still receives his power here.
    const auto syncClassPerks = [&] {
        if (!actorFormId.isValid() ||
            !entity.has<gameplay::AttributeSet>() ||
            !entity.has<gameplay::AbilitySystem>() ||
            !entity.has<gameplay::FollowerState>()) {
            return;
        }
        const auto* actor = forms.find<data::ActorForm>(actorFormId);
        if (!actor || !actor->followerClass.isValid()) {
            return;
        }
        const i32 granted = gameplay::syncClassPerks(
            forms, actor->followerClass,
            entity.get<gameplay::FollowerState>().followerLevel,
            entity.get_mut<gameplay::AttributeSet>(),
            entity.get_mut<gameplay::AbilitySystem>(), gameTags);
        if (granted > 0) {
            LOG_INFO("'{}' granted {} class perk(s) at spawn",
                     actor->editorId, granted);
        }
    };
    // The sentinel resolved at the top: a captured actor restores its
    // saved state instead of rolling a loadout (§8) or re-curving.
    if (hasPendingState) {
        gameplay::applySavedState(
            entity, saveController.pending().actorState(refGuid), gameTags);
        syncClassPerks();
        return true;
    }
    if (saved.stats) {
        gameplay::applySavedState(entity, saved, gameTags);
        syncClassPerks();
        return true;
    }
    if (actorFormId.isValid()) {
        gameplay::applyLoadout(forms, actorFormId,
                               entity.get_mut<gameplay::Inventory>(),
                               lootRng);
        // The actor EQUIPS the first weapon its loadout rolled (the
        // player overrides this with the starting-kit equip): combat
        // stats AND the drawn model come from Equipment — the
        // inventory link.
        auto& equipment = entity.get_mut<gameplay::Equipment>();
        if (!equipment.weapon.isValid()) {
            for (const auto& stack :
                 entity.get<gameplay::Inventory>().items) {
                if (forms.find<data::WeaponForm>(stack.item)) {
                    equipment.weapon = stack.item;
                    break;
                }
            }
        }
    }
    syncClassPerks(); // The fresh-actor exit
    return false;
}

// --- UI action routing (UiRouter) -------------------

// Bundle the scene systems the UI action routing touches for UiRouter this
// dispatch — references plus the scene actions that stay its territory as
// closures (saves, mode flips, waiting, the model pushes that need a
// HudContext). Rebuilt per dispatch (cheap). Mirrors the other
// make*Context builders.
UiRouterContext LandscapeScene::makeUiRouterContext() {
    return UiRouterContext {
        forms,
        texts, // Ui.* fallback strings
        uiSystem,
        screenStack,
        hud,
        gameTags,
        gameTuning,
        gameClock,
        lootRng,
        goldForm,
        questDirector.dialogueRunner(),
        playerEntity,
        mode == SceneMode::Play,
        [this] { hud.pushItemModels(makeHudContext()); },
        [this] { hud.pushDialogueModel(makeHudContext()); },
        [this] { hud.updateMenuClockLine(makeHudContext()); },
        [this](const str& slot) {
            saveController.performSave(makeSaveContext(), slot);
        },
        [this](const str& slot) {
            saveController.requestLoad(
                slot, texts,
                [this](const str& m) { interaction.say(m, 3.0f); });
        },
        [this](f32 hours) {
            interaction.wait(hours, makeInteractionContext());
        },
        // Menu resume/leave go through THE transition (restoreMode owns
        // every mode side effect and no-ops when already in the mode; the
        // router only calls this one outside Play).
        [this] { restoreMode(SceneMode::Play); },
        [this] { restoreMode(SceneMode::Spectator); },
        // The main menu's world pick IS the game entry: one body with
        // the boot override (beginPlay).
        [this](bool sandbox) {
            if (sandbox && screenStack.find("newworld")) {
                newWorldScreen.open(makeNewWorldScreenContext());
                syncScreens();
                return;
            }
            const BootMode boot =
                sandbox ? BootMode::Sandbox : BootMode::Story;
            // A new game makes its character first; a loaded one has it.
            if (!playerLook && openCharacterCreator(boot)) {
                return;
            }
            beginPlay(boot);
        },
        [this] { engine->requestQuit(); },
        // MenuAction("options") — fresh values, then the screen.
        [this] { optionsController.open(makeOptionsContext()); },
        // The transfer guards' toasts (base kit, carry weight,
        // auto-equip) ride the one HUD toast channel.
        [this](str line) { interaction.say(std::move(line), 4.0f); },
        [this] { saveController.requestRestart(); },
        [this](ecs::Entity victim) { pickpocketCaught(victim); },
    };
}

void LandscapeScene::pickpocketCaught(ecs::Entity victim) {
    const Npc* npc = nullptr;
    for (const auto& candidate : npcDirector.npcs()) {
        if (candidate->entity == victim) {
            npc = candidate.get();
            break;
        }
    }
    if (!npc || !playerEntity.is_alive()) {
        return;
    }
    // The victim is the witness: the bounty goes to his faction.
    auto& bounty = playerEntity.get_mut<gameplay::Bounty>();
    gameplay::addBounty(bounty, npc->factionTag,
                        gameTuning.npc.crimeBountyPickpocket);
    questDirector.syncWantedTag(makeQuestContext());
    if (victim.has<world::Perception>() && playerEntity.has<world::Transform>()) {
        auto& perception = victim.get_mut<world::Perception>();
        perception.state = static_cast<i32>(world::AwareState::Alert);
        perception.stateSeconds = 0.0f;
        perception.lastKnownPos = playerEntity.get<world::Transform>().position;
        perception.sinceSeen = 0.0f;
    }
    str name = npc->editorId;
    if (victim.has<world::RefId>()) {
        if (const data::Form* base =
                forms.get(victim.get<world::RefId>().base)) {
            const str display = data::displayNameOf(forms, base->id);
            if (!display.empty()) {
                name = display;
            }
        }
    }
    interaction.say(
        texts.format("pickpocket.caught",
                     { name, std::to_string(static_cast<i32>(bounty.bounty)) }),
        5.0f);
    LOG_INFO("pickpocket: {} caught the player — bounty {:.0f}", npc->editorId,
             bounty.bounty);
}

// The options screen's slice — the settings + the ActionMap plus
// their live application points (input deadzone, the audio buses,
// the loc table and the live language application).
OptionsContext LandscapeScene::makeOptionsContext() {
    return OptionsContext { settings,    actionMap,   engine->getInput(),
                            uiSystem,    screenStack, audioSystem,
                            texts,       [this] { applyLanguage(); } };
}

// The map screen's slice — resolved records + the terrain ground
// truth + which worldspace the player is in. The marker follows the Play
// capsule (the map only opens in Play mode; the Fly camera fallback keeps
// the context total anyway).
BuildingGenContext LandscapeScene::makeBuildingGenContext() {
    return BuildingGenContext { *meshCache, terrainParams, forms,
                                flyCamera.camera.position,
                                flyCamera.camera.forward(),
                                &villageBuildings };
}

MapContext LandscapeScene::makeMapContext() {
    const Vec3 playerPos =
        (mode == SceneMode::Play) && playerController.body()
            ? playerController.body()->position()
            : flyCamera.camera.position;
    const auto& sandbox = terrainParams.sandbox;
    const bool sandboxMap = sandboxActive && sandbox && sandbox->grid.valid;
    return MapContext { forms,
                        terrainParams,
                        engine->getJobSystem(),
                        uiSystem,
                        screenStack,
                        activeWorldspace,
                        overworldHandle,
                        worldKind() == WorldKind::Interior,
                        playerPos,
                        sandboxMap,
                        sandboxWorld.mapX(),
                        sandboxWorld.mapZ(),
                        sandboxMap ? sandbox->grid.mapSize : 0.0f,
                        sandboxMap
                            ? mapCacheDir(SandboxWorldController::cacheRoot(
                                              tuning.terrainSeed),
                                          sandboxWorld.mapX(),
                                          sandboxWorld.mapZ())
                            : std::filesystem::path {},
                        &texts };
}

// The LIVE half of the language switch (the toggle already flipped
// and saved settings.language). Only the TextTable is rebuilt — it holds
// string COPIES, so no resolved Form pointer held by any controller moves
// (playerWeapon, effects... stay put; the full stack under `forms`
// re-resolves gated on the next scene enter as always). The re-gated
// stack resolves into a TEMPORARY database texts.build reads once; the
// data-loc pass then re-runs over every loaded document. C++-pushed model
// strings refresh on their next push (per frame for the HUD, on reopen
// for the screens; the options screen re-pushes right after this).
void LandscapeScene::applyLanguage() {
    const auto dataDir = platform::executableDir() / "data";
    const data::PluginConfig config = loadGatedPluginConfig(dataDir);
    const data::PluginStack stack =
        data::loadPluginStack(dataDir, config, formTypes);
    for (const str& error : stack.errors) {
        LOG_WARN("language switch: {}", error);
    }
    data::FormDatabase strings;
    data::resolve(data::pointersOf(stack), formTypes, strings);
    texts.build(strings);
    uiSystem.relocalize();
    LOG_INFO("Language '{}' applied live: {} strings", settings.language,
             texts.size());
}

// --- Console (nameplates -> GameHud) ----------------------

void LandscapeScene::createConsole() {
    // Infrastructure (session/VM/panel/visibility) lives in SceneConsole;
    // the scene registers the world commands onto its panel (world
    // commands are registered by the scene that owns a world; reflection
    // stays the backbone for get/set).
    ConsolePanel& panel = sceneConsole.create(forms, formTypes);
    // Pass triggers: a TriggerVolume snippet asks for a map crossing,
    // queued on the sandbox world. Deferred to the end of frame: the
    // trigger fires mid-ECS-iteration and the swap tears the world down
    // (the flecs locked-storage rule).
    sceneConsole.vm()->bindMapTravel(
        [this](i32 mx, i32 mz, f32 x, f32 z, bool hasArrival) {
            if (!sandboxActive) {
                return;
            }
            sandboxWorld.requestTravel(mx, mz, hasArrival, Vec2 { x, z });
        });
    // Ability scripts act on the world through these (chantier
    // ESPRITS): aim() reads the eye ray now, spirit.spawn queues.
    sceneConsole.vm()->bindWorldActions(script::Vm::WorldActions {
        [this] { return aimGround(); },
        [this](const std::string& kindName, f32 x, f32 z, f32 rate,
               f32 radius, f32 seconds) {
            const auto kind = render::terrain::spiritFromName(kindName);
            if (kind == render::terrain::SpiritKind::kCount) {
                LOG_WARN("spirit.spawn: unknown spirit '{}'", kindName);
                return;
            }
            spiritDirector.queueSource(kind, x, z, rate, radius, seconds);
        },
        [this](const std::string& kindName, f32 speed, f32 rate, f32 radius,
               f32 seconds) {
            const auto kind = render::terrain::spiritFromName(kindName);
            if (kind == render::terrain::SpiritKind::kCount) {
                LOG_WARN("spirit.jet: unknown spirit '{}'", kindName);
                return;
            }
            spiritDirector.queueJet(kind, speed, rate, radius, seconds);
        },
        nullptr, // push_terrain arrives with the earth brick
    });
    // Chantier ESPRITS dev path (no ability, no Lua): place/list/clear
    // spirit sources. `spirit spawn Water <x> <z> [rate] [radius] [s]`.
    panel.addCommand("spirit", [this](const str& args) -> str {
        std::istringstream in { args };
        str verb;
        in >> verb;
        if (verb == "list") {
            str out;
            for (const auto& e : spiritDirector.list().entries()) {
                const str life =
                    e.source.remaining < 0.0f
                        ? str { "permanent" }
                        : std::to_string(
                              static_cast<i32>(e.source.remaining)) +
                              " s";
                char line[160];
                std::snprintf(line, sizeof(line),
                              "%s (%.0f, %.0f) rate %.2f r %.1f %s\n",
                              str { render::terrain::spiritName(
                                        e.source.kind) }
                                  .c_str(),
                              e.source.x, e.source.z, e.source.rate,
                              e.source.radius, life.c_str());
                out += line;
            }
            return out.empty() ? str { "no spirit source" } : out;
        }
        if (verb == "clear") {
            resetWorldFx(SpiritDirector::ResetReason::ConsoleClear);
            return "spirit sources cleared";
        }
        if (verb == "throw") { // the spell in hand, as its key does
            f32 held = 0.0f;
            in >> held; // seconds the key stays down (a channelled spell)
            scriptCastSeconds = held;
            spiritDirector.cast(makeSpiritContext());
            return "cast";
        }
        if (verb == "cast") {
            str editorId;
            in >> editorId;
            const auto* ability =
                data::findByEditorId<gameplay::AbilityForm>(forms, editorId);
            if (!ability) {
                return "no AbilityForm named '" + editorId + "'";
            }
            spiritDirector.selectSpell(ability);
            return "Q now casts " + editorId + " (" +
                   spiritDirector.currentSpellName(forms, texts) + ")";
        }
        if (verb != "spawn") {
            return "usage: spirit spawn <Water|...> <x> <z> [rate] "
                   "[radius] [seconds] | spirit cast <AbilityEditorId> | spirit throw [held s] | "
                   "spirit list | spirit clear";
        }
        str kindName;
        f32 x = 0.0f;
        f32 z = 0.0f;
        f32 rate = 3.0f;
        f32 radius = 2.0f;
        f32 seconds = 10.0f;
        in >> kindName >> x >> z >> rate >> radius >> seconds;
        const auto kind = render::terrain::spiritFromName(kindName);
        if (kind == render::terrain::SpiritKind::kCount) {
            return "unknown spirit '" + kindName + "'";
        }
        if (kind == render::terrain::SpiritKind::Water &&
            !renderer.waterSystem().simIsValid()) {
            return "water sources need the live water sim";
        }
        const core::Guid id = spiritDirector.spawn(
            kind, x, z, rate, radius, seconds, activeWorldspaceGuid());
        pushRuntimeWaterSources();
        return "spirit " + kindName + " placed at (" +
               std::to_string(static_cast<i32>(x)) + ", " +
               std::to_string(static_cast<i32>(z)) + ") id " +
               id.toString();
    });
    panel.addCommand("spawn", [this](const str& args) -> str {
        if (args.empty()) {
            return "usage: spawn <EditorId>";
        }
        const data::Form* base = nullptr;
        for (u32 i = 1; i <= forms.count(); ++i) {
            const data::Form* form = forms.get(data::FormHandle { i });
            if (form && form->editorId == args) {
                base = form;
                break;
            }
        }
        if (!base) {
            return "no form named '" + args + "'";
        }
        Vec3 forward = flyCamera.camera.forward();
        forward.y = 0.0f;
        if (glm::dot(forward, forward) < 1e-4f) {
            forward = { 0.0f, 0.0f, -1.0f };
        }
        const Vec3 origin =
            (mode == SceneMode::Play) && playerController.body()
                ? playerController.body()->position()
                : flyCamera.camera.position;
        Vec3 position = origin + glm::normalize(forward) * 3.0f;
        position.y =
            render::terrain::height(terrainParams, position.x, position.z);
        world::ReferenceForm reference;
        reference.id = core::Guid::generate(); // transient (not a record)
        reference.baseForm = base->id;
        reference.position = position;
        world::SpawnContext spawnCtx { world, forms, categories };
        const ecs::Entity entity =
            spawner.spawn(spawnCtx, reference, ecs::Entity {});
        if (!entity.is_alive()) {
            return "'" + args + "' is not a spawnable category";
        }
        streaming.snapCellEntities(makeStreamingContext());
        refreshNpcs(engine->getDevice()); // actors need their rig/brain
        return "spawned " + args + " (transient — not saved)";
    });
    // `capture <file.png>` writes the rendered frame to a file, read back
    // from the GPU targets (render::FrameCapture) — never from the screen.
    panel.addCommand("capture", [this](const str& args) -> str {
        if (args.empty()) {
            return "usage: capture <file.png>";
        }
        return renderer.requestCapture(args)
                   ? "capture requested: " + args
                   : "capture unavailable (pending, or no compute)";
    });
    panel.addCommand("skyambient", [this](const str& args) -> str {
        // skyambient <0|1> [level] [colour]: the panel's "Directional
        // sky ambient (A/B)" and its two sliders.
        std::istringstream in { args };
        i32 on = -1;
        if (!(in >> on) || (on != 0 && on != 1)) {
            return "usage: skyambient <0|1> [level 0-1] [colour 0-1]";
        }
        renderer.tuning.skyAmbient = on == 1;
        if (f32 level = 0.0f; in >> level) {
            renderer.tuning.skyAmbientEnergy = glm::clamp(level, 0.0f, 1.0f);
        }
        if (f32 colour = 0.0f; in >> colour) {
            renderer.tuning.skyAmbientTint = glm::clamp(colour, 0.0f, 1.0f);
        }
        return renderer.tuning.skyAmbient ? "sky ambient: directional"
                                          : "sky ambient: single colour";
    });
    panel.addCommand("skybounce", [this](const str& args) -> str {
        // skybounce <0|1> [slope]: the panel's "Baked sun bounce (A/B)"
        // and its slope-return strength.
        std::istringstream in { args };
        i32 on = -1;
        if (!(in >> on) || (on != 0 && on != 1)) {
            return "usage: skybounce <0|1> [slope 0-3]";
        }
        renderer.tuning.skyBounceBaked = on == 1;
        if (f32 slope = 0.0f; in >> slope) {
            renderer.tuning.skyBounceSlope = glm::clamp(slope, 0.0f, 3.0f);
        }
        return on == 1 ? "sun bounce: baked" : "sun bounce: flat ground";
    });
    panel.addCommand("screengi", [this](const str& args) -> str {
        // screengi <0|1> [directions] [steps]: the panel's "Screen-space
        // bounce (A/B)" and its two cost knobs.
        std::istringstream in { args };
        i32 on = -1;
        if (!(in >> on) || (on != 0 && on != 1)) {
            return "usage: screengi <0|1> [directions 1-4] [steps 2-12]";
        }
        renderer.tuning.screenGi = on == 1;
        if (i32 slices = 0; in >> slices) {
            renderer.tuning.screenGiSlices = glm::clamp(slices, 1, 4);
        }
        if (i32 steps = 0; in >> steps) {
            renderer.tuning.screenGiSteps = glm::clamp(steps, 2, 12);
        }
        return on == 1 ? "screen bounce: on" : "screen bounce: off";
    });
    panel.addCommand("cloudmarch", [this](const str& args) -> str {
        // cloudmarch <1|2|4>: the sky clouds march one pixel in N per
        // frame (the Fog & clouds panel's knob).
        if (args != "1" && args != "2" && args != "4") {
            return "usage: cloudmarch <1|2|4>";
        }
        renderer.tuning.skyCloudAmortize = std::stoi(args);
        return "cloud march: 1 pixel in " + args;
    });
    panel.addCommand("cloudsea", [this](const str& args) -> str {
        // cloudsea <swell> [slope] [trough]: the sea of clouds' modelling.
        std::istringstream in { args };
        f32 swell = 0.0f;
        if (!(in >> swell)) {
            return "usage: cloudsea <swell 0-0.8> [slope 0-1] [trough 0-1]";
        }
        renderer.tuning.skyCloudSheetSwell = glm::clamp(swell, 0.0f, 0.8f);
        if (f32 v = 0.0f; in >> v) {
            renderer.tuning.skyCloudSheetSlope = glm::clamp(v, 0.0f, 1.0f);
            if (in >> v) {
                renderer.tuning.skyCloudSheetTrough = glm::clamp(v, 0.0f, 1.0f);
            }
        }
        return "cloud sea set";
    });
    panel.addCommand("farrelief", [this](const str& args) -> str {
        // farrelief <0|1>: the panel's "Far relief shadows (A/B)".
        if (args != "0" && args != "1") {
            return "usage: farrelief <0|1>";
        }
        renderer.tuning.farReliefLight = args == "1";
        return args == "1" ? "far relief shadows on" : "far relief shadows off";
    });
    panel.addCommand("air", [this](const str& args) -> str {
        // air <0|1> [density]: the sky scattered by the air against the
        // painted one, and how much thicker than the real one the air is.
        std::istringstream in { args };
        i32 on = -1;
        if (!(in >> on) || (on != 0 && on != 1)) {
            return "usage: air <0|1> [density 0-10]";
        }
        renderer.tuning.scatteredSky = on == 1;
        if (f32 density = 0.0f; in >> density) {
            renderer.tuning.airDensity = glm::clamp(density, 0.0f, 10.0f);
        }
        return on == 1 ? "sky: scattered by the air" : "sky: painted";
    });
    panel.addCommand("localexpo", [this](const str& args) -> str {
        // localexpo <0|1> [shadows] [highlights] [detail]
        auto& t = renderer.tuning;
        std::istringstream in { args };
        if (i32 on = 0; in >> on) {
            t.localExposure = on != 0;
        }
        for (f32* knob :
             { &t.localShadows, &t.localHighlights, &t.localDetail }) {
            if (f32 value = 0.0f; in >> value) {
                *knob = value;
            }
        }
        return std::format("local exposure {}: shadows {:.2f}, highlights "
                           "{:.2f}, detail {:.2f}",
                           t.localExposure ? "on" : "off", t.localShadows,
                           t.localHighlights, t.localDetail);
    });
    panel.addCommand("reflect", [this](const str& args) -> str {
        // reflect <sky> [sun] [leaf]: what ordinary matter mirrors of the
        // sky and of the sun, and the light through leaves (0 = off).
        auto& t = renderer.tuning;
        std::istringstream in { args };
        if (f32 value = 0.0f; in >> value) {
            t.reflectSky = t.reflectSun = t.leafTranslucency = value;
        }
        if (f32 value = 0.0f; in >> value) {
            t.reflectSun = value;
        }
        if (f32 value = 0.0f; in >> value) {
            t.leafTranslucency = value;
        }
        return std::format("reflections: sky {:.2f}, sun {:.2f}, leaves {:.2f}",
                           t.reflectSky, t.reflectSun, t.leafTranslucency);
    });
    panel.addCommand("ssao", [this](const str& args) -> str {
        // ssao <0|1>: the Post-processing panel's SSAO toggle.
        if (args != "0" && args != "1") {
            return "usage: ssao <0|1>";
        }
        renderer.tuning.ssao = args == "1";
        return args == "1" ? "ssao on" : "ssao off";
    });
    panel.addCommand("debugbuffer", [this](const str& args) -> str {
        // debugbuffer <n>: the Post-processing panel's "Debug buffer".
        std::istringstream in { args };
        i32 index = 0;
        if (!(in >> index) || index < 0 || index > 7) {
            return "usage: debugbuffer <0-7>";
        }
        renderer.tuning.debugBuffer = index;
        return "debug buffer " + std::to_string(index);
    });
    panel.addCommand("gi", [this](const str& args) -> str {
        // gi <0|1>: classic ambient / radiance cascades (the panel's
        // technique choice).
        if (args != "0" && args != "1") {
            return "usage: gi <0|1>";
        }
        renderer.giTuning().technique =
            args == "1" ? render::GiTechnique::RadianceCascades
                        : render::GiTechnique::Classic;
        return args == "1" ? "gi: radiance cascades" : "gi: classic";
    });
    panel.addCommand("tp", [this](const str& args) -> str {
        std::istringstream in { args };
        f32 x = 0.0f, z = 0.0f;
        str word;
        if (std::istringstream { args } >> word; word == "start") {
            // Back to the session's start point (the validated sandbox
            // spawn — stable per seed).
            if (!sandboxActive || !sandboxWorld.spawnValid()) {
                return "no start point in this mode";
            }
            x = sandboxWorld.spawn().x;
            z = sandboxWorld.spawn().z;
        } else if (!(in >> x >> z)) {
            return "usage: tp <x> <z> | tp start";
        }
        const f32 y = render::terrain::height(terrainParams, x, z) + 0.5f;
        if ((mode == SceneMode::Play) && playerController.body()) {
            playerController.spawnBody(*physics, Vec3 { x, y, z });
        } else {
            flyCamera.camera.position = { x, y + gameTuning.feel.eyeHeight, z };
        }
        char out[64];
        std::snprintf(out, sizeof(out), "teleported to %.0f %.0f", x, z);
        return out;
    });
    // The free camera placed and aimed: `look x z up tx tz [tup]` stands
    // it `up` metres over the ground at (x, z), looking at the point `tup`
    // metres over the ground at (tx, tz) — 1 m by default, more to aim at
    // the sky. Leaves Play for Spectator.
    panel.addCommand("look", [this](const str& args) -> str {
        std::istringstream in { args };
        f32 x = 0.0f, z = 0.0f, up = 0.0f, tx = 0.0f, tz = 0.0f;
        if (!(in >> x >> z >> up >> tx >> tz)) {
            return "usage: look <x> <z> <up> <targetX> <targetZ> [targetUp]";
        }
        f32 targetUp = 1.0f;
        if (f32 given = 0.0f; in >> given) {
            targetUp = given;
        }
        if (mode != SceneMode::Spectator) {
            restoreMode(SceneMode::Spectator);
        }
        const Vec3 eye { x, render::terrain::height(terrainParams, x, z) + up,
                         z };
        const Vec3 target {
            tx, render::terrain::height(terrainParams, tx, tz) + targetUp, tz
        };
        const Vec3 look = glm::normalize(target - eye);
        flyCamera.camera.position = eye;
        flyCamera.camera.yaw = std::atan2(look.x, -look.z);
        flyCamera.camera.pitch = std::asin(look.y);
        return "camera placed";
    });
    // `gpuperf`: the GPU frame time over the probe's window and its
    // costliest passes; `gpuperf reset` starts a new window.
    panel.addCommand("gpuperf", [this](const str& args) -> str {
        render::GpuProbe& probe = renderer.gpuTimings();
        if (!probe.active()) {
            return "no GPU timer queries on this device";
        }
        if (args.find("reset") != str::npos) {
            probe.resetWindow();
            return "gpu window reset";
        }
        str out = std::format("GPU frame {:.2f} ms avg, {:.2f} max;",
                              probe.frameAverageMs(), probe.frameMaxMs());
        for (const render::GpuProbe::PassRow& row : probe.rows()) {
            if (row.stats.averageMs >= 0.05) {
                out += std::format(" {} {:.2f}", row.name,
                                   row.stats.averageMs);
            }
        }
        const auto& vegetation = renderer.vegetationSystem();
        out += std::format("; vegetation triangles drawn {}",
                           vegetation.indicesThisFrame() / 3);
        out += std::format("; grass blades drawn {}",
                           renderer.grassSystem().bladesThisFrame());
        return out;
    });
    // `jobs [reset]`: what the workers have done since the last reset, the
    // dearest first, and what still waits in their one queue: everything
    // that streams in stands in it.
    panel.addCommand("jobs", [this](const str& args) -> str {
        core::JobSystem* const jobs = renderer.jobs();
        if (jobs == nullptr) {
            return "no workers";
        }
        jobs->probe().drain();
        if (args.starts_with("reset")) {
            jobs->probe().resetWindow();
            jobsSince = core::clockNow();
            return "jobs: counting";
        }
        vector<core::JobProbe::Row> rows = jobs->probe().rows();
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
            return a.totalMs > b.totalMs;
        });
        const f64 seconds = core::millisecondsSince(jobsSince) / 1000.0;
        str line = std::format(
            "jobs: {:.1f} s, {} waiting, {} terrain and {} plant chunks;",
            seconds, jobs->queued(), renderer.terrainSystem().chunkTops().size(),
            renderer.vegetationSystem().residentChunkCount());
        for (const core::JobProbe::Row& row : rows) {
            line += std::format(" {} {:.2f} s ({} of {:.0f} ms, {:.0f} most),",
                                row.name, row.totalMs / 1000.0, row.runs,
                                row.averageMs(), row.maxMs);
        }
        return line;
    });
    // `cpuperf`: the main thread's scopes over the probe's last window
    // (the frame period first; scopes nest, so they do not sum to it).
    panel.addCommand("cpuperf", [this](const str&) -> str {
        if (frameProbe.rows().empty()) {
            return "cpu window not full yet";
        }
        str out = "CPU ms avg/max:";
        for (const core::FrameProbe::Row& row : frameProbe.rows()) {
            if (row.maxMs >= 0.05) {
                out += std::format(" {} {:.2f}/{:.2f}", row.name,
                                   row.averageMs, row.maxMs);
            }
        }
        return out;
    });
    // `freeze [off]`: hold the clocks (shader time, wind and clouds, the
    // hour) so two captures of one view differ only by what was changed.
    panel.addCommand("freeze", [this](const str& args) -> str {
        renderClockFrozen = args.find("off") == str::npos;
        return renderClockFrozen ? "render clocks frozen"
                                 : "render clocks running";
    });
    // `cliffs <reach> [far reach] [far least cut]
    // [stones up to]`: where a
    // cliff changes form, to compare the forms from one spot.
    panel.addCommand("cliffs", [this](const str& args) -> str {
        std::istringstream in { args };
        auto& veg = renderer.vegetationSystem();
        in >> veg.cliffs.reach >> veg.farCliffs.reach >> veg.farCliffs.leastCut >>
            veg.cliffs.stoneDistance;
        const auto held = veg.cliffBytes();
        const auto mega = [](u64 bytes) {
            return static_cast<f64>(bytes) / 1.0e6;
        };
        return std::format("blocks to {:.0f} m, far ones to "
                           "{:.0f} m less cuts under {:.1f} m; {} tiles, {} "
                           "triangles; stones up to {:.0f} m, {} triangles; {} "
                           "chunks awaited; {:.1f} MB of blocks, {:.1f} of "
                           "far tiles, {:.1f} of stones",
                           veg.cliffs.reach,
                           veg.farCliffs.reach, veg.farCliffs.leastCut,
                           veg.farCliffTileCount(),
                           veg.farCliffTriangleCount(),
                           veg.cliffs.stoneDistance,
                           veg.cliffStoneTriangleCount(),
                           veg.cliffChunksAwaited(), mega(held.blocks),
                           mega(held.tiles), mega(held.stones));
    });
    // `watersim <0-3>`: the panel's "Sim mode"; 1 = the baked water alone, to
    // tell which of the two draws a thing.
    panel.addCommand("watersim", [this](const str& args) -> str {
        std::istringstream in { args };
        i32 shown = 0;
        if (!(in >> shown) || shown < 0 || shown > 3) {
            return "usage: watersim <0 both | 1 baked | 2 seam | 3 volumes>";
        }
        renderer.waterSystem().simConfig().debugMode = shown;
        return "sim mode " + std::to_string(shown);
    });
    // `drowned`: the trees and shrubs of the chunks around that stand in
    // water, by the bodies the scatter knows and by the water one sees.
    panel.addCommand("drowned", [this](const str&) -> str {
        using Veg = render::VegetationSystem;
        const render::terrain::WaterQuery seen = makeWaterQuery();
        const i32 cx = static_cast<i32>(
            std::floor(flyCamera.camera.position.x / 64.0f));
        const i32 cz = static_cast<i32>(
            std::floor(flyCamera.camera.position.z / 64.0f));
        str out = std::format("sim {};", seen.sim ? "on" : "off");
        const auto census = [&](const char* name, u32 first, u32 end) {
            u32 all = 0;
            u32 known = 0;
            u32 wet = 0;
            f32 deepest = 0.0f;
            Vec3 where { 0.0f };
            for (i32 dz = -3; dz <= 3; ++dz) {
                for (i32 dx = -3; dx <= 3; ++dx) {
                    const auto props =
                        render::scatterProps(terrainParams, cx + dx, cz + dz);
                    for (u32 v = first; v < end; ++v) {
                        for (const auto& prop : props[v]) {
                            const Vec3 at { prop.positionScale };
                            const f32 ground = render::terrain::height(
                                terrainParams, at.x, at.z);
                            ++all;
                            known += render::terrain::underLocalWater(
                                         terrainParams, at.x, at.z, ground,
                                         0.0f)
                                         ? 1
                                         : 0;
                            const auto surface =
                                render::terrain::waterSurfaceQuery(
                                    seen, at.x, at.z, ground);
                            if (surface && *surface - ground > 0.1f) {
                                ++wet;
                                if (*surface - ground > deepest) {
                                    deepest = *surface - ground;
                                    where = at;
                                }
                            }
                        }
                    }
                }
            }
            out += std::format(" {} {}: {} in known water, {} in water seen "
                               "(deepest {:.1f} m at {:.0f} {:.0f});",
                               all, name, known, wet, deepest, where.x,
                               where.z);
        };
        census("trees", 0, Veg::kTreeVariants);
        census("shrubs", Veg::kFirstBush, Veg::kFirstBush + Veg::kBushVariants);
        return out;
    });
    // `totree <variant> [distance]`: in front of the nearest tree of that
    // variant slot (bush slots follow the rocks'), as a walker sees it.
    panel.addCommand("totree", [this](const str& args) -> str {
        std::istringstream in { args };
        u32 variant = 0;
        f32 away = 12.0f;
        in >> variant >> away;
        if (variant >= render::VegetationSystem::kVariantCount) {
            return "no such variant";
        }
        const Vec3 from = flyCamera.camera.position;
        const i32 cx = static_cast<i32>(std::floor(from.x / 64.0f));
        const i32 cz = static_cast<i32>(std::floor(from.z / 64.0f));
        f32 best = 1e18f;
        Vec4 at { 0.0f };
        for (i32 dz = -5; dz <= 5; ++dz) {
            for (i32 dx = -5; dx <= 5; ++dx) {
                const auto props =
                    render::scatterProps(terrainParams, cx + dx, cz + dz);
                for (const auto& tree : props[variant]) {
                    const Vec3 to = Vec3 { tree.positionScale } - from;
                    if (glm::dot(to, to) < best) {
                        best = glm::dot(to, to);
                        at = tree.positionScale;
                    }
                }
            }
        }
        if (best > 1e17f) {
            return "none within 350 m";
        }
        if (mode != SceneMode::Spectator) {
            restoreMode(SceneMode::Spectator);
        }
        // From where the camera was, so a second call steps closer.
        const Vec2 side =
            glm::normalize(Vec2 { from.x - at.x, from.z - at.z } + 1e-4f);
        const f32 x = at.x + side.x * away;
        const f32 z = at.z + side.y * away;
        const Vec3 eye { x, render::terrain::height(terrainParams, x, z) + 1.7f,
                         z };
        const Vec3 look = glm::normalize(
            Vec3 { at.x, at.y + 0.35f * away, at.z } - eye);
        flyCamera.camera.position = eye;
        flyCamera.camera.yaw = std::atan2(look.x, -look.z);
        flyCamera.camera.pitch = std::asin(look.y);
        return std::format("variant {} at {:.0f} {:.0f}, scale {:.2f}", variant,
                           at.x, at.z, at.w);
    });
    // `season <autumn 0..1> [leaf fall 0..1]`: the trees through the year.
    panel.addCommand("season", [this](const str& args) -> str {
        std::istringstream in { args };
        f32 autumn = 0.0f;
        f32 fall = 0.0f;
        in >> autumn >> fall;
        renderer.tuning.seasonAutumn = glm::clamp(autumn, 0.0f, 1.0f);
        renderer.tuning.seasonLeafFall = glm::clamp(fall, 0.0f, 1.0f);
        return std::format("autumn {:.2f}, leaves fallen {:.2f}",
                           renderer.tuning.seasonAutumn,
                           renderer.tuning.seasonLeafFall);
    });
    // `ssdm <mode 0..2> [metres]`: the screen relief, live.
    panel.addCommand("ssdm", [this](const str& args) -> str {
        std::istringstream in { args };
        if (i32 to = 0; in >> to) {
            renderer.tuning.ssdmMode = glm::clamp(to, 0, 2);
        }
        if (f32 metres = 0.0f; in >> metres) {
            renderer.tuning.ssdmAmp = glm::clamp(metres, 0.0f, 0.3f);
        }
        return std::format("screen relief: mode {}, {:.2f} m",
                           renderer.tuning.ssdmMode, renderer.tuning.ssdmAmp);
    });
    // `ssdmwalk [on|off]`: resolve the screen relief by the quadtree
    // walk instead of the scatter compute — the two must give one image.
    panel.addCommand("ssdmwalk", [this](const str& args) -> str {
        render::SsdmChain& chain = renderer.ssdmChain();
        chain.forceWalk(args.find("off") == str::npos);
        return chain.walking() ? "screen relief: quadtree walk"
                               : "screen relief: scatter compute";
    });
    // `grasslod <turfReach> <thinStart> <thinEnd> <farDensity> <fadeStart>
    // <fadeEnd>`: what the grass's cost hangs on, to measure it.
    panel.addCommand("grasslod", [this](const str& args) -> str {
        std::istringstream in { args };
        render::GrassRenderTuning& grass = renderer.grassRenderTuning();
        in >> grass.turfReach >> grass.thinStart >> grass.thinEnd >>
            grass.farDensity >> grass.fadeStart >> grass.fadeEnd;
        return std::format("turf {:.0f} m, thins {:.0f}-{:.0f} m to {:.2f}, "
                           "sinks {:.0f}-{:.0f} m",
                           grass.turfReach, grass.thinStart, grass.thinEnd,
                           grass.farDensity, grass.fadeStart, grass.fadeEnd);
    });
    // `flora`: the climate under the camera, and what it lets grow.
    // `flora <temperature> <wetness> [forest]`: first goes to the nearest
    // gentle, dry, grassy ground of that climate, at a walker's height.
    panel.addCommand("flora", [this](const str& args) -> str {
        std::istringstream in { args };
        if (f32 warm = 0.0f, wet = 0.0f; in >> warm >> wet) {
            f32 wood = 0.0f;
            in >> wood;
            const Vec3 from = flyCamera.camera.position;
            const auto suits = [&](f32 x, f32 z) {
                const auto fields =
                    render::terrain::regionFieldsAt(terrainParams, x, z);
                const f32 h = render::terrain::height(terrainParams, x, z);
                const Vec3 n = render::terrain::normal(terrainParams, x, z);
                return std::abs(fields.temperature - warm) < 0.08f &&
                       std::abs(fields.biomeWetness - wet) < 0.1f &&
                       n.y > 0.965f && h > terrainParams.seaLevel + 3.0f &&
                       h < terrainParams.snowLine + fields.snowLineOffset -
                               60.0f &&
                       std::abs(render::forestAt(terrainParams, x, z) - wood) <
                           0.25f &&
                       !render::terrain::underLocalWater(terrainParams, x, z, h,
                                                         1.0f) &&
                       render::terrain::materialWeightsAt(terrainParams, x, z,
                                                          h, n)
                               .grass > 0.3f;
            };
            bool found = false;
            for (i32 ring = 1; ring < 100 && !found; ++ring) {
                const i32 around = ring * 8;
                for (i32 i = 0; i < around && !found; ++i) {
                    const f32 a = core::kTau * static_cast<f32>(i) /
                                  static_cast<f32>(around);
                    const f32 x =
                        from.x + std::cos(a) * static_cast<f32>(ring) * 40.0f;
                    const f32 z =
                        from.z + std::sin(a) * static_cast<f32>(ring) * 40.0f;
                    if (suits(x, z)) {
                        if (mode != SceneMode::Spectator) {
                            restoreMode(SceneMode::Spectator);
                        }
                        flyCamera.camera.position = {
                            x,
                            render::terrain::height(terrainParams, x, z) + 1.6f,
                            z
                        };
                        flyCamera.camera.pitch = glm::radians(-14.0f);
                        found = true;
                    }
                }
            }
            if (!found) {
                return "no such ground within 4 km";
            }
        }
        const Vec3& at = flyCamera.camera.position;
        const auto& flora = renderer.grassScatterTuning().flora;
        if (!flora) {
            return "no flora";
        }
        const auto fields =
            render::terrain::regionFieldsAt(terrainParams, at.x, at.z);
        const render::GrassClimate climate {
            .temperature = fields.temperature,
            .wetness = fields.biomeWetness,
            .forest = render::forestAt(terrainParams, at.x, at.z),
            .altitude =
                render::terrain::height(terrainParams, at.x, at.z) -
                (terrainParams.snowLine + fields.snowLineOffset)
        };
        str out = std::format("temperature {:.2f}, wetness {:.2f}, forest "
                              "{:.2f}, {:.0f} m from the snow line;",
                              climate.temperature, climate.wetness,
                              climate.forest, climate.altitude);
        for (size_t i = 0; i < flora->species.size(); ++i) {
            const auto& species = flora->species[i];
            if (const f32 fit = render::grassHabitat(species, climate);
                fit > 0.0f) {
                out += std::format(" #{} {} {:.0f} cm: {:.2f};", i,
                                   species.tier == render::GrassTier::Turf
                                       ? "turf"
                                       : "tall",
                                   species.height * 100.0f, fit);
            }
        }
        return out;
    });
    // `renderscale [0.5..1]`: the scene's resolution against the window's
    // (the "Render scale" slider), for scripted measurements.
    panel.addCommand("renderscale", [this](const str& args) -> str {
        if (!args.empty()) {
            renderer.tuning.renderScale =
                glm::clamp(std::strtof(args.c_str(), nullptr), 0.5f, 1.0f);
        }
        return std::format("render scale {:.2f}", renderer.tuning.renderScale);
    });
    // `drift [deg/s] [m/s]`: turn and advance the free camera by itself, to
    // judge or capture a picture in motion; alone, stops.
    panel.addCommand("drift", [this](const str& args) -> str {
        std::istringstream in { args };
        cameraDrift = Vec2 { 0.0f };
        in >> cameraDrift.x >> cameraDrift.y;
        return std::format("camera drift {:.1f} deg/s, {:.1f} m/s",
                           cameraDrift.x, cameraDrift.y);
    });
    // `taa [on|off|share <x>|range <x>|sharp <x>|mip <x>]`: temporal
    // anti-aliasing and its knobs (TemporalAa).
    panel.addCommand("taa", [this](const str& args) -> str {
        render::TemporalAa& taa = renderer.temporalAntiAliasing();
        std::istringstream in { args };
        str what;
        f32 value = 0.0f;
        in >> what >> value;
        if (what == "on" || what == "off") {
            renderer.tuning.temporalAa = what == "on";
        } else if (what == "share") {
            taa.newShare = value;
        } else if (what == "range") {
            taa.colourRange = value;
        } else if (what == "sharp") {
            renderer.tuning.temporalSharpening = value;
        } else if (what == "mip") {
            renderer.tuning.temporalMipBias = value;
        }
        return std::format("temporal AA {}: share {:.2f}, range {:.2f}, "
                           "sharpening {:.2f}, mip bias {:.2f}",
                           renderer.tuning.temporalAa ? "on" : "off",
                           taa.newShare, taa.colourRange,
                           renderer.tuning.temporalSharpening,
                           renderer.tuning.temporalMipBias);
    });
    // `leaveout [part ...]`: draw the frame without these parts, to know
    // what they cost where a pass cannot be timed inside; alone, draws
    // everything again.
    panel.addCommand("leaveout", [this](const str& args) -> str {
        using Renderer = render::WorldRenderer;
        std::istringstream in { args };
        str part;
        u32 bits = 0;
        while (in >> part) {
            const auto* at = std::find(std::begin(Renderer::kFramePartNames),
                                       std::end(Renderer::kFramePartNames),
                                       part);
            if (at == std::end(Renderer::kFramePartNames)) {
                str names;
                for (const std::string_view name : Renderer::kFramePartNames) {
                    names += str { " " } + str { name };
                }
                return "parts:" + names;
            }
            bits |= 1u << (at - std::begin(Renderer::kFramePartNames));
        }
        renderer.tuning.leaveOut = bits;
        return bits ? "left out: " + args : str { "whole frame" };
    });
    // `vegload`: the vegetation ring's triangles by variant and level.
    panel.addCommand("vegload", [this](const str&) -> str {
        return renderer.vegetationSystem().describeLoad(
            flyCamera.camera.position);
    });
    // `cliffcheck`: the first call turns the cliffs' audit on (they are
    // rebuilt); later calls list the stone found over paths, rivers and
    // lakes around the camera, the largest first.
    panel.addCommand("cliffcheck", [this](const str&) -> str {
        auto& vegetation = renderer.vegetationSystem();
        if (!vegetation.cliffs.audit) {
            vegetation.cliffs.audit = true;
            return "cliff audit on: the cliffs are rebuilding, call again";
        }
        using Fault = render::VegetationSystem::CliffFault;
        const vector<Fault> faults = vegetation.cliffFaults();
        u32 chunks[3] {};
        for (const Fault& fault : faults) {
            ++chunks[static_cast<u32>(fault.kind)];
        }
        static constexpr const char* kNames[] { "path", "river", "lake" };
        char line[160];
        std::snprintf(line, sizeof(line),
                      "%u cliff chunks; stone over a path in %u, over a "
                      "river in %u, over a lake in %u",
                      vegetation.cliffChunkCount(), chunks[0], chunks[1],
                      chunks[2]);
        str out = line;
        u32 listed = 0;
        for (const Fault& fault : faults) {
            if (fault.kind == Fault::Kind::Lake || listed == 40) {
                continue;
            }
            std::snprintf(line, sizeof(line), "\n  %s at %.0f %.0f %.0f (%u points)",
                          kNames[static_cast<u32>(fault.kind)], fault.at.x,
                          fault.at.y, fault.at.z, fault.points);
            out += line;
            ++listed;
        }
        return out;
    });
    // `lookat x y z tx ty tz`: the free camera at a point of the world,
    // aimed at another — the three numbers the status bar shows.
    panel.addCommand("lookat", [this](const str& args) -> str {
        std::istringstream in { args };
        Vec3 eye { 0.0f };
        Vec3 target { 0.0f };
        if (!(in >> eye.x >> eye.y >> eye.z >> target.x >> target.y >>
              target.z) ||
            glm::distance(eye, target) < 1.0e-3f) {
            return "usage: lookat <x> <y> <z> <targetX> <targetY> <targetZ>";
        }
        if (mode != SceneMode::Spectator) {
            restoreMode(SceneMode::Spectator);
        }
        const Vec3 look = glm::normalize(target - eye);
        flyCamera.camera.position = eye;
        flyCamera.camera.yaw = std::atan2(look.x, -look.z);
        flyCamera.camera.pitch = std::asin(look.y);
        return "camera placed";
    });
    // `rockfield [chunks] [boulders|outcrops|cliffs] [metres]` finds the
    // chunk richest in boulders (or in sown outcrops, or in steep
    // ground) within that many chunks of the camera (12 by default) and
    // stands the free camera that far out from it — where to judge the
    // scree fields and the cliffs. Asked for cliffs while playing, it
    // stands the traveler at the foot of the face instead.
    panel.addCommand("sloperocks", [this](const str& args) -> str {
        // sloperocks <share 0..1> [smallest largest]: the panel's "Rocks on
        // the slopes", by script.
        std::istringstream in { args };
        if (!(in >> tuning.slopeRocks)) {
            return "usage: sloperocks <0..1> [smallest largest (m)]";
        }
        f32 smallest = 0.0f;
        f32 largest = 0.0f;
        if (in >> smallest >> largest) {
            tuning.slopeRockSizeMin = smallest;
            tuning.slopeRockSizeMax = largest;
        }
        RenderTuningIo::applyRockTuning(terrainParams, tuning);
        rocksDirty = true;
        return "the slopes are scattered again";
    });
    panel.addCommand("rockfield", [this](const str& args) -> str {
        i32 reach = 12;
        std::istringstream in { args };
        if (i32 given = 0; in >> given) {
            reach = glm::clamp(given, 1, 24);
        }
        str what;
        in >> what;
        using Veg = render::VegetationSystem;
        const bool outcrops = what == "outcrops";
        const auto& rocks = Veg::familyTraits(
            outcrops ? Veg::PropFamily::Outcrop : Veg::PropFamily::Rock);
        const bool cliffs = what == "cliffs";
        // How far the camera stands.
        f32 back = cliffs ? 120.0f : outcrops ? 60.0f : 14.0f;
        if (f32 given = 0.0f; in >> given) {
            back = glm::clamp(given, 4.0f, 600.0f);
        }
        const f32 size = render::TerrainSystem::kChunkSize;
        const Vec3 from = flyCamera.camera.position;
        const i32 baseX = core::chunkCoordOf(from.x, size);
        const i32 baseZ = core::chunkCoordOf(from.z, size);
        u32 best = 0;
        Vec3 heart {};
        for (i32 dz = -reach; dz <= reach; ++dz) {
            for (i32 dx = -reach; dx <= reach; ++dx) {
                u32 count = 0;
                Vec3 sum {};
                if (cliffs) {
                    // Steep ground, read every 8 m.
                    for (f32 z = 4.0f; z < size; z += 8.0f) {
                        for (f32 x = 4.0f; x < size; x += 8.0f) {
                            const f32 wx =
                                static_cast<f32>(baseX + dx) * size + x;
                            const f32 wz =
                                static_cast<f32>(baseZ + dz) * size + z;
                            if (1.0f - render::terrain::normal(terrainParams,
                                                               wx, wz)
                                           .y >=
                                render::terrain::kWalkableSlope) {
                                sum += Vec3 { wx,
                                              render::terrain::height(
                                                  terrainParams, wx, wz),
                                              wz };
                                ++count;
                            }
                        }
                    }
                }
                const Veg::VariantBuckets buckets =
                    cliffs ? Veg::VariantBuckets {}
                           : render::scatterProps(terrainParams, baseX + dx,
                                                  baseZ + dz);
                for (u32 v = rocks.first; v < rocks.end(); ++v) {
                    for (const Veg::Instance& rock : buckets[v]) {
                        sum += Vec3 { rock.positionScale };
                        ++count;
                    }
                }
                if (count > best) {
                    best = count;
                    heart = sum / static_cast<f32>(count);
                }
            }
        }
        if (best == 0) {
            return "no boulder within reach";
        }
        // Out from the face the heart lies on, the way its normal leans.
        const Vec3 normal =
            render::terrain::normal(terrainParams, heart.x, heart.z);
        Vec2 out2 { normal.x, normal.z };
        out2 = glm::length(out2) > 0.05f ? glm::normalize(out2)
                                        : Vec2 { -0.7071f, -0.7071f };
        // While playing, the traveler is stood at the foot of the face:
        // the first ground out from it that one can walk on.
        if (cliffs && mode == SceneMode::Play && playerController.body()) {
            Vec2 foot { heart.x, heart.z };
            for (f32 d = 8.0f; d <= 400.0f; d += 4.0f) {
                foot = Vec2 { heart.x, heart.z } + out2 * d;
                if (1.0f - render::terrain::normal(terrainParams, foot.x,
                                                   foot.y)
                               .y <
                    0.5f * render::terrain::kWalkableSlope) {
                    break;
                }
            }
            playerController.spawnBody(
                *physics,
                Vec3 { foot.x,
                       render::terrain::height(terrainParams, foot.x,
                                               foot.y) +
                           0.5f,
                       foot.y });
            char out[96];
            std::snprintf(out, sizeof(out), "at the foot of a cliff, %.0f %.0f",
                          foot.x, foot.y);
            return out;
        }
        if (mode != SceneMode::Spectator) {
            restoreMode(SceneMode::Spectator);
        }
        const f32 ex = heart.x + out2.x * back;
        const f32 ez = heart.z + out2.y * back;
        const Vec3 eye {
            ex,
            glm::max(render::terrain::height(terrainParams, ex, ez) + 5.0f,
                     heart.y),
            ez
        };
        const Vec3 look = glm::normalize(heart - eye);
        flyCamera.camera.position = eye;
        flyCamera.camera.yaw = std::atan2(look.x, -look.z);
        flyCamera.camera.pitch = std::asin(look.y);
        char out[96];
        std::snprintf(out, sizeof(out), "%u %s around %.0f %.0f", best,
                      cliffs     ? "steep probes"
                      : outcrops ? "outcrops"
                                 : "boulders",
                      heart.x, heart.z);
        return out;
    });
    // `village` lists the active map's villages; `village <n>` stands
    // the traveler at the edge of the nth, looking at its heart.
    panel.addCommand("village", [this](const str& args) -> str {
        const world::VillageBuildingPlan* plan = villageBuildings.plan();
        if (plan == nullptr || plan->plan.lots.empty()) {
            return "no village on this map (a baked sandbox map has them)";
        }
        // A village's heart, from its lots: their mean.
        vector<Vec3> hearts(plan->states.size(), Vec3 { 0.0f });
        vector<u32> counts(plan->states.size(), 0);
        for (const auto& lot : plan->plan.lots) {
            hearts[lot.village] += lot.position;
            ++counts[lot.village];
        }
        std::istringstream in { args };
        u32 index = 0;
        if (!(in >> index)) {
            str out;
            for (size_t i = 0; i < hearts.size(); ++i) {
                if (counts[i] == 0) {
                    continue;
                }
                const Vec3 at = hearts[i] / static_cast<f32>(counts[i]);
                char line[128];
                std::snprintf(line, sizeof(line),
                              "%zu: %u buildings at %.0f %.0f, %s\n", i,
                              counts[i], at.x, at.z,
                              plan->states[i].inhabited ? "lived in"
                                                        : "abandoned");
                out += line;
            }
            return out;
        }
        if (index >= hearts.size() || counts[index] == 0) {
            return "no such village";
        }
        const Vec3 heart = hearts[index] / static_cast<f32>(counts[index]);
        const f32 x = heart.x, z = heart.z - 45.0f;
        const f32 y = render::terrain::height(terrainParams, x, z) + 0.5f;
        if ((mode == SceneMode::Play) && playerController.body()) {
            playerController.spawnBody(*physics, Vec3 { x, y, z });
        } else {
            flyCamera.camera.position = { x, y + 12.0f, z };
            flyCamera.camera.yaw = 0.0f;
            flyCamera.camera.pitch = -0.2f;
        }
        return "at village " + std::to_string(index);
    });
    // `dungeon <theme> [seed]` bakes a dungeon of that theme (its editor
    // id), stages it with its door where the camera is, and goes in.
    panel.addCommand("dungeon", [this](const str& args) -> str {
        std::istringstream in { args };
        str theme;
        u32 seed = 1;
        in >> theme >> seed;
        if (theme.empty()) {
            str names;
            data::forEach<data::DungeonThemeForm>(
                forms, [&](const data::DungeonThemeForm& form) {
                    names += " " + form.editorId;
                });
            return "usage: dungeon <theme> [seed] — themes:" + names;
        }
        return dungeonBench.generate(makeDungeonBenchContext(), theme, seed);
    });
    // `dungeonview <place>` flies the camera to a named place of the last
    // dungeon (DungeonBench::view lists them); `dungeonlight <0..1>` adds
    // the bench's inspection light.
    // `chargen ...` drives the character bench (CharacterBench::command
    // lists the verbs): stand a character, move a slider, frame the face.
    panel.addCommand("chargen", [this](const str& args) -> str {
        if (args == "screen") { // the creator screen, as a new game opens it
            return openCharacterCreator(sandboxActive ? BootMode::Sandbox
                                                      : BootMode::Story)
                       ? "creator screen open"
                       : "the character base is not cooked on this machine";
        }
        // `chargen screen done|skip|random|...`: a click on that screen.
        if (args.starts_with("screen ")) {
            if (!chargenScreen.active()) {
                return "the creator screen is not open";
            }
            const str event = args.substr(7);
            chargenScreen.handleEvent(makeChargenScreenContext(), "chargen",
                                      event, {});
            return "creator screen: " + event;
        }
        return characterBench.command(makeCharacterBenchContext(), args);
    });
    // `fp aim <yaw> <pitch>` turns the player's look (degrees), `fp attack`
    // swings: the first-person body by script.
    panel.addCommand("fp", [this](const str& args) -> str {
        std::istringstream in { args };
        str verb;
        in >> verb;
        if (verb == "aim") {
            f32 yaw = 0.0f;
            f32 pitch = 0.0f;
            if (!(in >> yaw >> pitch)) {
                return "usage: fp aim <yawDegrees> <pitchDegrees>";
            }
            flyCamera.camera.yaw = glm::radians(yaw);
            flyCamera.camera.pitch = glm::radians(glm::clamp(pitch, -89.0f, 89.0f));
            return "aimed";
        }
        if (verb == "attack") {
            if (mode != SceneMode::Play) {
                return "not playing";
            }
            playerController.attackNow(makePlayerContext());
            return "swing";
        }
        if (verb == "heavy" && mode == SceneMode::Play) {
            playerController.heavyByScript(makePlayerContext());
            return "charging";
        }
        // Walks him without a hand on the keys, to look at a gait; zeros
        // give him back.
        if (verb == "move") {
            Vec2 axis { 0.0f };
            i32 sprint = 0;
            in >> axis.x >> axis.y >> sprint;
            playerController.driveByScript(axis, sprint != 0);
            return "usage: fp move <right -1..1> <ahead -1..1> [sprint 0|1]";
        }
        if (verb == "carry") {
            playerController.carryByScript();
            return "the weapon goes out, or away";
        }
        if (verb == "guard") {
            i32 up = 0;
            in >> up;
            playerController.guardByScript(up != 0);
            return up != 0 ? "guard up" : "guard down";
        }
        // A blow caught on the guard, without anyone to deal it.
        if (verb == "parry") {
            if (playerEntity.is_alive()) {
                gameplay::noteGuardHit(
                    playerEntity.get_mut<gameplay::MeleeSwing>());
            }
            return "clang";
        }
        if (verb == "jump") {
            playerController.jumpByScript();
            return "";
        }
        if (verb == "sneak") {
            playerController.sneakByScript();
            return "";
        }
        if (verb == "turn") {
            f32 degrees = 0.0f;
            in >> degrees;
            playerController.turnByScript(glm::radians(degrees));
            return "usage: fp turn <degrees a second>, 0 stops";
        }
        // The weapon put in the bag and in hand, to look at each kind.
        if (verb == "weapon") {
            str name;
            in >> name;
            if (!playerEntity.is_alive() ||
                !playerEntity.has<gameplay::Equipment>() ||
                !playerEntity.has<gameplay::Inventory>()) {
                return "no player";
            }
            auto& equipment = playerEntity.get_mut<gameplay::Equipment>();
            if (name == "none") {
                gameplay::unequip(equipment);
                return "bare hands";
            }
            const auto* weapon =
                data::findByEditorId<data::WeaponForm>(forms, name);
            if (!weapon) {
                return "no weapon named '" + name + "'";
            }
            auto& bag = playerEntity.get_mut<gameplay::Inventory>();
            if (gameplay::itemCount(bag, weapon->id) <= 0) {
                gameplay::addItem(bag, weapon->id);
            }
            gameplay::equip(equipment, weapon->id);
            return "wielding " + name;
        }
        if (verb == "view") {
            f32 degrees = 0.0f;
            Vec3 offset { 0.0f };
            f32 strike = 1.0f;
            if (!(in >> degrees >> offset.x >> offset.y >> offset.z >>
                  strike)) {
                return "usage: fp view <raiseDegrees> <left> <up> <ahead> "
                       "<strikeShare>";
            }
            return playerBody.setView(degrees, offset, strike)
                       ? "view set"
                       : "draw a melee weapon first";
        }
        if (verb == "hold") {
            str slot;
            f32 seconds = 0.0f;
            in >> slot >> seconds;
            return playerBody.hold(slot, seconds)
                       ? (slot.empty() ? "let go" : "held")
                       : "usage: fp hold idle|block|parry|heavy|thrust|draw|"
                         "sheathe|pull|loose|<attack>[c] <seconds>";
        }
        if (verb == "clip") {
            str slot;
            str animation;
            in >> slot >> animation;
            // Every glTF the data's clips come from.
            vector<core::Guid> sources;
            data::forEach<data::AnimClipForm>(
                forms, [&](const data::AnimClipForm& clip) {
                    if (std::find(sources.begin(), sources.end(),
                                  clip.asset) == sources.end()) {
                        sources.push_back(clip.asset);
                    }
                });
            return playerBody.audition(makePlayerBodyContext(), slot,
                                       animation, sources);
        }
        return "fp aim <yaw> <pitch> | fp attack | fp heavy | "
               "fp move <right> <ahead> [sprint] | fp jump | fp sneak | "
               "fp turn <degrees/s> | fp carry | fp guard <0|1> | fp parry | "
               "fp weapon <Name|none> | "
               "fp view <deg> <left> <up> <ahead> <strike> | "
               "fp clip attack|<slot of fp hold> <AnimationName> | "
               "fp hold [slot] [seconds]";
    });
    panel.addCommand("dungeonview", [this](const str& args) -> str {
        return dungeonBench.view(makeDungeonBenchContext(), args);
    });
    panel.addCommand("dungeonlight", [this](const str& args) -> str {
        std::istringstream in { args };
        f32 level = 0.0f;
        in >> level;
        dungeonBench.light = glm::clamp(level, 0.0f, 1.0f);
        return "inspection light " + std::to_string(dungeonBench.light);
    });
    // `mapdungeons` lists the dungeons of the map; `mapdungeon <n>` makes
    // the n-th ready now and stands the free camera before its way in;
    // `mapdungeon <n> enter` goes in.
    // `minimap` opens or closes the dev minimap (the "Map" button).
    panel.addCommand("minimap", [this](const str&) -> str {
        uiMapOpen = !uiMapOpen;
        return uiMapOpen ? "minimap open" : "minimap closed";
    });
    panel.addCommand("mapdungeons", [this](const str&) -> str {
        return mapDungeons.describe(flyCamera.camera.position);
    });
    panel.addCommand("mapdungeon", [this](const str& args) -> str {
        if (mapDungeons.plan() == nullptr) {
            return "no dungeon on this map (not baked, or story world)";
        }
        std::istringstream in { args };
        u32 index = 0;
        str word;
        in >> index >> word;
        if (index >= mapDungeons.plan()->dungeons.size()) {
            return "dungeons: 0.." +
                   std::to_string(mapDungeons.plan()->dungeons.size() - 1);
        }
        vector<data::FormHandle> cells;
        if (!mapDungeons.ensure(makeMapDungeonContext(), index, &cells)) {
            return "that dungeon has no layout";
        }
        reloadStagedCells(cells);
        const str name = mapDungeons.plan()->dungeons[index].name;
        if (word == "enter") {
            performTravel(mapDungeons.arrival(index));
            return "inside " + name;
        }
        if (mode == SceneMode::Play) {
            restoreMode(SceneMode::Spectator);
        }
        // On the ground as it is NOW: the dungeon may have been staged
        // before its terrain was resident.
        Vec3 door = mapDungeons.doorPosition(index);
        door.y = render::terrain::height(terrainParams, door.x, door.z);
        const Vec3 facing = mapDungeons.doorFacing(index);
        const Vec3 side { facing.z, 0.0f, -facing.x };
        const Vec3 eye = door + facing * 7.0f + side * 2.5f +
                         Vec3 { 0.0f, 2.4f, 0.0f };
        const Vec3 look = glm::normalize(door + Vec3 { 0.0f, 1.5f, 0.0f } - eye);
        flyCamera.camera.position = eye;
        flyCamera.camera.yaw = std::atan2(look.x, -look.z);
        flyCamera.camera.pitch = std::asin(look.y);
        return "before " + name;
    });
    // `enter` goes through the door of the nearest building that has an
    // interior (asked before the villages stand, it waits for them).
    panel.addCommand("enter", [this](const str&) -> str {
        if (villageBuildings.plan() == nullptr) {
            enterPending = true;
            return "as soon as the villages stand";
        }
        return enterNearestBuilding();
    });
    // The building generator's preview stood at (x, z):
    // `building x z [seed] [age] [yawDeg]` (the Buildings panel's bench).
    panel.addCommand("buildtype", [this](const str& args) -> str {
        // buildtype <type> <x> <z> [seed] [age] [yaw] [ruin]: one building
        // of a BuildingTypeForm, drawn by the seed.
        std::istringstream in { args };
        str name;
        f32 x = 0.0f, z = 0.0f, yaw = 0.0f;
        if (!(in >> name >> x >> z)) {
            return "usage: buildtype <type> <x> <z> [seed] [age] [yaw] [ruin]";
        }
        in >> buildingGen.params.seed >> buildingGen.params.age >> yaw >>
            buildingGen.params.ruin;
        const BuildingGenContext ctx = makeBuildingGenContext();
        if (!buildingGen.drawFromType(ctx, name)) {
            return "no building type named " + name;
        }
        buildingGen.place(ctx, x, z, yaw);
        return name + " placed";
    });
    panel.addCommand("building", [this](const str& args) -> str {
        std::istringstream in { args };
        f32 x = 0.0f, z = 0.0f, yaw = 0.0f;
        if (!(in >> x >> z)) {
            return "usage: building <x> <z> [seed] [age] [yawDeg] [storeys] "
                   "[wings]";
        }
        u32 seed = buildingGen.params.seed;
        f32 age = buildingGen.params.age;
        if (in >> seed) {
            buildingGen.params.seed = seed;
            if (in >> age) {
                buildingGen.params.age = age;
                i32 storeys = 0, wings = 0;
                if (in >> yaw >> storeys) {
                    buildingGen.params.storeys = storeys;
                    if (in >> wings) {
                        buildingGen.params.wings = wings;
                        in >> buildingGen.params.upperWalls >>
                            buildingGen.params.woodenGables >>
                            buildingGen.params.loftHeight >>
                            buildingGen.params.ruin;
                    }
                }
            }
        }
        buildingGen.place(makeBuildingGenContext(), x, z, yaw);
        return "building placed";
    });
    panel.addCommand("fx", [this](const str& args) -> str {
        // Dev bench: spawns a ParticleForm by editorId 4 m ahead
        // of the camera (grounded). `fx CampfireSmoke`
        const auto* form =
            data::findByEditorId<data::ParticleForm>(forms, args);
        if (!form) {
            return "no ParticleForm named '" + args + "'";
        }
        const render::Camera3D& cam = flyCamera.camera;
        Vec3 at = cam.position + cam.forward() * 4.0f;
        at.y = render::terrain::height(terrainParams, at.x,
                                       at.z) +
               0.2f;
        // Cosmetic seed from the spot (§8: never the gameplay RNG).
        const u32 seed = static_cast<u32>(static_cast<i32>(at.x * 73.0f)) ^
                         (static_cast<u32>(static_cast<i32>(at.z * 179.0f))
                          << 8) ^
                         fxSim.count();
        fxSim.spawn(gameplay::toEmitterParams(*form), at, seed);
        return "fx '" + args + "' spawned (" +
               std::to_string(fxSim.count()) + " live, " +
               std::to_string(fxSim.emitterCount()) + " emitter(s))";
    });
    panel.addCommand("tgm", [this](const str&) -> str {
        return sceneConsole.toggleGodMode() ? "god mode ON" : "god mode OFF";
    });
    panel.addCommand("save", [this](const str& args) -> str {
        saveController.performSave(makeSaveContext(),
                                   args.empty() ? "quick" : args);
        // The write is async — the toast + timing log land at
        // completion (pumpCompletions).
        return "saving '" + (args.empty() ? str { "quick" } : args) +
               "'...";
    });
    panel.addCommand("newworld", [this](const str& args) -> str {
        // newworld <number|name>: a new game in that world, straight into
        // Play. newworld creator <number|name>: as the menu starts it, by
        // the character creator (`chargen screen done` ends it).
        const str creator { "creator " };
        const bool make = args.starts_with(creator);
        const auto seed =
            worldSeedFromText(make ? args.substr(creator.size()) : args);
        if (!seed) {
            return "usage: newworld [creator] <seed: a number or a name>";
        }
        startNewGame({ .seed = *seed, .skipCreator = !make });
        return "new world, seed " + std::to_string(*seed);
    });
    panel.addCommand("makeitem", [this](const str& args) -> str {
        // makeitem <editorId> [damage|weight|goldValue=<number>]...: an item
        // of its own, made from that one, in the player's bag.
        std::istringstream in { args };
        str base;
        in >> base;
        const auto* source = data::findByEditorId<data::ItemForm>(forms, base);
        if (!source || !playerEntity.is_alive()) {
            return "usage: makeitem <item editorId> [field=number]...";
        }
        const reflect::TypeInfo& type =
            *forms.typeOf(forms.handleOf(source->id));
        gameplay::ItemFields own;
        for (str pair; in >> pair;) {
            const size_t cut = pair.find('=');
            const reflect::FieldInfo* field =
                cut == str::npos ? nullptr
                                 : type.findField(pair.substr(0, cut));
            if (!field) {
                return "no such field: " + pair;
            }
            const f32 number =
                static_cast<f32>(std::atof(pair.c_str() + cut + 1));
            own.emplace_back(field->id,
                             field->kind == reflect::FieldKind::I32
                                 ? reflect::Value { static_cast<i32>(number) }
                                 : reflect::Value { number });
        }
        const auto* made = gameplay::makeItem(
            forms, formTypes, source->id, core::Guid::generate(), own);
        if (!made) {
            return "not made (see the log)";
        }
        gameplay::addItem(playerEntity.get_mut<gameplay::Inventory>(),
                          made->id);
        return "made " + made->editorId;
    });
    panel.addCommand("where", [this](const str&) -> str {
        // The world, the map and the spot: what a report must quote.
        const Vec3 at = playerController.body() && playerEntity.is_alive()
                            ? playerEntity.get<world::Transform>().position
                            : flyCamera.camera.position;
        const WorldIdentity world = currentWorld();
        return std::format(
            "{} seed {} key {} map ({}, {}) at {:.1f} {:.1f} {:.1f}, "
            "ground {:.1f}",
            sandboxActive ? "generated" : "authored", world.seed, world.key,
            sandboxWorld.mapX(), sandboxWorld.mapZ(), at.x, at.y, at.z,
            render::terrain::height(terrainParams, at.x, at.z));
    });
    panel.addCommand("load", [this](const str& args) -> str {
        const str slot = args.empty() ? "quick" : args;
        if (!std::filesystem::exists(savePath(slot))) {
            return "no save named '" + slot + "'";
        }
        saveController.requestLoad(
            slot, texts,
            [this](const str& m) { interaction.say(m, 3.0f); });
        return "loading '" + slot + "'...";
    });
    panel.addCommand("startquest", [this](const str& args) -> str {
        const auto* quest =
            data::findByEditorId<quest::QuestForm>(forms, args);
        if (!quest) {
            return "no quest named '" + args + "'";
        }
        auto& log = questDirector.questLog();
        if (log.quests.contains(quest->id)) {
            return "'" + args + "' already in the log";
        }
        quest::beginQuest(log, forms, quest->id);
        questDirector.syncQuestTags(makeQuestContext());
        return "quest '" + args + "' started";
    });
    panel.addCommand("setstage", [this](const str& args) -> str {
        // Dev jump: setstage <quest> <state> (editorIds). Starts the quest
        // if needed; a Success/Failure state finishes it normally.
        std::istringstream in { args };
        str questName;
        str stateName;
        if (!(in >> questName >> stateName)) {
            return "usage: setstage <questEditorId> <stateEditorId>";
        }
        const auto* quest =
            data::findByEditorId<quest::QuestForm>(forms, questName);
        if (!quest) {
            return "no quest named '" + questName + "'";
        }
        const quest::QuestStateForm* target = nullptr;
        data::forEach<quest::QuestStateForm>(
            forms, [&](const quest::QuestStateForm& state) {
                if (!target && state.quest == quest->id &&
                    state.editorId == stateName) {
                    target = &state;
                }
            });
        if (!target) {
            return "'" + questName + "' has no state '" + stateName + "'";
        }
        auto& log = questDirector.questLog();
        if (!quest::setQuestState(log, forms, quest->id, target->id)) {
            return "setstage refused (state/quest mismatch)";
        }
        questDirector.syncQuestTags(makeQuestContext());
        return questName + " -> " + stateName;
    });
    panel.addCommand("map", [this](const str& args) -> str {
        // Dev travel between bounded maps: map <mx> <mz> swaps the
        // whole world, probes a spawn on the target map and re-arms the
        // warmup (a cold map bakes in the background behind the veil).
        std::istringstream in { args };
        i32 mx = 0;
        i32 mz = 0;
        if (!(in >> mx >> mz)) {
            return "usage: map <mapX> <mapZ>";
        }
        if (!sandboxActive) {
            return "map travel needs the sandbox world";
        }
        sandboxWorld.travelTo(makeSandboxContext(), mx, mz);
        return "traveling to map (" + std::to_string(mx) + ", " +
               std::to_string(mz) + ")";
    });
    panel.addCommand("queststate", [this](const str&) -> str {
        const auto& log = questDirector.questLog();
        if (log.quests.empty()) {
            return "quest log empty";
        }
        str out;
        for (const auto& [id, progress] : log.quests) {
            const auto* form = forms.find<quest::QuestForm>(id);
            const auto* state =
                forms.find<quest::QuestStateForm>(progress.currentState);
            out += (form ? form->editorId : id.toString()) + ": " +
                   (progress.status == quest::QuestStatus::Succeeded
                        ? "succeeded"
                        : progress.status == quest::QuestStatus::Failed
                              ? "failed"
                              : (state ? state->editorId : "?")) +
                   "  ";
        }
        return out;
    });
    panel.addCommand("player.level", [this](const str& args) -> str {
        // The dev lever: player progression (skills-by-use)
        // comes later, so until then the level only moves here.
        // §2.9: the sanctioned console/init base-write class (the tgm
        // registration pattern); the frame's tickCharacter recomputes the
        // currents, and the follower sweep (updateFollowers) syncs party
        // levels + the +1 attribute point off the new value.
        std::istringstream in { args };
        f32 level = 0.0f;
        if (!(in >> level) || level < 1.0f) {
            return "usage: player.level <n >= 1>";
        }
        if (!playerEntity.is_alive() ||
            !playerEntity.has<gameplay::AttributeSet>()) {
            return "no player";
        }
        playerEntity.get_mut<gameplay::AttributeSet>().level = level;
        char out[48];
        std::snprintf(out, sizeof(out), "player level = %.0f", level);
        return out;
    });
    panel.addCommand("weather", [this](const str& args) -> str {
        // weather <index> [seconds]: crossfades to a weather state (the
        // dropdown's order), optionally over a given duration.
        std::istringstream in { args };
        i32 index = -1;
        if (!(in >> index) || index < 0 ||
            index >= static_cast<i32>(weather.states().size())) {
            return "usage: weather <0-" +
                   std::to_string(weather.states().size() - 1) +
                   "> [seconds]";
        }
        f32 seconds = 0.0f;
        if (in >> seconds) {
            weather.duration() = glm::max(seconds, 0.01f);
        }
        weather.beginTransition(index, atmos);
        return "weather: " + weather.states()[index].editorId;
    });
    panel.addCommand("settime", [this](const str& args) -> str {
        std::istringstream in { args };
        f32 hour = 0.0f;
        if (!(in >> hour) || hour < 0.0f || hour >= 24.0f) {
            return "usage: settime <0-24>";
        }
        const f64 dayBase =
            std::floor(gameClock.gameDays()) * 86400.0;
        gameClock.gameSeconds =
            dayBase + static_cast<f64>(hour) * 3600.0;
        return "time set";
    });
    panel.addCommand("torchbench", [this](const str& args) -> str {
        // The clustered-chantier bench (docs/RENDERING.md §5 B0): N torch
        // lights on a golden-angle spiral around the player (uniform
        // density, near AND far), clock forced to midnight. Transient
        // entities — re-run replaces the batch, `torchbench 0` clears.
        for (ecs::Entity& light : benchLights) {
            if (light.is_alive()) {
                light.destruct();
            }
        }
        benchLights.clear();
        int count = 0;
        std::istringstream in { args };
        if (!(in >> count) || count < 0 || count > 512) {
            return "usage: torchbench <0-512>";
        }
        if (count == 0) {
            return "torch bench cleared";
        }
        const Vec3 origin =
            (mode == SceneMode::Play) && playerController.body()
                ? playerController.body()->position()
                : flyCamera.camera.position;
        constexpr f32 kSpacing = 7.0f;      // ring gap (m): N=64 -> ~56 m
        constexpr f32 kGolden = 2.399963f;  // golden angle (rad)
        for (int i = 0; i < count; ++i) {
            const f32 r = kSpacing * std::sqrt(static_cast<f32>(i) + 0.5f);
            const f32 a = kGolden * static_cast<f32>(i);
            Vec3 at = origin + Vec3 { r * std::cos(a), 0.0f, r * std::sin(a) };
            at.y = render::terrain::height(terrainParams, at.x,
                                           at.z) +
                   1.6f;
            ecs::Entity entity = world.create();
            entity.set<world::Transform>({ at });
            world::LightSource torch;
            torch.color = { 1.0f, 0.68f, 0.36f };
            torch.intensity = 2.8f;
            torch.radius = 8.0f;
            torch.flicker = 0.3f;
            entity.set<world::LightSource>(torch);
            benchLights.push_back(entity);
        }
        const f64 dayBase = std::floor(gameClock.gameDays()) * 86400.0;
        gameClock.gameSeconds = dayBase; // midnight
        char out[96];
        std::snprintf(out, sizeof(out),
                      "%d torches up to %.0f m, midnight set", count,
                      kSpacing * std::sqrt(static_cast<f32>(count)));
        return out;
    });
}

// --- Dialogue (opening + runner in QuestDirector) ---------------------

gameplay::EvalContext LandscapeScene::makeEvalContext() const {
    gameplay::EvalContext context;
    context.tags = &gameTags;
    if (playerEntity.is_alive()) {
        if (playerEntity.has<gameplay::AbilitySystem>()) {
            context.abilitySystem =
                &playerEntity.get<gameplay::AbilitySystem>();
        }
        if (playerEntity.has<gameplay::Inventory>()) {
            context.inventory = &playerEntity.get<gameplay::Inventory>();
        }
    }
    // The DIALOGUE PARTNER's follower state — affinity lives
    // on the follower being talked to, not on the player. Filled whenever
    // a partner with FollowerState is open, so dialogue options can gate
    // on FollowerAffinityAtLeast; everywhere else the clause fails closed.
    const ecs::Entity partner = questDirector.dialoguePartner();
    if (partner.is_alive() && partner.has<gameplay::FollowerState>()) {
        context.partnerFollower = &partner.get<gameplay::FollowerState>();
    }
    // The clock, for time-aware partner clauses
    // (FollowerConvalescent reads the recovery stamp).
    context.gameHours = gameClock.gameHours();
    // Lua clauses: no predicate callback wired in the scene yet — such a
    // clause fails closed (the shared VM hookup is a later slice).
    return context;
}

// Bundle the scene systems the quest / crime / dialogue director touches —
// references (the eventBus stays a scene hub) plus the two scene actions it
// needs as closures (the toast, the dialogue model push that needs a
// HudContext). Rebuilt per call (cheap). Mirrors the other make*Context
// builders.
QuestContext LandscapeScene::makeQuestContext() {
    return QuestContext {
        forms,
        texts, // Quest.* toast strings
        gameTags,
        eventBus,
        uiSystem,
        screenStack,
        playerEntity,
        goldForm,
        uiCreated,
        [this](const str& msg, f32 dur) { interaction.say(msg, dur); },
        [this] { hud.pushDialogueModel(makeHudContext()); },
        // Per-faction crime: entity -> its Faction.* tag (Npc registry).
        [this](ecs::Entity entity) {
            return npcDirector.factionOf(entity.id());
        },
    };
}

// encumbrance gate, and the Crime.Wanted mirror as a closure (it also
// serves the OnPayFine handler). Rebuilt each call (cheap). Mirrors the
// other make*Context builders.
PlayerContext LandscapeScene::makePlayerContext() {
    return PlayerContext {
        forms,
        flyCamera,
        engine->getInput(),
        physics.get(),
        playerEntity,
        gameTags,
        derivedStats,
        gameTuning,
        texts,
        sprintCostEffect,
        playerWeapon,
        fistsWeapon,
        attackAbility,
        dodgeAbility,
        npcDirector.npcs(),
        interaction,
        playerEncumbrance == gameplay::EncumbranceCategory::Overencumbered,
        [this] { questDirector.syncWantedTag(makeQuestContext()); },
        &eventBus,
        playerBody.walks(), // its feet are the footsteps
        &fxDirector.cues(), // hit/block/parry feedback
        combatRng, // injury rolls on landed hits (§8)
        // D2b: the water surface over a spot — sea + lakes + rivers
        // (WaterBodies) + the placed volumes (the extract's snapshot
        // copies, fresh this frame).
        [this](const Vec3& at) -> std::optional<f32> {
            std::optional<f32> best;
            if (policy().hasWaterBodies) {
                // R3: sim water counts, sim dryness counts, sea belt
                // built in (covers the pre-bodies early frames too).
                best = render::terrain::waterSurfaceQuery(
                    makeWaterQuery(), at.x, at.z, at.y);
            }
            for (const auto& volume : snapshot.waterVolumes) {
                if (std::abs(at.x - volume.position.x) <=
                        volume.halfExtents.x &&
                    std::abs(at.z - volume.position.z) <=
                        volume.halfExtents.z) {
                    const f32 top =
                        volume.position.y + 2.0f * volume.halfExtents.y;
                    if (at.y < top + 0.5f && (!best || top > *best)) {
                        best = top;
                    }
                }
            }
            return best;
        },
        swimCostEffect, // D2b: §2.9 — only effects move energy
        sneakCostEffect,
        &projectileDirector, // The bow
        bowDrawCostEffect,   // The drawn-bow drain
        &actionMap, // Intentions, not raw keys
        &settings,  // Look feel (sens/invert/stick)
        // The current for the swim drift (still indoors) — the same
        // unified query the surface reads: the sim's live current
        // inside the rect, the baked river blend outside.
        [this](const Vec3& at) -> Vec2 {
            if (!policy().hasWaterBodies) {
                return Vec2 { 0.0f };
            }
            Vec2 flow = render::terrain::waterFlowQuery(
                makeWaterQuery(), at.x, at.z, at.y);
            // Bounded-map guard: past the rim the ocean turns the
            // swimmer back (world/scene/MapBounds).
            const auto& sandbox = terrainParams.sandbox;
            if (policy().hasBoundedMap && sandbox) {
                const f32 size = sandbox->grid.mapSize;
                flow += world::mapBoundsCurrent(
                    at.x, at.z, static_cast<f32>(sandboxWorld.mapX()) * size,
                    static_cast<f32>(sandboxWorld.mapZ()) * size, size,
                    256.0f, 6.0f);
            }
            return flow;
        },
        [this] { spiritDirector.cast(makeSpiritContext()); },
        heavyAttackAbility,
        [this] { return playerBody.weaponSocket(); },
    };
}

// --- Spirits: what the scene lends the SpiritDirector (docs/SPELLS.md) ---

std::optional<Vec3> LandscapeScene::aimGround() const {
    if (!physics) {
        return std::nullopt;
    }
    const phys::RayHit hit = physics->rayCast(
        flyCamera.camera.position, flyCamera.camera.forward(), 320.0f);
    if (!hit.hit) {
        return std::nullopt;
    }
    // A hit more than a metre off the terrain surface is a prop (rock,
    // trunk, wall): a spring needs the ground itself.
    const f32 ground = render::terrain::height(terrainParams,
                                               hit.position.x,
                                               hit.position.z);
    if (std::abs(hit.position.y - ground) > 1.0f) {
        return std::nullopt;
    }
    return hit.position;
}

script::ScriptContext LandscapeScene::playerScriptContext() {
    script::ScriptContext ctx;
    ctx.entity = playerEntity;
    if (playerEntity.is_alive()) {
        if (playerEntity.has<gameplay::AttributeSet>()) {
            ctx.attributes = &playerEntity.get_mut<gameplay::AttributeSet>();
        }
        if (playerEntity.has<gameplay::AbilitySystem>()) {
            ctx.abilitySystem =
                &playerEntity.get_mut<gameplay::AbilitySystem>();
        }
        ctx.buildup = playerEntity.try_get_mut<gameplay::StatusBuildup>();
    }
    ctx.tags = &gameTags;
    ctx.forms = &forms;
    return ctx;
}

void LandscapeScene::throwActorsOnGroundRise(
    const std::function<void()>& swapOverlay,
    const std::vector<u64>& changedChunks) {
    const auto& params = terrainParams;
    const auto inChanged = [&](f32 x, f32 z) {
        const f32 chunk = render::TerrainSystem::kChunkSize;
        const u64 key = render::HeightPatches::keyOf(
            static_cast<i32>(std::floor(x / chunk)),
            static_cast<i32>(std::floor(z / chunk)));
        return std::find(changedChunks.begin(), changedChunks.end(), key) !=
               changedChunks.end();
    };
    // Sample the ground under every actor of the changed chunks BEFORE.
    phys::CharacterBody* body =
        (mode == SceneMode::Play && policy().snapsToTerrain)
            ? playerController.body()
            : nullptr;
    f32 playerBefore = 0.0f;
    if (body) {
        const Vec3 feet = body->position();
        if (inChanged(feet.x, feet.z)) {
            playerBefore = render::terrain::height(params, feet.x, feet.z);
        } else {
            body = nullptr;
        }
    }
    vector<std::pair<Npc*, f32>> npcsBefore;
    if (policy().snapsToTerrain) {
        for (const auto& npc : npcDirector.npcs()) {
            if (!npc->entity.is_alive() || npc->dead ||
                !npc->entity.has<world::Transform>()) {
                continue;
            }
            const Vec3& at = npc->entity.get<world::Transform>().position;
            if (inChanged(at.x, at.z)) {
                npcsBefore.emplace_back(
                    npc.get(), render::terrain::height(params, at.x, at.z));
            }
        }
    }
    swapOverlay();
    // ...and AFTER: the rise is the throw (the earth spirit's curve).
    const SpiritDirector::EarthLift& lift = spiritDirector.earthLift();
    constexpr f32 kMinRise = 0.02f;
    if (body) {
        const Vec3 feet = body->position();
        const f32 after = render::terrain::height(params, feet.x, feet.z);
        const f32 rise = after - playerBefore;
        if (rise > kMinRise) {
            // Out of the ground first (a preview has no collision yet).
            if (feet.y < after) {
                body->setPosition({ feet.x, after + 0.05f, feet.z });
            }
            body->jump(lift.speedFor(rise));
            LOG_INFO("Ground lift: +{:.2f} m under the player -> {:.1f} m/s",
                     rise, lift.speedFor(rise));
            fxDirector.cues().emit(
                { "Cue.Spirit.Earth.Dig", { feet.x, after, feet.z }, rise });
        }
    }
    for (auto& [npc, before] : npcsBefore) {
        const Vec3& at = npc->entity.get<world::Transform>().position;
        const f32 rise = render::terrain::height(params, at.x, at.z) - before;
        if (rise > kMinRise) {
            npc->airVelocity = glm::max(npc->airVelocity, lift.speedFor(rise));
            npc->airHeight = glm::max(npc->airHeight, 0.01f);
        }
    }
}

// The spirit gestures live in SpiritDirector; the scene lends it the
// sinks, the actors, the camera, the world's terrain and the actions that
// stay scene territory as closures. Rebuilt each call (cheap: refs +
// scalars + a few closures). See SpiritContext.
SpiritContext LandscapeScene::makeSpiritContext() {
    return SpiritContext {
        forms,
        texts,
        gameTags,
        eventBus,
        fxSim,
        fxDirector.cues(),
        ambientFx,
        renderer,
        terrainParams,
        physics.get(),
        meshCache.get(),
        interactQuery,
        npcDirector.npcs(),
        playerEntity,
        playerController.body(),
        flyCamera.camera.position,
        flyCamera.camera.forward(),
        mode == SceneMode::Play,
        scriptCastSeconds > 0.0f ||
            actionMap.down(engine->getInput(), InputAction::SpiritCast),
        policy(),
        heightPatches,
        atmos,
        weather.transitioning(),
        activeWorldspaceGuid(),
        [this] { return makeWaterQuery(); },
        [this] { return aimGround(); },
        [this](const str& line, f32 seconds) { interaction.say(line, seconds); },
        // The one terrain republish funnel (the sculpt tool's): the
        // ground-rise throw, the re-mesh, the commit's collision rebuild.
        [this](std::shared_ptr<render::HeightPatches> next,
               const std::vector<u64>& changed, bool commit) {
            makeSculptContext().republishTerrain(std::move(next), changed, commit);
        },
        [this] { pushRuntimeWaterSources(); },
        // The ability's script as a coroutine over the player (the
        // trigger idiom, with the liveness handle so it survives
        // archetype moves).
        [this](const gameplay::AbilityForm& form) {
            if (script::Vm* vm = sceneConsole.vm()) {
                vm->startCoroutine(form.script, playerScriptContext(),
                                   playerScriptContext());
            }
        },
        // A seized rock: its static collider leaves the world (the body
        // the spirit made stands in for it).
        [this](ecs::Entity prop) { retireStaticCollider(prop); },
        looseProps,
    };
}

// The fire's bite on the world and its presentation live in
// FireDirector; the scene lends it the lane, the sinks, the actors and
// what the gestures share with it. Rebuilt each call (cheap: refs +
// scalars). See FireContext.
FireContext LandscapeScene::makeFireContext() {
    return FireContext {
        spiritDirector,
        forms,
        fxSim,
        fxDirector.cues(),
        audioSystem,
        soundResolver,
        renderer,
        terrainParams,
        engine->getDevice(),
        engine->getJobSystem(),
        interactQuery,
        npcDirector.npcs(),
        playerEntity,
        playerController.body(),
        mode == SceneMode::Play,
        spiritDirector.warded(),
        spiritDirector.jetTouched(),
        ambientFx.igniters(),
        spiritDirector.wind(),
        waterBodies,
        atmos.rainIntensity,
        flyCamera.camera.position,
        flyCamera.camera.forward(),
        policy(),
        gameTags,
        derivedStats,
        gameTuning,
        // A burnt prop leaves the world: its static body, and its
        // reference through the pending save layer (disabled for good,
        // like a picked-up item).
        [this](ecs::Entity prop) {
            if (const phys::BodyId old = streaming.takeStaticCollider(prop.id())) {
                physics->removeBody(old);
            }
            if (prop.has<world::RefId>()) {
                saveController.pending().disableReference(
                    prop.get<world::RefId>().referenceId, forms, prop);
            }
        },
    };
}

// The ambient dressing (torches, river heads, falls) lives in
// AmbientFxController. Rebuilt each call. See AmbientFxContext.
AmbientFxContext LandscapeScene::makeAmbientFxContext() {
    return AmbientFxContext {
        forms,
        fxSim,
        audioSystem,
        soundResolver,
        fxSourceQuery,
        spiritDirector,
        spiritDirector.wind(),
        terrainParams,
        waterBodies.get(),
        policy(),
        flyCamera.camera.position,
        atmos.rainIntensity,
    };
}

void LandscapeScene::retireStaticCollider(ecs::Entity prop) {
    if (const phys::BodyId old = streaming.takeStaticCollider(prop.id())) {
        physics->removeBody(old);
    }
}

void LandscapeScene::resetWorldFx(SpiritDirector::ResetReason reason) {
    spiritDirector.resetGestures(makeSpiritContext(), reason);
    if (reason != SpiritDirector::ResetReason::ConsoleClear) {
        interaction.dropHeld(makeInteractionContext());
        looseProps.clear(physics.get()); // the world goes, its bodies too
    }
    fire.reset(makeFireContext());
    ambientFx.reset(makeAmbientFxContext());
    if (reason == SpiritDirector::ResetReason::SceneExit) {
        fxSim.clear();
    }
}

render::terrain::WaterQuery LandscapeScene::makeWaterQuery() {
    const render::WaterSystem& water = renderer.waterSystem();
    const bool simLive = water.simIsValid() && !water.simIsSettling();
    // The raw pointer stays valid for the frame: WaterSystem owns the
    // snapshot sptr and only swaps it in updateSim, on the main thread.
    return render::terrain::WaterQuery {
        simLive ? water.simSnapshot().get() : nullptr,
        waterBodies.get(),
        terrainParams.seaLevel,
    };
}

// --- Forms-driven NPCs (NpcDirector) -----------------------

// Bundle the NPC subsystem's dependencies for the director this call —
// references into the scene plus the player / weapon / clock scalars.
// Rebuilt each call (cheap: refs + scalars). No GPU handles —
// the director's draw side lives behind the snapshot seam.
NpcContext LandscapeScene::makeNpcContext() {
    return NpcContext {
        world,
        forms,
        assetDb,
        terrainParams,
        gameTags,
        derivedStats,
        gameTuning,
        eventBus,
        gameClock,
        furnitureOccupancy,
        worldKind() == WorldKind::Interior && interiorNavigator
            ? static_cast<nav::Navigator*>(interiorNavigator.get())
            : navigator.get(),
        physics.get(),
        playerEntity,
        playerController.body(),
        mode == SceneMode::Play,
        banditWeapon,
        fistsWeapon,
        attackAbility,
        combatRng,
        sceneConsole.vm(), // brain scripts (docs/BOSS-SCRIPTING.md)
        &fxDirector.cues(), // hit/block/parry/death feedback
        &projectileDirector, // Archer NPCs
        sceneConsole.godMode(),
        timeSeconds,
        &spatialIndex, // radius queries (faction shout) share it
        // Schedule interruption: the partner counts only WHILE the
        // dialogue is open (the runner's active flag — the stored partner
        // alone survives the close, deliberately, for barter).
        questDirector.dialogueRunner() &&
                questDirector.dialogueRunner()->active()
            ? questDirector.dialoguePartner()
            : ecs::Entity {},
        worldKind() == WorldKind::Interior,
        interiorArrival,
        &spiritDirector,        // the fire the NPCs flee
        &spiritDirector.wind(), // the gusts that shove them
        heavyAttackAbility,
    };
}

// Thin delegators: bundle the context and forward to the director (the many
// call sites — onEnter, streaming ring, travel, console — stay unchanged).
void LandscapeScene::refreshNpcs(rhi::Device& device) {
    npcDirector.refreshNpcs(
        device, makeNpcContext(),
        [this](ecs::Entity entity, const core::Guid& actorFormId) {
            finalizeActorSpawn(entity, actorFormId);
        });
    // Owned tags are not captured actor state — re-mirror
    // Follower.Active onto the player after every spawn/reload sweep so
    // the dialogue conditions stay truthful across F9 and streaming.
    followerController.syncActiveTag(makeFollowerContext());
}

// Bundle the systems recruit/dismiss touch. Rebuilt per call
// (cheap). Mirrors the other make*Context builders.
PlayerDefeatContext LandscapeScene::makePlayerDefeatContext() {
    return PlayerDefeatContext {
        forms,
        texts,
        gameTags,
        derivedStats,
        gameTuning,
        gameClock,
        combatRng,
        npcDirector.npcs(),
        interaction,
        screenStack,
        playerEntity,
        [this] { return playerEquipMods(); },
        [this] {
            interaction.fadeThrough([this] {
                playerDefeat.waitOut(makePlayerDefeatContext());
            });
        },
        banditWeapon,
    };
}

bool LandscapeScene::playerOutOfFight() const {
    return gameplay::outOfFight(gameplay::lifeStateOf(playerEntity));
}

FollowerContext LandscapeScene::makeFollowerContext() {
    return FollowerContext {
        world,
        forms,
        gameTags,
        gameTuning,
        terrainParams,
        worldKind() == WorldKind::Interior,
        physics.get(),
        cellLoader.get(),
        saveController.pending(),
        playerEntity,
        npcDirector,
        // Convalescence — game clock stamps, the seeded combat RNG
        // (§8), and the HUD toast for the loc'd feedback.
        gameClock,
        combatRng,
        &texts,
        [this](str line) { interaction.say(std::move(line), 4.0f); },
        // The recruit-preview screen (model push + show).
        &uiSystem,
        &screenStack,
        // The forge upgrade charges gold (the payFine idiom).
        goldForm,
        // The grave's live spawn — the spawnInitialWorld idiom (the
        // persistent pass: no parent cell), through the scene's Spawner.
        [this](const world::ReferenceForm& reference) {
            world::SpawnContext spawnCtx { world, forms, categories };
            return spawner.spawn(spawnCtx, reference, ecs::Entity {});
        },
    };
}

void LandscapeScene::updateNpcs(f32 dt) {
    npcDirector.update(dt, makeNpcContext());
    // Escape sweep: a fleeing fighter who reached the interior's exit is
    // through the door — disable his reference (pending layer: he stays
    // gone on re-entry and through saves) and remember him for the
    // outside respawn (performTravel). Destruct protocol: every held
    // handle drops first (disengage — the onDeath purge) and the Npc
    // entry leaves the list, so nothing this frame touches the corpse.
    auto& npcs = npcDirector.npcs();
    for (size_t i = 0; i < npcs.size();) {
        Npc& npc = *npcs[i];
        if (!npc.escapedInterior || !npc.entity.is_alive()) {
            ++i;
            continue;
        }
        const auto& ref = npc.entity.get<world::RefId>();
        if (const data::Form* base = forms.get(ref.base)) {
            f32 health = 0.0f;
            if (npc.entity.has<gameplay::AttributeSet>()) {
                health = gameplay::baseValueOf(
                             npc.entity.get<gameplay::AttributeSet>(),
                             gameplay::attr("health"))
                             .value_or(0.0f);
            }
            interiorEscapes.push_back({ base->id, timeSeconds, health });
        }
        saveController.pending().disableReference(ref.referenceId, forms,
                                                  npc.entity);
        LOG_INFO("Mine escape: {} fled through the exit", npc.editorId);
        const ecs::Entity gone = npc.entity;
        followerController.disengage(makeFollowerContext(), gone.id());
        npcs.erase(npcs.begin() + static_cast<std::ptrdiff_t>(i));
        gone.destruct();
    }
}
// Bundle the streaming fixups' systems for StreamingController this frame —
// references into the scene plus the focus / fade / mode scalars. Rebuilt each
// call (cheap: refs + scalars). See StreamingContext.
StreamingContext LandscapeScene::makeStreamingContext() {
    const Vec3 focus = (mode == SceneMode::Play) && playerController.body()
                           ? playerController.body()->position()
                           : flyCamera.camera.position;
    return StreamingContext {
        world,
        forms,
        terrainParams,
        physics.get(),
        meshCache.get(),
        navigator.get(),
        focus,
        /*fastCook=*/interaction.fading() || interaction.fadeAlpha() > 0.0f,
        /*editorOwnsTransforms=*/mode == SceneMode::Edit,
        worldKind(),
        policy(),
    };
}

// The whole frame is the renderer's: the scene only assembles
// the per-frame VIEW — what the sim decided this frame — and hands over the
// snapshot. No render state, no GPU handle, no pass lives here anymore.
void LandscapeScene::render(engine::FrameContext& frame) {
    core::FrameProbe::Scope renderProbe { frameProbe, "render" };
    const phys::CharacterBody* playerBody = playerController.body();
    // The active worldspace's buried threshold rides the view.
    f32 buriedBelowY = -1.0e9f;
    f32 interiorReach = 0.0f;
    if (const auto* space = static_cast<const world::WorldspaceForm*>(
            forms.get(activeWorldspace))) {
        buriedBelowY = space->buriedBelowY;
        interiorReach = space->interiorReach;
    }
    // Overview flight no longer thins the fog: the optical-tail
    // compression (applyFog) keeps the horizon readable from altitude
    // with the real weather — the map reads under its true haze.
    const render::RenderView view {
        .camera = pictureCamera(),
        .atmos = atmos,
        .interiorMode = worldKind() == WorldKind::Interior,
        .interiorReach = interiorReach,
        .timeSeconds = timeSeconds,
        .windTime = windTime,
        .windDrift = windDrift,
        .snowLine = activeSnowLine,
        .splatUvScale = tuning.splatUvScale,
        .splatBlendDepth = tuning.splatBlendDepth,
        .terrainTintStrength = tuning.terrainTintStrength,
        .splatDetailFade = tuning.splatDetailFade,
        .pomDistance = tuning.pomDistance,
        .splatVariety = tuning.splatVariety,
        .pomShadowStrength = tuning.pomShadowStrength,
        .pomDepth = tuning.pomDepth,
        .surfAoStrength = tuning.surfAoStrength,
        .wetDarken = tuning.wetDarken,
        .wetSheen = tuning.wetSheen,
        .snowSheen = tuning.snowSheen,
        .interiorAmbient =
            tuning.interiorAmbient + Vec3 { dungeonBench.light },
        .buriedBelowY = buriedBelowY,
        .grassBend = (mode == SceneMode::Play) && playerBody != nullptr,
        .playerFeet = playerBody ? playerBody->position() : Vec3 { 0.0f },
        .terrain = &terrainParams,
        .meshCache = meshCache.get(),
        .materialTextures = materialTextures.get(),
        .inPassUi = uiCreated
                        ? render::InPassDraw { [this](rhi::CommandBuffer& cmd,
                                                      rhi::Device& device,
                                                      u32 width, u32 height) {
                              uiSystem.resize(width, height);
                              uiSystem.render(cmd, device, width, height);
                          } }
                        : render::InPassDraw {},
        .probe = &frameProbe,
    };
    renderer.render(frame, snapshot, view);
    // Stutter hunt: one WARN line with the block breakdown on any frame
    // > 25 ms. If `probed` sits far below the total, the spike lives
    // outside the instrumented blocks (present/driver/OS).
}

void LandscapeScene::drawUi() {
    core::FrameProbe::Scope uiProbe { frameProbe, "devUi" };
    // The travel fade stays an ImGui overlay (a plain black quad, not a
    // moddable screen). Prompt + talk line moved to the RmlUi HUD
    // ; the ImGui fallback below only serves when the game
    // UI failed to create.
    ImDrawList* foreground = ImGui::GetForegroundDrawList();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (!uiCreated) {
        if ((mode == SceneMode::Play) && interaction.promptVisible()) {
            const str& prompt = interaction.promptLabel();
            const ImVec2 size = ImGui::CalcTextSize(prompt.c_str());
            foreground->AddText(
                { (display.x - size.x) * 0.5f, display.y * 0.62f },
                ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 0.95f)),
                prompt.c_str());
        }
        if (interaction.talkVisible()) {
            const str& talk = interaction.talkLine();
            const ImVec2 size = ImGui::CalcTextSize(talk.c_str());
            foreground->AddText(
                { (display.x - size.x) * 0.5f, display.y * 0.55f },
                ImGui::GetColorU32(ImVec4(1.0f, 0.95f, 0.8f, 0.95f)),
                talk.c_str());
        }
    }
    if (interaction.fadeAlpha() > 0.0f) {
        foreground->AddRectFilled(
            { 0.0f, 0.0f }, display,
            ImGui::GetColorU32(
                ImVec4(0.0f, 0.0f, 0.0f, interaction.fadeAlpha())));
    }
    // The progress ring at the crosshair: stabilizing a body, or the
    // finishing blow charging while [F] is held.
    if (const f32 progress = glm::max(interaction.actionProgress(),
                                      playerController.finishCharge());
        progress >= 0.0f && mode == SceneMode::Play &&
        !screenStack.modalOpen()) {
        constexpr f32 kRadius = 18.0f;   // hand-tuned
        constexpr f32 kThickness = 4.0f; // hand-tuned
        const ImVec2 center { display.x * 0.5f, display.y * 0.5f };
        foreground->AddCircle(center, kRadius,
                              ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.45f)),
                              48, kThickness);
        const f32 start = -glm::half_pi<f32>();
        foreground->PathArcTo(center, kRadius, start,
                              start + glm::two_pi<f32>() * progress, 48);
        foreground->PathStroke(
            ImGui::GetColorU32(ImVec4(0.94f, 0.93f, 0.89f, 0.95f)),
            ImDrawFlags_None, kThickness);
    }
    // The death tint. The death screen (RmlUi, drawn under ImGui) brings
    // its own black: the tint gives way to it.
    if (const Vec4 veil = playerDefeat.veil(gameTuning);
        veil.a > 0.0f && !screenStack.modalOpen()) {
        foreground->AddRectFilled(
            { 0.0f, 0.0f }, display,
            ImGui::GetColorU32(ImVec4(veil.r, veil.g, veil.b, veil.a)));
    }

    // Mode hotkeys. Play is home: F2 toggles Play<->Spectator, F3 toggles
    // Play<->Edit, and from any OTHER mode the key REPLACES it with its
    // own. All side effects live in restoreMode —
    // the keys only pick the target. Both are inert while a modal menu
    // owns the input. F2/F3 (not F11/F12) stay clear of the CLion/VS
    // debugger's global Step Into/Over shortcuts.
    if (!screenStack.modalOpen()) {
        if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) {
            restoreMode(mode == SceneMode::Spectator ? SceneMode::Play
                                                     : SceneMode::Spectator);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F3, false) && levelEditor) {
            restoreMode(mode == SceneMode::Edit ? SceneMode::Play
                                                : SceneMode::Edit);
        }
    }
    if (mode == SceneMode::Edit && levelEditor) {
        sceneEditor.draw(makeEditorContext());
    }

    // F7: the character-stats inspector on the PLAYER (docs/STATS.md) —
    // the transversal panel the stats bench (StatsScene) also hosts;
    // read-only sections plus component-level actions (no sample gear).
    if (ImGui::IsKeyPressed(ImGuiKey_F7, false)) {
        statsPanelOpen = !statsPanelOpen;
    }
    if (statsPanelOpen && playerEntity.is_alive()) {
        const gameplay::CharacterTickContext statsCtx { derivedStats,
                                                        gameTags,
                                                        gameTuning };
        game::ui::drawCharacterStatsPanel(playerEntity, statsCtx, gameClock,
                                          playerEquipMods());
    }

    // Quicksave / quickload.
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) {
        saveController.performSave(makeSaveContext(), "quick");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F9, false)) {
        saveController.requestLoad(
            "quick", texts,
            [this](const str& m) { interaction.say(m, 3.0f); });
    }

    // The dev console lives on ` (grave, left of 1 — the PC convention):
    // the ONLY dev UI allowed in Play mode, drawn as a full-width bottom
    // strip (SceneConsole::draw).
    if (ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false)) {
        sceneConsole.toggle(mode == SceneMode::Play);
        if (mode == SceneMode::Play) {
            // Free the cursor while the console is open (typing needs it and
            // mouselook must stop); recapture on close unless a modal still
            // owns the mouse.
            const bool capture =
                !sceneConsole.visible() && !screenStack.modalOpen();
            engine->getWindow().setRelativeMouseMode(capture);
        }
    }
    sceneConsole.draw();

    // F10 hides/shows the whole dev UI (photo mode; the console stays on
    // its own key).
    if (ImGui::IsKeyPressed(ImGuiKey_F10, false)) {
        uiPanelVisible = !uiPanelVisible;
    }
    if (!uiPanelVisible) {
        return;
    }
    // The TITLE SCREEN owns the frame: while the main menu or the
    // loading shroud is the top screen, the dev UI (top bar, panels,
    // scene strip) hides even in Spectator.
    if (const ScreenStack::Screen* topScreen = screenStack.topModal();
        topScreen != nullptr && (topScreen->name == "mainmenu" ||
                                 topScreen->name == "loading")) {
        return;
    }

    // PLAY: no panels, no bar — the game (interfaces-par-mode decision).
    if (mode == SceneMode::Play) {
        return;
    }

    // Spectator/Edit: a thin full-width TOP BAR — status on the left,
    // window toggles on the right side of it. The windows it opens dock
    // on the RIGHT edge (movable afterwards). (`display` was captured at
    // the top of drawUi for the HUD/fade drawing.)
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(display.x, 0.0f));
    ImGui::Begin("##topbar", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoDocking);
    ImGui::TextUnformatted(mode == SceneMode::Edit ? "EDIT" : "SPECTATOR");
    ImGui::SameLine();
    ImGui::TextDisabled("| F2 spectator  F3 edit  ` console  F10 hide UI");
    ImGui::SameLine();
    ImGui::Text("| %.1f FPS", ImGui::GetIO().Framerate);
    const Vec3 p = flyCamera.camera.position;
    ImGui::SameLine();
    ImGui::TextDisabled("| %.0f %.0f %.0f", p.x, p.y, p.z);
    // A click on the position puts the console command that comes back
    // here on the clipboard.
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("click: copy \"tp %.0f %.0f\"", p.x, p.z);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            char command[64];
            std::snprintf(command, sizeof(command), "tp %.0f %.0f", p.x, p.z);
            ImGui::SetClipboardText(command);
        }
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    ImGui::SliderFloat("##flyspeed", &flyCamera.moveSpeed, 2.0f, 150.0f,
                       "fly %.0f m/s", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    ImGui::TextDisabled("|");

    // Toggle buttons: lit while their window is open. (Push/pop pairs on
    // the PRE-click state — the click may flip `open` mid-frame.)
    const auto barToggle = [](const char* label, bool& open) {
        ImGui::SameLine();
        const bool lit = open;
        if (lit) {
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  ImVec4(0.26f, 0.46f, 0.75f, 1.0f));
        }
        if (ImGui::SmallButton(label)) {
            open = !open;
        }
        if (lit) {
            ImGui::PopStyleColor();
        }
    };
    if (mode == SceneMode::Spectator) {
        // Landscape + graphics performance panels.
        barToggle("Terrain", uiTerrainOpen);
        barToggle("Sky & weather", uiSkyOpen);
        barToggle("Rendering", uiRenderOpen);
        barToggle("Trees", uiTreesOpen);
        barToggle("GPU perf", uiPerfOpen);
        barToggle("Map", uiMapOpen);
        barToggle("Buildings", uiBuildingsOpen);
        barToggle("Dungeons", uiDungeonBenchOpen);
        barToggle("Characters", uiCharacterBenchOpen);
    } else { // Edit: editing-related (the SceneEditor windows draw on
             // their own; these are the extras).
        barToggle("Gameplay", uiGameplayOpen);
        barToggle("Terrain", uiTerrainOpen);
        barToggle("Sky & weather", uiSkyOpen);
        barToggle("Map", uiMapOpen);
        barToggle("Buildings", uiBuildingsOpen);
        barToggle("Dungeons", uiDungeonBenchOpen);
        barToggle("Characters", uiCharacterBenchOpen);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(sceneConsole.visible() ? "Console*"
                                                  : "Console")) {
        sceneConsole.toggle(false);
    }
    const f32 barBottom = ImGui::GetWindowSize().y;
    ImGui::End();

    // The right-docked windows the bar toggles.
    u32 rightSlot = 0;
    const auto rightWindow = [&](const char* title, bool& open,
                                 auto&& body) {
        if (!open) {
            return;
        }
        ImGui::SetNextWindowPos(
            ImVec2(display.x - 450.0f,
                   barBottom + 8.0f + 32.0f * static_cast<f32>(rightSlot)),
            ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(440.0f, display.y * 0.55f),
                                 ImGuiCond_FirstUseEver);
        ++rightSlot;
        if (ImGui::Begin(title, &open)) {
            body();
        }
        ImGui::End();
    };
    rightWindow("Gameplay — player, NPC, physics", uiGameplayOpen,
                [&] { drawGameplayUi(); });
    rightWindow("Terrain & streaming", uiTerrainOpen, [&] {
        RenderTuningPanels::drawTerrainPanel(renderer, terrainParams);
        // Terrain material knobs (docs/PAYSAGE.md §1.6) live on the
        // scene's tuning form and flow into the view every frame — live.
        // Tint changes regenerate grass and re-bake the GI tile on their
        // own sync hooks.
        if (ImGui::CollapsingHeader("Terrain materials")) {
            ImGui::SliderFloat("Height-blend depth (0 = plain)",
                               &tuning.splatBlendDepth, 0.0f, 0.5f);
            ImGui::SliderFloat("Macro tint strength",
                               &tuning.terrainTintStrength, 0.0f, 0.6f);
            ImGui::SliderFloat("Detail normal fade (m)",
                               &tuning.splatDetailFade, 0.0f, 64.0f);
            ImGui::SliderFloat("POM reach (m, 0 = off)",
                               &tuning.pomDistance, 0.0f, 32.0f);
            ImGui::SliderFloat("Variety (anti-repeat)",
                               &tuning.splatVariety, 0.0f, 1.0f);
            ImGui::SliderFloat("POM self-shadow",
                               &tuning.pomShadowStrength, 0.0f, 1.0f);
            ImGui::SliderFloat("POM relief depth",
                               &tuning.pomDepth, 0.0f, 0.12f);
            ImGui::SeparatorText("Surface response (0 = A/B off)");
            ImGui::SliderFloat("Material AO (ambient)",
                               &tuning.surfAoStrength, 0.0f, 1.0f);
            ImGui::SliderFloat("Wetness darkening",
                               &tuning.wetDarken, 0.0f, 1.0f);
            ImGui::SliderFloat("Wet sheen",
                               &tuning.wetSheen, 0.0f, 1.0f);
            ImGui::SliderFloat("Snow sheen",
                               &tuning.snowSheen, 0.0f, 1.0f);
        }
        if (ImGui::CollapsingHeader("Rocks on the slopes")) {
            bool moved = false;
            ImGui::SliderFloat("How many (0 = none)", &tuning.slopeRocks,
                               0.0f, 1.0f, "%.2f");
            moved |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SliderFloat("Smallest (m)", &tuning.slopeRockSizeMin,
                               0.5f, 6.0f, "%.1f");
            moved |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SliderFloat("Largest (m)", &tuning.slopeRockSizeMax, 0.5f,
                               6.0f, "%.1f");
            moved |= ImGui::IsItemDeactivatedAfterEdit();
            if (moved) {
                RenderTuningIo::applyRockTuning(terrainParams, tuning);
                rocksDirty = true;
            }
        }
        // The cliff masses are part of the scatter: a change scatters
        // every chunk again, once the knob is let go.
        if (ImGui::CollapsingHeader("Cliff outcrops")) {
            bool moved =
                ImGui::Checkbox("Outcrops on the cliffs (A/B)",
                                &tuning.outcrops);
            ImGui::SliderFloat("Density on a full cliff",
                               &tuning.outcropDensity, 0.0f, 1.0f, "%.2f");
            moved |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SliderFloat("Smallest scale", &tuning.outcropScaleMin,
                               0.3f, 4.0f, "%.2f");
            moved |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SliderFloat("Largest scale", &tuning.outcropScaleMax,
                               0.3f, 4.0f, "%.2f");
            moved |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::TextDisabled("(a mass is about 10 m wide at scale 1)");
            if (moved) {
                RenderTuningIo::applyRockTuning(terrainParams, tuning);
                rocksDirty = true;
            }
        }
    });
    rightWindow("Sky, weather & time", uiSkyOpen, [&] { drawSkyUi(); });
    rightWindow("Rendering & post-FX", uiRenderOpen, [&] {
        if (ImGui::Checkbox("Overview flight (14 km view)",
                            &overviewView)) {
            updateCameraFarPlane();
        }
        RenderTuningPanels::drawRenderPanel(renderer, atmos);
    });
    rightWindow("Tree builder", uiTreesOpen, [&] {
        RenderTuningPanels::drawTreeBuilderPanel(renderer);
    });
    rightWindow("GPU perf", uiPerfOpen, [&] {
        RenderTuningPanels::drawPerfPanel(renderer, &frameProbe);
    });
    if (uiBuildingsOpen) {
        buildingGen.drawPanel(makeBuildingGenContext(), &uiBuildingsOpen);
    }
    if (uiCharacterBenchOpen) {
        characterBench.drawPanel(makeCharacterBenchContext(),
                                 &uiCharacterBenchOpen);
    }
    if (uiDungeonBenchOpen) {
        if (ImGui::Begin("Map dungeons")) {
            mapDungeons.drawPanelSection(flyCamera.camera.position);
        }
        ImGui::End();
        dungeonBench.drawPanel(makeDungeonBenchContext(), &uiDungeonBenchOpen);
    }
    if (uiMapOpen) {
        // The ways into the map's dungeons, where they stand right now.
        vector<MiniMapMark> marks;
        for (MapDungeons::Mark& mark : mapDungeons.marks(visitedPlaces)) {
            marks.push_back(
                { mark.x, mark.z, std::move(mark.label), mark.visited });
        }
        miniMap.draw(engine->getDevice(), engine->getJobSystem(),
                     terrainParams, flyCamera.camera.position,
                     terrainParams.contentStamp, &uiMapOpen,
                     renderer.heightFieldSnapshot(),
                     mapController.overlayOf(makeMapContext()), marks);
    }
    if (renderer.consumeSaveTuningRequest()) {
        saveRenderTuning();
        saveRockLook(renderer, forms, formTypes);
    }
    if (renderer.vegetationSystem().scannedRocks != rockScansShown) {
        applyRockSource(engine->getDevice());
    }
    if (rocksDirty) {
        rocksDirty = false;
        renderer.vegetationSystem().regenerate(engine->getDevice(),
                                               terrainParams.seed);
        // The boulders are solid: what is walked into follows.
        SandboxWorldController::rebuildCollision(makeSandboxContext(),
                                                 /*onlyIfBuilt=*/true);
    }

    // Edit mode: the scene switcher — a small vertical strip docked
    // middle-left. Overlays PUSH onto the SceneStack: the world below
    // pauses but stays WARM (no reload when popping back — the reason
    // overlay won over scene-unload).
    if (mode == SceneMode::Edit && host()) {
        ImGui::SetNextWindowPos(ImVec2(0.0f, display.y * 0.35f),
                                ImGuiCond_FirstUseEver);
        ImGui::Begin("Scenes", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::TextDisabled("overlay\n(world pauses)");
        if (ImGui::Button("Game DB", ImVec2(110.0f, 0.0f))) {
            host()->push(std::make_unique<EditorScene>(*engine));
        }
        // REPLACES the world (frees it): a hidden save captures the
        // session first, and "Back to game" boots the fresh
        // LandscapeScene from it (the file dies after that load).
        // Synchronous save — the file must exist before the switch.
        ImGui::TextDisabled("replace\n(world closes)");
        if (ImGui::Button("Tree creation", ImVec2(110.0f, 0.0f))) {
            SaveContext saveCtx = makeSaveContext();
            saveCtx.jobs = nullptr;
            saveController.performSave(saveCtx, kToolReturnSlot);
            host()->replace(std::make_unique<TreeCreationScene>(*engine));
        }
        if (ImGui::Button("Rock creation", ImVec2(110.0f, 0.0f))) {
            SaveContext saveCtx = makeSaveContext();
            saveCtx.jobs = nullptr;
            saveController.performSave(saveCtx, kToolReturnSlot);
            host()->replace(
                std::make_unique<RockCreationScene>(*engine, true));
        }
        ImGui::End();
    }
}

void LandscapeScene::saveRenderTuning() {
    // Start each record from the RESOLVED form (fields the panels don't
    // own keep their layered values), overlay the live state, then emit
    // EVERY reflected field — the overlay is a complete, idempotent
    // snapshot of the tuning records.
    data::LandscapeTuningForm tuning = data::resolveLandscapeTuning(forms);
    RenderTuningIo::captureTuning(renderer, tuning);
    // Terrain material knobs live on the scene's tuning member (the
    // "Terrain materials" panel sliders) — carry them into the overlay.
    tuning.splatBlendDepth = this->tuning.splatBlendDepth;
    tuning.terrainTintStrength = this->tuning.terrainTintStrength;
    tuning.splatDetailFade = this->tuning.splatDetailFade;
    tuning.pomDistance = this->tuning.pomDistance;
    tuning.splatVariety = this->tuning.splatVariety;
    tuning.pomShadowStrength = this->tuning.pomShadowStrength;
    tuning.pomDepth = this->tuning.pomDepth;
    tuning.surfAoStrength = this->tuning.surfAoStrength;
    tuning.wetDarken = this->tuning.wetDarken;
    tuning.wetSheen = this->tuning.wetSheen;
    tuning.snowSheen = this->tuning.snowSheen;
    tuning.outcrops = this->tuning.outcrops;
    tuning.outcropDensity = this->tuning.outcropDensity;
    tuning.outcropScaleMin = this->tuning.outcropScaleMin;
    tuning.outcropScaleMax = this->tuning.outcropScaleMax;
    tuning.slopeRocks = this->tuning.slopeRocks;
    tuning.slopeRockSizeMin = this->tuning.slopeRockSizeMin;
    tuning.slopeRockSizeMax = this->tuning.slopeRockSizeMax;
    RenderTuningIo::captureAtmosphere(atmos, tuning);
    data::RcTuningForm rc = data::resolveRcTuning(forms);
    RenderTuningIo::captureRcTuning(renderer, rc);

    data::Plugin plugin;
    plugin.id =
        *core::Guid::fromString("aaaaaaaa-0000-4000-8000-0000000000f2");
    plugin.name = "render-tuning";
    const auto patchRecord = [&](const core::Guid& guid,
                                 const data::Form& form,
                                 const reflect::TypeInfo& type) {
        data::Record record;
        record.formId = guid;
        record.typeId = type.id;
        record.creates = false;
        reflect::forEachField(type, [&](const reflect::FieldInfo& field) {
            if ((field.flags & reflect::Transient) != 0) {
                return;
            }
            record.fields[field.id] = field.get(&form);
        });
        plugin.records.push_back(std::move(record));
    };
    patchRecord(data::landscapeTuningGuid(), tuning,
                data::LandscapeTuningForm::staticTypeInfo());
    patchRecord(data::rcTuningGuid(), rc,
                data::RcTuningForm::staticTypeInfo());
    const auto path = platform::executableDir() / "data" / "mods" /
                      "render-tuning.toml";
    std::error_code errc;
    std::filesystem::create_directories(path.parent_path(), errc);
    std::ofstream file { path, std::ios::trunc };
    if (!file) {
        LOG_ERROR("Save render tuning: cannot write {}", path.string());
        return;
    }
    file << data::writePluginToml(plugin, formTypes);
    LOG_INFO("Render tuning saved: {} record(s) -> {}",
             plugin.records.size(), path.string());
}

void LandscapeScene::drawSkyUi() {
    if (ImGui::CollapsingHeader("Time", ImGuiTreeNodeFlags_DefaultOpen)) {
        // The clock is the source of truth: the slider WRITES it (day
        // count preserved), the sky follows in update().
        f32 hour = static_cast<f32>(std::fmod(gameClock.gameHours(), 24.0));
        if (ImGui::SliderFloat("Time of day (h)", &hour, 0.0f, 24.0f,
                               "%.1f")) {
            const f64 days = std::floor(gameClock.gameHours() / 24.0);
            gameClock.gameSeconds = (days * 24.0 + hour) * 3600.0;
        }
        ImGui::Checkbox("Animate (24 h in 2 min)", &animateTime);
        ImGui::SameLine();
        ImGui::TextDisabled("day %d, x%.0f",
                            static_cast<int>(gameClock.gameDays()),
                            gameClock.timescale);
    }
    if (!weather.states().empty() &&
        ImGui::CollapsingHeader("Weather", ImGuiTreeNodeFlags_DefaultOpen)) {
        // "(manual)" entry + one per WeatherForm, separated by '\0' as
        // ImGui::Combo expects (c_str() supplies the double terminator).
        str items = "(manual)";
        items.push_back('\0');
        for (const WeatherForm& w : weather.states()) {
            items += w.editorId;
            items.push_back('\0');
        }
        int selected = weather.selected() + 1;
        // "##preset" keeps the visible label but decollides the ID from
        // the "Weather" CollapsingHeader above (same window ID stack).
        if (ImGui::Combo("Weather##preset", &selected, items.c_str())) {
            // Depart from whatever is on screen right now — mid-fade switches
            // stay continuous.
            weather.beginTransition(selected - 1, atmos);
        }
        ImGui::SliderFloat("Transition (s)", &weather.duration(), 1.0f, 120.0f,
                           "%.0f", ImGuiSliderFlags_Logarithmic);
        if (weather.transitioning()) {
            ImGui::SameLine();
            ImGui::Text("%.0f%%", weather.blend() * 100.0f);
        }
        ImGui::SliderFloat("Wind strength", &atmos.windStrength, 0.0f, 2.5f,
                           "%.2f");
        ImGui::SliderFloat("Wave chop", &atmos.waveChop, 0.0f, 2.5f, "%.2f");
    }
    if (!weather.states().empty() &&
        ImGui::CollapsingHeader("Light & color")) {
        ImGui::SliderFloat("Sun intensity", &atmos.sunIntensity, 0.0f, 1.5f,
                           "%.2f");
        ImGui::SliderFloat("Ambient intensity", &atmos.ambientIntensity, 0.0f,
                           1.5f, "%.2f");
        ImGui::SliderFloat("Saturation", &atmos.saturation, 0.0f, 1.3f, "%.2f");
        ImGui::SliderFloat("Warmth (dawn/dusk)", &atmos.warmth, 0.0f, 1.0f,
                           "%.2f");
    }
}

void LandscapeScene::drawGameplayUi() {
    if (physics &&
        ImGui::CollapsingHeader("Player", ImGuiTreeNodeFlags_DefaultOpen)) {
        // First-person Play mode.
        bool play = (mode == SceneMode::Play);
        if (ImGui::Checkbox("Play mode — F2 Spectator / F3 Editor", &play)) {
            restoreMode(play ? SceneMode::Play : SceneMode::Spectator);
        }
        if (mode == SceneMode::Play) {
            ImGui::TextUnformatted("WASD: move | Shift: sprint | Space: jump | "
                                   "F2: Spectator | F3: Editor");
        }
        if (playerEntity.is_alive()) {
            // The stats that DRIVE the controller, live.
            const auto& sys = playerEntity.get<gameplay::AbilitySystem>();
            ImGui::Text(
                "Player: energy %.0f/%.0f | moveSpeed %.0f | accel %.0f "
                "| speed %.1f m/s",
                gameplay::currentValueOf(sys, gameplay::attr("energy")),
                gameplay::currentValueOf(sys, gameplay::attr("maxEnergy")),
                gameplay::currentValueOf(sys,
                                         gameplay::attr("movementSpeed")),
                gameplay::currentValueOf(sys, gameplay::attr("acceleration")),
                glm::length(playerController.smoothedVelocity()));
            if (testWoundEffect &&
                ImGui::Button("Test: leg wound, 10 s (B5.5)")) {
                // Click in Fly, press F, walk: half speed until it expires.
                auto& set = playerEntity.get_mut<gameplay::AttributeSet>();
                auto& asys = playerEntity.get_mut<gameplay::AbilitySystem>();
                gameplay::applyEffect(set, asys, *testWoundEffect, gameTags);
            }
        }
    }
    if (!npcDirector.npcs().empty() &&
        ImGui::CollapsingHeader("NPC", ImGuiTreeNodeFlags_DefaultOpen)) {
        // The Forms-driven NPC — patrol state + locomotion graph live.
        static constexpr const char* kStateNames[] = { "idle", "walk",
                                                       "run" };
        const Npc& npc = *npcDirector.npcs().front();
        const u32 state = npc.anim->currentState();
        ImGui::Text("NPC: %s%s | %.1f m/s",
                    state < 3 ? kStateNames[state] : "sit/other",
                    npc.anim->blending() ? " (blending)" : "", npc.speed);
        if (!npc.intentReason.empty()) {
            // The schedule debug line: where is this NPC going, and why.
            ImGui::TextDisabled("intent: %s", npc.intentReason.c_str());
        }
        if (ImGui::Button("Teleport to NPC")) {
            // Stand 6 m south, eyes 2 m up, looking at the NPC's CURRENT
            // position (it walks).
            const Vec3 spot = npc.entity.get<world::Transform>().position;
            flyCamera.camera.position = spot + Vec3 { 0.0f, 2.0f, 6.0f };
            const Vec3 dir =
                glm::normalize(spot + Vec3 { 0.0f, 1.0f, 0.0f } -
                               flyCamera.camera.position);
            flyCamera.camera.yaw = std::atan2(dir.x, -dir.z);
            flyCamera.camera.pitch = std::asin(dir.y);
        }
    }
    if (physics && ImGui::CollapsingHeader("Physics debug")) {
        // Drop a kinematic capsule from the camera — it falls, lands
        // on the height-field tiles, and rides slopes (magenta box).
        if (ImGui::Button("Drop capsule here (B4)")) {
            debugCapsule = std::make_unique<phys::CharacterBody>(
                *physics, 0.3f, 1.8f, flyCamera.camera.position);
        }
        if (debugCapsule) {
            ImGui::SameLine();
            const Vec3 feet = debugCapsule->position();
            ImGui::Text("%.1f %.1f %.1f %s", feet.x, feet.y, feet.z,
                        debugCapsule->onGround() ? "(grounded)"
                                                 : "(falling)");
        }
        ImGui::Text("Collision tiles: %u | cells loaded: %u",
                    terrainCollision->tileCount(),
                    cellStreamer ? cellStreamer->loadedCount() : 0);
    }
}

} // namespace game
