#include "game/scenes/TreeCreationScene.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <unordered_set>

#include <imgui.h>

#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "engine/Engine.hpp"
#include "engine/FrameContext.hpp"
#include "engine/core/Log.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "game/AllForms.hpp"
#include "game/RendererAssets.hpp"
#include "game/SceneStack.hpp"
#include "game/scenes/LandscapeScene.hpp"
#include "game/ui/OverlayBar.hpp"
#include "game/ui/PropertyGrid.hpp"
#include "world/terrain/TreeFloraBuilder.hpp"

namespace game {

namespace {

using Vegetation = render::VegetationSystem;
using data::TreeSpeciesForm;

constexpr const char* kOwnLayer = "mods/tree-species.toml";

const core::Guid& ownLayerGuid() {
    static const core::Guid guid =
        *core::Guid::fromString("aaaaaaaa-0000-4000-8000-0000000000f5");
    return guid;
}

// How many species of a habit grow together (VegetationSystem's slots).
u32 placesOf(const str& habit) {
    return habit == "Conifer" ? Vegetation::kTreeVariants -
                                    Vegetation::kBroadleafVariants
           : habit == "Shrub" ? Vegetation::kBushVariants
                              : Vegetation::kBroadleafVariants;
}

// The knobs, in the order one shapes a tree. Every field of TreeSpeciesForm
// stands in one of these tables: onEnter() checks it.
constexpr GridField kSize[] {
    { "habit", "Habit", "How it is built: a crown of limbs, storeys round one "
                        "trunk, or a sheaf of stems from the ground" },
    { "height", "Height (m)", "Of a grown one" },
    { "heightVariety", "Height variety", "How much shorter the smallest is" },
    { "trunkRadius", "Trunk radius (m)", "At the foot; the branches follow" },
};
constexpr GridField kCrown[] {
    { "crownBase", "Crown starts at", "Share of the height left bare" },
    { "crownWidth", "Crown width", "Share of the height" },
    { "crownPeak", "Widest at", "Share of the crown's height: low = a cone, "
                                "high = a parasol" },
    { "crownFull", "Fullness", "Low = a barrel, high = a lens" },
    { "crownLumps", "Uneven outline", nullptr },
    { "leader", "Trunk reaches", "How far up the crown the trunk stays one: "
                                 "low = an oak, high = a birch" },
};
constexpr GridField kConifer[] {
    { "storey", "Between storeys (m)", nullptr },
    { "storeyLimbs", "Limbs in a storey", nullptr },
    { "limbAngle", "Limb angle, foot", "Degrees over the horizontal" },
    { "limbAngleTop", "Limb angle, top", nullptr },
    { "limbCurl", "Tips turn up", nullptr },
    { "bare", "Bare part of a limb", "Share without needles" },
};
constexpr GridField kWood[] {
    { "branching", "Limbs and twigs", "How many" },
    { "wander", "Crooked", nullptr },
    { "rise", "Reaching up", "Below 0 the branches hang" },
    { "lean", "Lean", nullptr },
    { "thinning", "Thick limbs", "How slowly the wood thins as it forks" },
    { "fineness", "Growth steps", "More = smoother branches, dearer to draw" },
    { "woodSides", "Trunk sides", nullptr },
    { "woodCurves", "Rounded elbows", nullptr },
    { "woodBends", "Small bends kept", nullptr },
    { "woodKinks", "Sharp breaks", nullptr },
    { "woodUneven", "Trunk out of round", nullptr },
    { "flare", "Buttress", "How much the foot widens" },
    { "flareHeight", "Buttress height", "In trunk radii" },
    { "flareLobes", "Buttress ridges", nullptr },
};
constexpr GridField kFoliage[] {
    { "foliage", "Foliage", "How many leafy twigs" },
    { "sprigLength", "Twig length (m)", nullptr },
    { "sprigWidth", "Twig width", "Share of its length" },
    { "sprigVariety", "Twig variety", nullptr },
    { "droop", "Drooping", nullptr },
    { "lightSeeking", "Leaves seek light",
      "1 = the underside and the inside stay bare" },
};
constexpr GridField kLeaf[] {
    { "leafShape", "Leaf", nullptr },
    { "leafLength", "Leaf length (m)", nullptr },
    { "leafWidth", "Leaf width", "Share of its length" },
    { "leafDensity", "Leaves on a twig", nullptr },
    { "leafVariety", "Leaf variety", nullptr },
    { "leafColour", "Colour", "Linear: darker than one thinks" },
    { "autumnColour", "Autumn colour", nullptr },
    { "seasonality", "Loses its leaves", "0 = evergreen" },
};
constexpr GridField kSolid[] {
    { "solid", "Solid crown", "Stylized: lumps in place of the leafy twigs" },
    { "solidLumps", "Lumps", nullptr },
    { "solidSize", "Lump size", nullptr },
    { "solidFlatten", "Lump height", nullptr },
};
constexpr GridField kBark[] {
    { "bark", "Bark", nullptr },
    { "barkTint", "Tint", nullptr },
    { "barkTileScale", "Tiles per metre", nullptr },
    { "barkHexCell", "Hexagon size", "They hide the photo's repeats" },
    { "barkHexSharpness", "Hexagon seams", nullptr },
};
constexpr GridField kHabitat[] {
    { "abundance", "Abundance", "Against the others at home there; 0 = none" },
    { "temperature", "Temperature", "-1 frozen .. 1 hot, lowest and highest" },
    { "wetness", "Wetness", "0 dry .. 1 soaked" },
    { "altitude", "Altitude", "Share of the tree line: 0 the sea, 1 the line" },
    { "order", "Order", "Low = first to take a place in the game" },
};

// A field added to the Form and to no table could not be edited here.
void checkEveryFieldIsShown() {
    const std::span<const GridField> groups[] {
        kSize, kCrown, kConifer, kWood, kFoliage, kLeaf, kSolid, kBark,
        kHabitat };
    reflect::forEachField(
        TreeSpeciesForm::staticTypeInfo(),
        [&](const reflect::FieldInfo& field) {
            bool shown = field.name == "editorId"; // the Name box
            for (const auto& group : groups) {
                for (const GridField& knob : group) {
                    shown = shown || field.name == knob.name;
                }
            }
            if (!shown) {
                LOG_ERROR("Tree creation: '{}' has no knob", field.name);
            }
        });
}

} // namespace

void TreeCreationScene::onEnter() {
    // Own plugin stack (the scene is independent of LandscapeScene —
    // it REPLACED it). No settings/save layer: data only.
    formTypes = data::FormTypeRegistry {};
    registerAllFormTypes(formTypes);
    const auto dataDir = platform::executableDir() / "data";
    data::PluginConfig config;
    if (const auto loaded =
            data::loadPluginConfigFile(dataDir / "plugins.toml")) {
        config = *loaded;
    } else {
        config = data::defaultConfigFromDirectory(dataDir / "base");
        for (auto& entry : config.entries) {
            entry.file = "base/" + entry.file;
        }
    }
    // The tool's own layer stays out of the base: it is read back as edits.
    std::erase_if(config.entries, [](const auto& entry) {
        return entry.file == kOwnLayer;
    });
    pluginStack = data::loadPluginStack(dataDir, config, formTypes);
    forms = data::FormDatabase {};
    data::resolve(data::pointersOf(pluginStack), formTypes, forms);
    checkEveryFieldIsShown();
    session.emplace(forms, formTypes);
    loadOwnLayer();
    refreshRows();
    weather.init(forms);

    // Flat ground: zero relief, the sea/sand band pushed far below —
    // the "plane" is ordinary terrain, so splat + shadows just work.
    render::TerrainParams& params = terrainParams;
    params.hillAmplitude = 0.0f;
    params.mountainAmplitude = 0.0f;
    params.seaLevel = -100.0f;

    // The minimal-renderer opt-in (docs/RENDERING.md §7 R3): no water,
    // no GI, no froxels, no occlusion.
    // postFx stays ON — the postFx-less blit fallback is unproven on
    // Vulkan (unbound tonemap samplers); hardening it is a follow-up.
    rhi::Device& device = engine->getDevice();
    render::RendererConfig rendererConfig { .terrain = true,
                                            .water = false,
                                            .sky = true,
                                            .vegetation = true,
                                            .grass = false,
                                            .gi = false,
                                            .froxels = false,
                                            .occlusion = false,
                                            .postFx = true };
    // Same data→renderer wiring as the main scene (RendererAssets):
    // cooked splat arrays for the ground, bark sets for the trunks —
    // the builder must show the tree the FOREST will show.
    const assets::AssetDatabase assetDb =
        game::buildAssetDatabase(pluginStack);
    game::applyCookedTerrainPaths(rendererConfig, forms, assetDb);
    renderer.create(device, engine->getJobSystem(), rendererConfig,
                    terrainParams);
    game::loadTreeBark(device, renderer, assetDb, forms);

    if (const char* seconds = std::getenv("MEADOWS_BOOT_SECONDS")) {
        bootQuitClock = static_cast<f32>(std::atof(seconds));
    }
    if (const char* path = std::getenv("MEADOWS_BOOT_CAPTURE")) {
        bootCapturePath = path;
    }
    if (const char* count = std::getenv("MEADOWS_BOOT_COUNT")) {
        specimens = glm::clamp(std::atoi(count), 1,
                               static_cast<i32>(Vegetation::kTreeVariants));
    }
    renderReady = true;
    core::Guid first = rows.empty() ? core::Guid {} : rows.front().id;
    if (const char* name = std::getenv("MEADOWS_BOOT_TREE")) {
        for (const Row& row : rows) {
            first = row.name == name ? row.id : first;
        }
    }
    select(first);
}

void TreeCreationScene::onExit() {
    if (renderReady) {
        renderer.destroy(engine->getDevice());
        renderReady = false;
    }
}

void TreeCreationScene::update(f32 dt) {
    frameProbe.beginFrame(); // ends in render() — one probe per frame
    timeSeconds += dt;
    windTime += dt * atmos.windStrength;
    weather.update(atmos, dt); // the active crossfade, if any
    flyCamera.update(engine->getInput(), engine->getWindow(), dt,
                     !ImGui::GetIO().WantCaptureMouse,
                     render::FlyCamera::LookTrigger::RightOrAltLeft);
    if (bootQuitClock > 0.0f) {
        const f32 before = bootQuitClock;
        bootQuitClock -= dt;
        // A second before the end: the frame it asks for must be drawn.
        if (before > 1.0f && bootQuitClock <= 1.0f &&
            !bootCapturePath.empty()) {
            renderer.requestCapture(bootCapturePath);
        }
        if (bootQuitClock <= 0.0f) {
            LOG_INFO("Boot override: time is up, quitting");
            engine->requestQuit();
        }
    }
}

void TreeCreationScene::render(engine::FrameContext& frame) {
    const render::RenderSnapshot snapshot; // no world: the showcase only
    const render::RenderView view {
        .camera = flyCamera.camera,
        .atmos = atmos,
        .timeSeconds = timeSeconds,
        .windTime = windTime,
        .snowLine = 1000.0f, // flat ground stays below every band
        .terrain = &terrainParams,
        .probe = &frameProbe,
    };
    renderer.render(frame, snapshot, view);
}

// What an earlier visit saved comes back as edits: saving again rewrites the
// whole layer, a species reverted leaves it.
void TreeCreationScene::loadOwnLayer() {
    const auto path = platform::executableDir() / "data" / kOwnLayer;
    if (!std::filesystem::exists(path)) {
        return;
    }
    const auto layer = data::loadPluginFile(path, formTypes);
    if (!layer) {
        message = "Could not read " + str { kOwnLayer };
        LOG_ERROR("Tree species: cannot read {}", path.string());
        return;
    }
    for (const data::Record& record : layer->records) {
        if (record.typeId != TreeSpeciesForm::staticTypeInfo().id) {
            continue;
        }
        if (record.creates && session->view(record.formId) == nullptr) {
            session->createForm(record.typeId, {}, record.formId);
        }
        for (const auto& [field, value] : record.fields) {
            session->setField(record.formId, field, value);
        }
    }
    session->forgetHistory();
}

void TreeCreationScene::refreshRows() {
    rows.clear();
    // Edited and put back as it was = unchanged: the export knows.
    std::unordered_set<core::Guid> edited;
    for (const data::Record& record :
         session->exportPlugin(ownLayerGuid(), {}).records) {
        edited.insert(record.formId);
    }
    session->forEachVisible([&](const core::Guid& id, const data::Form& form,
                                const reflect::TypeInfo& type) {
        if (type.id == TreeSpeciesForm::staticTypeInfo().id) {
            const auto& species = static_cast<const TreeSpeciesForm&>(form);
            rows.push_back({ id, species.editorId, species.habit,
                             species.order, species.abundance > 0.0f,
                             edited.contains(id) });
        }
    });
    // The order the game shares its places out in (treeSpeciesOf).
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.habit != b.habit) {
            return a.habit < b.habit;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        return a.name != b.name ? a.name < b.name : a.id < b.id;
    });
    str habit;
    u32 taken = 0;
    for (Row& row : rows) {
        if (row.habit != habit) {
            habit = row.habit;
            taken = 0;
        }
        row.grows = row.grows && taken < placesOf(habit);
        taken += row.grows ? 1 : 0;
    }
}

