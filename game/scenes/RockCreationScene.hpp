#pragma once

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "engine/core/FrameProbe.hpp"
#include "engine/render/AtmosphereParams.hpp"
#include "engine/render/FlyCamera.hpp"
#include "engine/render/WorldRenderer.hpp"
#include "game/Scene.hpp"
#include "game/scenes/RockGenTool.hpp"
#include "game/scenes/WeatherController.hpp"

namespace engine {
class Engine;
}

namespace game {

// The rock authoring scene, the sibling of TreeCreationScene: flat
// ground + sky + one generated rock at the origin, shown by the
// vegetation system's showcase on a partial WorldRenderer (no water,
// grass, GI, froxels or occlusion).
// Independent of LandscapeScene (own plugin stack); the Edit-mode scene
// strip REPLACES the world with it and "Back to game" boots the world
// again. The specimen and its knobs are RockGenTool's.
class RockCreationScene final : public Scene {
public:
    // `fromWorld`: the world wrote its hidden return save before the
    // switch, so "Back to game" resumes that session.
    explicit RockCreationScene(engine::Engine& engineContext,
                               bool fromWorld = false)
        : engine(&engineContext), resumeWorld(fromWorld) {}

    void onEnter() override;
    void onExit() override;
    void update(f32 dt) override;
    bool ownsFrame() const override { return true; }
    void render(engine::FrameContext& frame) override;
    void drawUi() override;

private:
    RockGenContext toolContext();

    engine::Engine* engine { nullptr };
    bool resumeWorld { false };
    data::FormTypeRegistry formTypes;
    data::PluginStack pluginStack;
    data::FormDatabase forms;

    render::WorldRenderer renderer;
    // The bench's flat ground (zero relief); the renderer reads it by
    // RenderView::terrain.
    render::TerrainParams terrainParams;
    render::FlyCamera flyCamera;
    render::AtmosphereParams atmos;
    WeatherController weather; // the top bar's weather selector
    core::FrameProbe frameProbe;
    f32 timeSeconds { 0.0f };
    bool snowed { false }; // the snow line brought under the bench

    RockGenTool tool;
    // The dev boot override (MEADOWS_BOOT=rocks): a capture then a quit
    // on a timer, both off at zero.
    f32 bootQuitClock { 0.0f };
    str bootCapturePath;
    bool renderReady { false };
};

} // namespace game
