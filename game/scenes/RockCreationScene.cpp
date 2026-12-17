#include "game/scenes/RockCreationScene.hpp"

#include <cstdlib>

#include <imgui.h>

#include "data/plugins/Resolver.hpp"
#include "engine/Engine.hpp"
#include "engine/FrameContext.hpp"
#include "engine/core/Log.hpp"
#include "engine/platform/Paths.hpp"
#include "game/AllForms.hpp"
#include "game/RendererAssets.hpp"
#include "game/SceneStack.hpp"
#include "game/scenes/LandscapeScene.hpp"

namespace game {

RockGenContext RockCreationScene::toolContext() {
    return { engine->getDevice(), renderer, terrainParams, forms,
             formTypes };
}

void RockCreationScene::onEnter() {
    // Own plugin stack (the scene REPLACED the world). No settings or
    // save layer: data only.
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
    pluginStack = data::loadPluginStack(dataDir, config, formTypes);
    forms = data::FormDatabase {};
    data::resolve(data::pointersOf(pluginStack), formTypes, forms);
    weather.init(forms);

    // Flat ground: zero relief, the sea and sand band far below.
    terrainParams.hillAmplitude = 0.0f;
    terrainParams.mountainAmplitude = 0.0f;
    terrainParams.seaLevel = -100.0f;

    // The ground stays bare: grass would hide a pebble and the foot of
    // every rock.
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
    const assets::AssetDatabase assetDb =
        game::buildAssetDatabase(pluginStack);
    game::applyCookedTerrainPaths(rendererConfig, forms, assetDb);
    renderer.create(device, engine->getJobSystem(), rendererConfig,
                    terrainParams);
    game::loadRockStone(device, renderer, assetDb, forms);
    game::applyRockLook(renderer, forms);

    tool.drawFromType(toolContext(), tool.typeName);
    // The scarp (-z in the rock's frame) faces the camera.
    tool.place(toolContext(), 0.0f, 0.0f, 0.0f);
    flyCamera.camera.position = { 9.0f, 6.0f, -17.0f };
    flyCamera.camera.yaw = glm::radians(-152.0f);
    flyCamera.camera.pitch = glm::radians(-10.0f);

    if (const char* seconds = std::getenv("MEADOWS_BOOT_SECONDS")) {
        bootQuitClock = static_cast<f32>(std::atof(seconds));
    }
    if (const char* path = std::getenv("MEADOWS_BOOT_CAPTURE")) {
        bootCapturePath = path;
    }
    if (const char* stone = std::getenv("MEADOWS_BOOT_STONE")) {
        tool.stoneSet = std::atoi(stone);
    }
    snowed = std::getenv("MEADOWS_BOOT_SNOW") != nullptr;
    // Bench views for the boot capture: the stone's band turn (deg) and
    // how close the camera stands (1 = the default).
    if (const char* band = std::getenv("MEADOWS_BOOT_BAND")) {
        renderer.vegetationSystem()
            .rockLook.stones[static_cast<size_t>(glm::clamp(tool.stoneSet, 0, static_cast<i32>(render::VegetationSystem::kStoneSets) - 1))]
            .bandTurnDeg = static_cast<f32>(std::atof(band));
    }
    if (const char* closer = std::getenv("MEADOWS_BOOT_CLOSER")) {
        const f32 share = static_cast<f32>(std::atof(closer));
        flyCamera.camera.position =
            Vec3 { 0.0f, 2.5f, 0.0f } +
            (flyCamera.camera.position - Vec3 { 0.0f, 2.5f, 0.0f }) * share;
    }
    // The masoned cliff's test wall, seen whole.
    if (std::getenv("MEADOWS_BOOT_CLIFF") != nullptr) {
        tool.setSubject(RockSubject::Cliff);
        flyCamera.camera.position = { 26.0f, 16.0f, -78.0f };
        flyCamera.camera.yaw = glm::radians(-162.0f);
        flyCamera.camera.pitch = glm::radians(3.0f);
    }
    if (const char* type = std::getenv("MEADOWS_BOOT_ROCK")) {
        if (tool.drawFromType(toolContext(), type)) {
            tool.place(toolContext(), 0.0f, 0.0f, 0.0f);
        }
    }
    renderReady = true;
}

void RockCreationScene::onExit() {
    if (renderReady) {
        renderer.destroy(engine->getDevice());
        renderReady = false;
    }
}

void RockCreationScene::update(f32 dt) {
    frameProbe.beginFrame(); // ends in render(): one probe per frame
    timeSeconds += dt;
    weather.update(atmos, dt);
    tool.apply(toolContext());
    flyCamera.update(engine->getInput(), engine->getWindow(), dt,
                     !ImGui::GetIO().WantCaptureMouse,
                     render::FlyCamera::LookTrigger::RightOrAltLeft);
    if (bootQuitClock > 0.0f) {
        const f32 before = bootQuitClock;
        bootQuitClock -= dt;
        // The capture a second before the end: the frame it asks for
        // must still be drawn.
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

void RockCreationScene::render(engine::FrameContext& frame) {
    const render::RenderSnapshot snapshot; // no world: the showcase only
    const render::RenderView view {
        .camera = flyCamera.camera,
        .atmos = atmos,
        .timeSeconds = timeSeconds,
        // The ground stays below every band unless the bench is snowed.
        .snowLine = snowed ? -200.0f : 1000.0f,
        .terrain = &terrainParams,
        .probe = &frameProbe,
    };
    renderer.render(frame, snapshot, view);
}

void RockCreationScene::drawUi() {
    const ImVec2 display = ImGui::GetIO().DisplaySize;

    // The same top bar as the tree creator: status, fly speed, hour,
    // weather.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(display.x, 0.0f));
    ImGui::Begin("##topbar", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoDocking);
    ImGui::TextUnformatted("ROCK CREATOR");
    ImGui::SameLine();
    ImGui::Text("| %.1f FPS", ImGui::GetIO().Framerate);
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
    ImGui::SameLine();
    ImGui::Checkbox("Above the snow line", &snowed);
    const f32 barBottom = ImGui::GetWindowSize().y;
    ImGui::End();

    // Docked hard left under the top bar: the tool's fixed layout.
    ImGui::SetNextWindowPos(ImVec2(0.0f, barBottom), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(420.0f, display.y - barBottom),
                             ImGuiCond_Always);
    ImGui::Begin("Rock creation", nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoCollapse);
    if (ImGui::Button("Back to game")) {
        host()->replace(std::make_unique<LandscapeScene>(
            *engine,
            resumeWorld ? str { LandscapeScene::kToolReturnSlot } : str {}));
        ImGui::End();
        return;
    }
    ImGui::SeparatorText("Rock");
    tool.drawKnobs(toolContext());
    ImGui::End();
}

} // namespace game