const TreeSpeciesForm* TreeCreationScene::current() const {
    const data::Form* form = session->view(selected);
    return static_cast<const TreeSpeciesForm*>(form);
}

void TreeCreationScene::select(const core::Guid& id) {
    selected = id;
    if (const TreeSpeciesForm* form = current()) {
        std::snprintf(nameBuffer, sizeof(nameBuffer), "%s",
                      form->editorId.c_str());
    }
    growSpecimens();
    placeSpecimens();
    frameCamera();
}

// The trees grow on a worker from a copy of the species, while the ones
// before them stay up.
void TreeCreationScene::growSpecimens() {
    const TreeSpeciesForm* form = current();
    if (form == nullptr || !renderReady) {
        return;
    }
    const auto species = std::make_shared<const render::TreeSpeciesParams>(
        world::treeSpeciesParams(*form));
    Vegetation& vegetation = renderer.vegetationSystem();
    for (u32 i = 0; i < Vegetation::kTreeVariants; ++i) {
        vegetation.treeSpecies[i] = Vegetation::TreeSpecies { species, 0 };
        vegetation.variantBark[i] = static_cast<u8>(species->bark);
    }
    vegetation.barkGroupsDirty = true;
    vegetation.reseedVariantMeshesAsync(engine->getJobSystem(),
                                        terrainParams.seed);

    const render::GrownPlant plant = render::growPlant(1, *species);
    const auto triangles = [&](u32 level) {
        return render::plantMesh(plant, *species, 1, level, 0).indices.size() /
               3;
    };
    measures = std::format("Triangles: near {}, mid {}, far {}\n{} pieces of "
                           "wood, {} leafy twigs",
                           triangles(2), triangles(1), triangles(0),
                           plant.wood.size(), plant.sprigs.size());
    // About twice the dearest species of the game. [cpp-tuning]
    warning = triangles(2) > 15000 || triangles(1) > 4500 || triangles(0) > 1100
                  ? "Heavy: a wood of these will slow the game. Fewer leafy "
                    "twigs, growth steps, rounded elbows or trunk sides."
                  : "";
}

