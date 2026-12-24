#pragma once

#include <optional>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/forms/TreeForms.hpp"
#include "data/plugins/EditSession.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "engine/core/FrameProbe.hpp"
#include "engine/render/AtmosphereParams.hpp"
#include "engine/render/FlyCamera.hpp"
#include "engine/render/WorldRenderer.hpp"
#include "game/Scene.hpp"
#include "game/scenes/WeatherController.hpp"

namespace engine {
class Engine;
}

namespace game {

// The tree creator: the species of the game and of its mods
// (TreeSpeciesForm), edited and seen as the forest will grow them, several
// seeds side by side, on flat ground (docs/PAYSAGE.md §1.7). It REPLACES the
// world, "Back to game" boots it again.
//
// Edits go through an EditSession over the data stack WITHOUT this tool's own
// layer, so what it writes is only what was changed, field by field:
// mods/tree-species.toml, loaded by plugins.toml, is what grows in the
// author's game; "Export as a mod" writes one species as a plugin to share.
class TreeCreationScene final : public Scene {
public:
    explicit TreeCreationScene(engine::Engine& engineContext)
        : engine(&engineContext) {}

    void onEnter() override;
    void onExit() override;
    void update(f32 dt) override;
    bool ownsFrame() const override { return true; }
    void render(engine::FrameContext& frame) override;
    void drawUi() override;

private:
    struct Row { // one species of the list
        core::Guid id;
        str name;
        str habit;
        i32 order { 0 };
        bool grows { false };   // it has a place in the game
        bool changed { false }; // from what the game ships
    };

    void loadOwnLayer();
    void refreshRows();
    const data::TreeSpeciesForm* current() const;
    void select(const core::Guid& id);
    void growSpecimens(); // the selected species, over several seeds
    void placeSpecimens();
    void frameCamera();
    bool save();
    void revert();
    void exportAsMod();
    void drawTopBar(f32& bottom);
    void drawLibrary();
    void drawSpecies();
    void drawView();

    engine::Engine* engine { nullptr };
    data::FormTypeRegistry formTypes;
    data::PluginStack pluginStack; // without the tool's own layer
    data::FormDatabase forms;
    std::optional<data::EditSession> session;

    render::WorldRenderer renderer;
    // The showcase's flat ground (zero relief); its seed is the specimens'.
    render::TerrainParams terrainParams;
    render::FlyCamera flyCamera;
    render::AtmosphereParams atmos;
    WeatherController weather; // the top bar's weather selector
    core::FrameProbe frameProbe;
    f32 timeSeconds { 0.0f };
    f32 windTime { 0.0f };

    vector<Row> rows;
    core::Guid selected;
    i32 specimens { 3 };
    bool unsaved { false };
    char nameBuffer[64] {};
    str message; // of the last save or export
    str measures; // of the first specimen
    str warning;  // when it costs more than a forest can pay
    bool renderReady { false };
    // The dev boot override (MEADOWS_BOOT=trees): a capture then a quit.
    f32 bootQuitClock { 0.0f };
    str bootCapturePath;
};

} // namespace game