void TreeCreationScene::placeSpecimens() {
    const TreeSpeciesForm* form = current();
    if (form == nullptr || !renderReady) {
        return;
    }
    const render::TreeSpeciesParams species = world::treeSpeciesParams(*form);
    const f32 apart = glm::max(1.15f * species.crownWidth, 0.35f) *
                      species.height;
    vector<Vegetation::Instance> row;
    for (i32 i = 0; i < specimens; ++i) {
        const f32 x =
            (static_cast<f32>(i) - 0.5f * static_cast<f32>(specimens - 1)) *
            apart;
        row.push_back(
            { .positionScale = { x,
                                 render::terrain::height(terrainParams, x,
                                                         0.0f),
                                 0.0f, render::metresPerUnit(species.habit) },
              .params = { 0.0f, 0.5f, static_cast<f32>(i), 1.0e6f } });
    }
    renderer.vegetationSystem().setShowcase(engine->getDevice(), row, 0, true);
}

void TreeCreationScene::frameCamera() {
    const TreeSpeciesForm* form = current();
    if (form == nullptr) {
        return;
    }
    const f32 across = static_cast<f32>(specimens) *
                       glm::max(1.15f * form->crownWidth, 0.35f) * form->height;
    const f32 away = glm::max(1.15f * form->height, 0.72f * across) + 1.0f;
    // The panel hides the left of the window: look a little left of the row.
    flyCamera.camera.position = { -0.18f * away,
                                  render::terrain::height(terrainParams, 0.0f,
                                                          away) +
                                      glm::max(0.35f * form->height, 0.7f),
                                  away };
    flyCamera.camera.yaw = 0.0f;
    flyCamera.camera.pitch = glm::radians(2.0f);
}

bool TreeCreationScene::save() {
    const data::Plugin plugin =
        session->exportPlugin(ownLayerGuid(), "tree-species");
    const auto path = platform::executableDir() / "data" / kOwnLayer;
    std::error_code errc;
    std::filesystem::create_directories(path.parent_path(), errc);
    std::ofstream file { path, std::ios::trunc };
    if (file) {
        file << data::writePluginToml(plugin, formTypes);
    }
    if (!file) {
        LOG_ERROR("Tree species: cannot write {}", path.string());
        message = "Could not write " + path.string();
        return false;
    }
    LOG_INFO("Tree species saved: {} record(s) -> {}", plugin.records.size(),
             path.string());
    message = "Saved: your game grows them from its next start.";
    unsaved = false;
    return true;
}

// Back to what the game ships, or gone if it was made here. Undoable.
void TreeCreationScene::revert() {
    if (session->isCreated(selected)) {
        session->removeCreated(selected);
        refreshRows();
        select(rows.empty() ? core::Guid {} : rows.front().id);
    } else if (const data::Form* base = forms.find(selected)) {
        const data::EditSession::Gesture gesture { *session };
        reflect::forEachField(TreeSpeciesForm::staticTypeInfo(),
                              [&](const reflect::FieldInfo& field) {
                                  session->setField(selected, field.id,
                                                    field.get(base));
                              });
        refreshRows();
        growSpecimens();
        placeSpecimens();
    }
    unsaved = true;
}

// The selected species alone, as a plugin another player can drop in.
void TreeCreationScene::exportAsMod() {
    const TreeSpeciesForm* form = current();
    data::Plugin plugin =
        session->exportPlugin(core::Guid::generate(), form->editorId);
    std::erase_if(plugin.records, [&](const data::Record& record) {
        return record.formId != selected;
    });
    if (plugin.records.empty()) {
        message = "Nothing to export: this species is as the game ships it.";
        return;
    }
    str file;
    for (const char c : form->editorId) {
        file += std::isalnum(static_cast<unsigned char>(c)) != 0
                    ? static_cast<char>(
                          std::tolower(static_cast<unsigned char>(c)))
                    : '-';
    }
    const auto folder = platform::executableDir() / "data" / "mods";
    std::error_code errc;
    std::filesystem::create_directories(folder, errc);
    // Never over a file that is there: it may be another author's.
    auto path = folder / (file + ".toml");
    for (u32 n = 2; std::filesystem::exists(path); ++n) {
        path = folder / std::format("{}-{}.toml", file, n);
    }
    std::ofstream out { path };
    out << data::writePluginToml(plugin, formTypes);
    if (!out) {
        message = "Could not write " + path.string();
        LOG_ERROR("Tree species: cannot write {}", path.string());
        return;
    }
    message = std::format("Exported to {}\nWho installs it adds to "
                          "data/plugins.toml:\n[[plugins]]\nfile = "
                          "\"mods/{}\"",
                          path.string(), path.filename().string());
    LOG_INFO("Tree species exported: {}", path.string());
}

void TreeCreationScene::drawTopBar(f32& bottom) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    // The spectator-style TOP BAR: status left of the pipe; hour +
    // weather selectors where the world's window toggles sit.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(display.x, 0.0f));
    ImGui::Begin("##topbar", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoDocking);
    ImGui::TextUnformatted("TREE CREATOR");
    ImGui::SameLine();
    ImGui::Text("| %.1f FPS", ImGui::GetIO().Framerate);
    const Vec3 p = flyCamera.camera.position;
    ImGui::SameLine();
    ImGui::TextDisabled("| %.0f %.0f %.0f", p.x, p.y, p.z);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    ImGui::SliderFloat("##flyspeed", &flyCamera.moveSpeed, 2.0f, 150.0f,
                       "fly %.0f m/s", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(150.0f);
    ImGui::SliderFloat("##hour", &renderer.skySystem().timeOfDay, 0.0f,
                       24.0f, "%.1f h");
    if (!weather.states().empty()) {
        // "(manual)" + one entry per WeatherForm, '\0'-separated as
        // ImGui::Combo expects (c_str() supplies the double terminator).
        str items = "(manual)";
        items.push_back('\0');
        for (const data::WeatherForm& w : weather.states()) {
            items += w.editorId;
            items.push_back('\0');
        }
        int selectedWeather = weather.selected() + 1;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(170.0f);
        if (ImGui::Combo("##weather", &selectedWeather, items.c_str())) {
            weather.beginTransition(selectedWeather - 1, atmos);
        }
    }
    bottom = ImGui::GetWindowSize().y;
    ImGui::End();
}

void TreeCreationScene::drawLibrary() {
    str habit;
    for (const Row& row : rows) {
        if (row.habit != habit) {
            habit = row.habit;
            const auto growing = std::count_if(
                rows.begin(), rows.end(), [&](const Row& other) {
                    return other.habit == habit && other.grows;
                });
            ImGui::SeparatorText(
                std::format("{}  ({} of {} places)", habit, growing,
                            placesOf(habit))
                    .c_str());
        }
        const str label = std::format(
            "{}{}{}##{}", row.name,
            session->isCreated(row.id) ? "  (yours)"
            : row.changed ? "  (changed)"
                                       : "",
            row.grows ? "" : "  - not in the game", row.id.toString());
        if (ImGui::Selectable(label.c_str(), selected == row.id) &&
            selected != row.id) {
            select(row.id);
            break; // the rows may have moved
        }
    }
}

void TreeCreationScene::drawSpecies() {
    bool changed = false;
    const auto group = [&](const char* title, std::span<const GridField> fields,
                           bool open = false) {
        if (ImGui::CollapsingHeader(title,
                                    open ? ImGuiTreeNodeFlags_DefaultOpen
                                         : 0)) {
            ImGui::PushID(title);
            changed |= drawPropertyFields(*session, selected, fields);
            ImGui::PopID();
        }
    };
    const TreeSpeciesForm* form = current();
    group("Size", kSize, true);
    group("Crown", kCrown, true);
    if (form->habit == "Conifer") {
        group("Storeys of limbs", kConifer, true);
    }
    group("Wood", kWood);
    if (form->solid) {
        group("Solid crown", kSolid, true);
    } else {
        group("Foliage", kFoliage, true);
        group("Solid crown", kSolid);
    }
    group("Leaves", kLeaf, true);
    group("Bark", kBark);
    group("Where it grows", kHabitat);
    if (changed) {
        unsaved = true;
        refreshRows();
        growSpecimens();
        placeSpecimens();
    }
}

void TreeCreationScene::drawView() {
    ImGui::SeparatorText("View");
    if (ImGui::SliderInt("Trees", &specimens, 1,
                         static_cast<i32>(Vegetation::kTreeVariants))) {
        placeSpecimens();
        frameCamera();
    }
    if (ImGui::Button("Other seeds")) {
        ++terrainParams.seed;
        growSpecimens();
    }
    ImGui::SameLine();
    if (ImGui::Button("Frame")) {
        frameCamera();
    }
    int level = static_cast<int>(renderer.vegetationSystem().showcaseLevel);
    if (ImGui::Combo("Seen from", &level,
                     "Near (up to 130 m)\0Middle (to 260 m)\0Far\0"
                     "Closest\0")) {
        renderer.vegetationSystem().showcaseLevel = static_cast<u32>(level);
    }
    ImGui::SliderFloat("Autumn", &renderer.tuning.seasonAutumn, 0.0f, 1.0f);
    ImGui::SliderFloat("Leaves fallen", &renderer.tuning.seasonLeafFall, 0.0f,
                       1.0f);
    ImGui::TextUnformatted(measures.c_str());
    if (!warning.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.25f, 1.0f));
        ImGui::TextWrapped("%s", warning.c_str());
        ImGui::PopStyleColor();
    }
}

void TreeCreationScene::drawUi() {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    f32 top = 0.0f;
    drawTopBar(top);

    // Docked hard left under the top bar — the tool's fixed layout.
    ImGui::SetNextWindowPos(ImVec2(0.0f, top), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(420.0f, display.y - top),
                             ImGuiCond_Always);
    ImGui::Begin("Tree creation", nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoCollapse);

    // Boots a fresh world from the hidden save the strip wrote when
    // entering the tool (the file dies once that load lands).
    if (ImGui::Button(unsaved ? "Save and go back to game" : "Back to game") &&
        (!unsaved || save())) {
        ImGui::End();
        host()->replace(std::make_unique<LandscapeScene>(
            *engine, LandscapeScene::kToolReturnSlot));
        return;
    }
    if (unsaved) {
        ImGui::SameLine();
        if (ImGui::Button("Go back, drop changes")) {
            ImGui::End();
            host()->replace(std::make_unique<LandscapeScene>(
                *engine, LandscapeScene::kToolReturnSlot));
            return;
        }
    }

    drawLibrary();
    if (current() == nullptr) {
        ImGui::End();
        return;
    }

    ImGui::SeparatorText("Species");
    ImGui::InputText("Name", nameBuffer, sizeof(nameBuffer));
    const bool typed =
        nameBuffer[0] != 0 && current()->editorId != nameBuffer;
    ImGui::BeginDisabled(!typed);
    if (ImGui::Button("New from this one")) {
        // Before the others of its habit: it has a place in the game at once.
        const data::EditSession::Gesture gesture { *session };
        const core::Guid id = session->duplicateForm(selected, nameBuffer);
        const reflect::FieldInfo* order =
            TreeSpeciesForm::staticTypeInfo().findField("order");
        session->setField(id, order->id, reflect::Value { i32 { -1 } });
        unsaved = true;
        refreshRows();
        select(id);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!session->isCreated(selected));
    if (ImGui::Button("Rename")) {
        const reflect::FieldInfo* name =
            TreeSpeciesForm::staticTypeInfo().findField("editorId");
        session->setField(selected, name->id, reflect::Value { str { nameBuffer } });
        unsaved = true;
        refreshRows();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (ImGui::Button("Save")) {
        save();
    }
    ImGui::SameLine();
    if (ImGui::Button("Export as a mod")) {
        exportAsMod();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!session->isDirty(selected));
    if (ImGui::Button(session->isCreated(selected) ? "Delete" : "Revert")) {
        revert();
    }
    ImGui::EndDisabled();
    bool stepped = false;
    ImGui::BeginDisabled(!session->canUndo());
    if (ImGui::Button("Undo")) {
        session->undo();
        stepped = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!session->canRedo());
    if (ImGui::Button("Redo")) {
        session->redo();
        stepped = true;
    }
    ImGui::EndDisabled();
    if (stepped) {
        unsaved = true;
        refreshRows();
        if (current() == nullptr) {
            select(rows.empty() ? core::Guid {} : rows.front().id);
        } else {
            growSpecimens();
            placeSpecimens();
        }
    }
    if (!message.empty()) {
        ImGui::TextWrapped("%s", message.c_str());
    }
    if (current() != nullptr) {
        drawView();
        drawSpecies();
    }
    ImGui::End();

    // Growth progress: the shared overlay bar, clear of the window bottom —
    // the scene and the trees before stay live behind it.
    const Vegetation& vegetation = renderer.vegetationSystem();
    if (vegetation.reseedPending()) {
        char label[48];
        std::snprintf(label, sizeof(label), "Growing  %.0f%%",
                      static_cast<f64>(vegetation.reseedProgress()) * 100.0);
        drawOverlayBar(ImGui::GetForegroundDrawList(),
                       { display.x * 0.5f, display.y - 110.0f }, 320.0f,
                       vegetation.reseedProgress(), label);
    }
}

} // namespace game
